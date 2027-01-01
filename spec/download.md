# synp download, version 1 (draft)

How a program gets packs and patches from a server: what it asks, what the server answers, and what it does with the
answer. An installer, an app, a library and a web page can all ask the same server in the same way, for any synth.

The files that travel are those of [format.md](format.md). "MUST", "SHOULD" and "MAY" are used as in RFC 2119.

This is a draft, and nothing here implements it yet. The library's `feed`, `install` and `update`
([library.md](library.md), section 10) will be built on it in a later version.

## 1. The model

```
client ──── what should I have? ────▶ server     a script that knows the packs, their versions and who gets which
       ◀─── a record for each pack ──
       ──── the record's url ───────▶ any host   the server itself, or wherever it keeps its files
       ◀─── the file ────────────────
```

- **Client.** The program that downloads. It knows one address, the server's, and keeps it in one setting.
- **Server.** It decides everything else: which packs, which version, where each file is. So that can change without a
  new version of the client.
- **Record.** What the server says about one pack or patch (section 3).

The address ends in the version of this document it speaks and a `/`: `https://example.com/packs/v1/`.

## 2. Requests

All are `GET`.

| Address | Answer |
| --- | --- |
| `<address>` | the packs and patches the product should have (section 3) |
| `<address><uid>` | the record of one pack or patch, by its uid (format.md, section 2) |
| a record's `url` | the file |

The first two take these parameters:

| Parameter | |
| --- | --- |
| `product` | the app, as the server names it: lower-case letters, digits and hyphens. Required without a uid |
| `version` | the app's version, `0.8.6`. Without it, the newest |
| `os` | `windows`, `macos`, `linux` or `web` |

```
https://example.com/packs/v1/?product=my-synth&version=1.2.0&os=windows
```

- A server ignores a parameter it does not know.
- A client sends nothing about its user in an address, now or later: addresses end up in logs. Its `User-Agent` names
  the program and no more.

## 3. Answers

A list is an object with `packs`, `patches` or both, each an array of records. A missing one is empty.

```json
{ "packs": [
    { "uid": "01MB8DBH00WVKHTA823EN2H2FB", "id": "templates", "title": "Templates", "version": "1.0.0",
      "status": "available", "file": "Templates.synpack", "size": 48213, "sha256": "…",
      "url": "https://example.com/packs/v1/01MB8DBH00WVKHTA823EN2H2FB/1.0.0?os=windows" },
    { "uid": "01MB8DMNZ0CRT8334GC09PYQ1A", "id": "big-leads", "title": "Big Leads",
      "status": "unavailable", "reason": "payment-required", "link": "https://example.com/big-leads" } ] }
```

The answer for one uid is its record alone.

| Member | |
| --- | --- |
| `uid` | which pack or patch it is, for good. Required |
| `id` | a pack's `id` (format.md, 7.1). It may change |
| `title` | what to show the user. It may change |
| `status` | `available` or `unavailable`. Required |
| `version` | the version offered, for people to read. Required when available |
| `file` | the name to keep it under (section 4). Required when available |
| `size`, `sha256` | the file's size in bytes, and the SHA-256 of its bytes in lower-case hex. Required when available |
| `url` | where the file is, a whole address. Required when available |
| `reason` | why it is unavailable |
| `link` | a web page about it, for the user to open. A client never opens it by itself |
| `signature` | kept for a later version |

| `reason` | |
| --- | --- |
| `withdrawn` | no longer given out. Who has it keeps it |
| `payment-required` | the user has not bought it |
| `unsupported` | no version of it works with this version of the product |

**Errors.** A request that fails has an HTTP status of 400 or more, and SHOULD have a body shaped as a library's error
(library.md, 6.1): `{ "error": { "code": "not-found", "message": "…" } }`. A parameter that is missing or wrong is 400
(`bad-request`); a product or uid the server does not know is 404 (`not-found`).

## 4. What a client does

1. **Ask.** An answer that is not JSON of the shape above is a failure, whatever its status: a hotel's sign-in page also
   answers 200.
