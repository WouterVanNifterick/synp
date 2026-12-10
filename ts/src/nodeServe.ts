/**
 * A transport to `synp serve` (spec/library.md, section 13) for Node: the command line started once, a request a line
 * in, each answer and event a line out. Answers are matched to requests by `id`, which `LibraryClient` always gives.
 */

import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';

import type { LibraryTransport } from './library';

export interface ServeTransport extends LibraryTransport {
  /** Ends `synp serve`, once it has answered what it was asked, and resolves when it has gone (and let go of its files). */
  close(): Promise<void>;
}

/** Starts `<synp> serve --library <config>`. */
export function serveTransport(synp: string, config: string, options: { cwd?: string } = {}): ServeTransport {
  const child = spawn(synp, ['serve', '--library', config], { cwd: options.cwd, stdio: ['pipe', 'pipe', 'inherit'] });
  const gone = new Promise<void>((resolve) => child.once('close', () => resolve()));
  const waiting = new Map<string, { resolve: (text: string) => void; reject: (error: Error) => void }>();
  const listeners = new Set<(event: string) => void>();
  const failAll = (error: Error) => {
    for (const w of waiting.values()) w.reject(error);
    waiting.clear();
  };
  child.on('error', failAll);
  child.on('exit', (code) => failAll(new Error(`synp serve ended (${code})`)));
  createInterface({ input: child.stdout! }).on('line', (line) => {
    if (!line.trim()) return;
    const head = JSON.parse(line) as { id?: unknown; event?: unknown };
    if (head.event !== undefined) {
      for (const listener of listeners) listener(line);
      return;
    }
    const id = String(head.id);
    const w = waiting.get(id);
    if (!w) return;
    waiting.delete(id);
    w.resolve(line);
  });
  return {
    send(request) {
      const { id } = JSON.parse(request) as { id?: unknown };
      if (id === undefined) return Promise.reject(new Error('a request to synp serve needs an id'));
      return new Promise((resolve, reject) => {
        waiting.set(String(id), { resolve, reject });
        child.stdin!.write(`${request.replace(/\r?\n/g, ' ')}\n`);
      });
    },
    listen(listener) {
      listeners.add(listener);
      return () => listeners.delete(listener);
    },
    async close() {
      if (child.exitCode === null) {
        child.stdin!.end();
        const late = setTimeout(() => child.kill(), 5000);
        await gone;
        clearTimeout(late);
      }
    },
  };
}
