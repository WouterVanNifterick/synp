/**
 * The library's client (src/library.ts): its ops are spec/library.md's, every request of `conformance/library` names
 * one, answers and errors come back as the cases expect them, and bytes travel as base64. With SYNP_CLI set to a built
 * `synp`, a client talks to `synp serve`.
 */

import { cpSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

import { describe, expect, it } from 'vitest';

import { LIBRARY_OPS, LibraryClient, LibraryError, type LibraryRequest, libraryText, libraryValue } from '../src/library';
import { serveTransport } from '../src/nodeServe';

const at = (path: string): string => fileURLToPath(new URL(`../../${path}`, import.meta.url));

interface Step { request: { op: string } & Record<string, unknown>; expect: { ok?: unknown; error?: { code: string } } }
const cases = (JSON.parse(readFileSync(at('conformance/library/cases.json'), 'utf8')) as { cases: { name: string; steps: Step[] }[] }).cases;

/** The ops in spec/library.md's tables whose first column is `op`. */
function specOps(): string[] {
  const ops: string[] = [];
  let inOps = false;
  for (const line of readFileSync(at('spec/library.md'), 'utf8').split('\n')) {
    if (!line.startsWith('|')) inOps = false;
    else if (line.startsWith('| `op` |')) inOps = true;
    else if (inOps) {
      const op = /^\| `([A-Za-z]+)` \|/.exec(line)?.[1];
      if (op) ops.push(op);
    }
  }
  return ops;
}

describe('library client', () => {
  it('knows every op of the spec, and only those', () => {
    expect([...LIBRARY_OPS].sort()).toEqual([...new Set(specOps())].sort());
  });

  it('knows every op the conformance cases send, but those sent to be refused', () => {
    const known = new Set<string>(LIBRARY_OPS);
    const unknown = new Set(cases.flatMap((c) => c.steps.map((s) => s.request.op)).filter((op) => !known.has(op)));
    expect([...unknown].sort()).toEqual(['fly', 'normalize']);
  });

  it.each(cases.map((c) => [c.name, c] as const))('gives back the answers of %s', async (_, c) => {
    for (const step of c.steps) {
      let sent = '';
      const client = new LibraryClient({ send: async (text) => ((sent = text), JSON.stringify(step.expect)) });
      const call = client.call(step.request as LibraryRequest);
      if (step.expect.error) {
        await expect(call).rejects.toBeInstanceOf(LibraryError);
        await expect(call).rejects.toMatchObject({ code: step.expect.error.code });
      } else {
        expect(await call).toEqual(libraryValue(JSON.stringify(step.expect.ok)));
      }
      const { id, ...request } = libraryValue(sent) as { id: unknown };
      const { id: given, ...asked } = libraryValue(JSON.stringify(step.request)) as { id?: unknown };
      expect(id).toEqual(given ?? expect.any(Number));
      expect(request).toEqual(asked);
    }
  });

  it('sends bytes as base64 and reads them back', () => {
    const bytes = Uint8Array.from({ length: 70000 }, (_, i) => (i * 7) & 255);
    const text = libraryText({ op: 'put', files: [{ path: 'a.syx', bytes }] });
    expect(JSON.parse(text).files[0].bytes).toBe(Buffer.from(bytes).toString('base64'));
    expect((libraryValue(text) as { files: { bytes: Uint8Array }[] }).files[0].bytes).toEqual(bytes);
  });

  it.skipIf(!process.env.SYNP_CLI)('talks to synp serve', async () => {
    const dir = mkdtempSync(join(tmpdir(), 'synp-serve-'));
    try {
      cpSync(at('conformance/library/browse.index.json'), join(dir, 'browse.index.json'));
      const config = { userData: 'userData', watch: 0, sources: [{ id: 'lib', label: 'Library', root: 'library', path: null, index: ['browse.index.json'] }] };
      writeFileSync(join(dir, 'config.json'), JSON.stringify(config));
      const transport = serveTransport(process.env.SYNP_CLI!, join(dir, 'config.json'), { cwd: dir });
      const client = new LibraryClient(transport);
      try {
        await client.call({ op: 'refresh' });
        const page = await client.call({ op: 'search', query: { pack: 'lib/sounds' } });
        expect(page.rows.map((r) => r.name)).toEqual(['Glass Pad', 'Warm Pad', 'Dark Pad', 'Bright Lead', 'Hit']);
        const [first, second] = await Promise.all([
          client.call({ op: 'get', key: page.rows[0].key }),
          client.call({ op: 'search', query: { text: 'pad' } }),
        ]);
        expect(first.row.name).toBe('Glass Pad');
        expect(second.total).toBe(3);
        await expect(client.call({ op: 'get', key: 'h:0000000000000000' })).rejects.toMatchObject({ code: 'not-found' });
      } finally {
        await transport.close();
      }
    } finally {
      rmSync(dir, { recursive: true, force: true });
    }
  });
});