2. **Skip what it has:** each record whose `sha256` is that of the file it holds for that `uid`.
3. **Download** each other `available` one under a temporary name in the folder it goes to. It stops when more than
   `size` bytes come.
4. **Check** the size and the SHA-256. When either is wrong, it deletes the temporary file.
5. **Put it in place,** renaming it over the old one. When the new version has another `file` name, the old file goes
   after the new one is there.

- **One at a time.** Each pack stands on its own: one that fails does not hold back the others.
- **What works stays.** A client never removes or changes a file it has until its replacement is checked. It keeps what
  is `unavailable` or no longer listed.
- **The server's choice.** It takes the version offered even when that is older than its own, so that a server can take
  a bad version back. It compares `sha256`, never `version`.
- **Its own files only.** It notes the `uid`, `file` and `sha256` of each file it puts down, and never replaces or
  removes another.
- **File names.** `file` ends in `.synpack` in `packs` and in `.synp` in `patches`. A client MUST refuse a record whose
  `file` could land outside its folder or is not a plain name on every system: one with a `/`, `\`, `:`, `*`, `?`, `"`,
  `<`, `>`, `|` or control character, one that starts with a `.`, and a device name of Windows (`CON.synpack`).
- **HTTPS.** A client MUST refuse any address that is not `https`, redirects among them. It MAY take `http` from its own
  computer (`localhost`), for tests.
- **Redirects.** It follows up to 5.

### 4.1 When it fails

| What happened | What a client does |
| --- | --- |
| No connection, one that breaks off or takes too long, HTTP 429 or 5xx | tries again, 3 times in all, waiting longer each time and at least as long as `Retry-After` asks. If that is too long to wait, it gives up at once |
| The wrong size or SHA-256 | the same |
| Any other HTTP status from 400 | gives up |
| A record it must refuse, or one with a required member missing | passes that record over |

Giving up is until the next time it would ask: the next start, or when the user says so. It leaves everything as it
was, and tells the user what is missing. A download starts again from the beginning; a client does not count on a server
that can resume one.

`unavailable` is an answer, not a failure: there is nothing to wait for or to try again.

## 5. What a server does

- **A version never changes.** The same `uid` and `version` are the same bytes for good. A fix is a new version.
- **A uid is one pack.** What is in it may grow and be corrected, but its patches keep their uids and their program
  numbers (format.md, 7.5), which songs refer to. A pack that renumbers them is a new pack, with a uid of its own.
- **The pack says the same.** A pack's `pack.json` has the `uid` and `version` of its record, so both are written before
  it is published. A patch's `meta.json` has its uid.
- **Names differ.** No two records of an answer have the same `file`, A to Z and a to z taken as the same.
- **The list fits.** It holds what works with the `version` asked for. What has no such version is left out; asked for
  by uid, it is `unsupported`.
- **Counting.** A server that counts downloads does so when the file is asked for, and SHOULD keep totals only, with no
  IP address and nothing that tells one user from another. A `url` may carry what it counts by, such as `os`; a client
  uses it exactly as given.
- **Not kept by caches.** Answers are sent with `Cache-Control: no-store`, so that a change is seen at once.
- **Web pages.** A server that is to serve web pages sends `Access-Control-Allow-Origin: *`, with its files too.

## 6. Later versions

- **What may be added** under the same address: members, parameters, reasons and other values. A client ignores members
  it does not know, takes an unknown `status` as `unavailable`, and an unknown `reason` as none.
- **What may not:** a member or a value never changes its meaning. A change that would break a client is version 2, at
  an address of its own (`…/v2/`), and version 1 keeps answering.
- **When a server moves,** the old address redirects to the new one for as long as clients that know it are in use.
- **Paid packs** will need to say who asks. That will travel in the `Authorization` header, never in an address, and a
  client sends it to the server's own host only, not on to where a redirect or a `url` leads.
- **Signatures.** `sha256` finds a damaged file, not a server someone broke into. `signature` is kept for that.
