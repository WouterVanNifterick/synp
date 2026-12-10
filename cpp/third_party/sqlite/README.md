# SQLite 3.53.4, as released

`sqlite3.c` and `sqlite3.h` from SQLite's amalgamation, copied as they are. SQLite is in the public domain
(https://www.sqlite.org/copyright.html).

| | |
| --- | --- |
| Version | 3.53.4 (`SQLITE_SOURCE_ID` 2026-07-24 19:02:57, check-in `bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc`) |
| From | https://www.sqlite.org/2026/sqlite-amalgamation-3530400.zip, 2,946,650 bytes, SHA3-256 `628a44cfe82c66aed1ccbbe85a562d2e33ebe64b3288981ed76285612227934e` |
| Checked | its check-in is the one sqlite.org's chronology (https://www.sqlite.org/chronology.html) gives for 3.53.4 |
| Copied | 2026-12-10. The zip's `shell.c` and `sqlite3ext.h` are left out: synp builds no shell and loads no extensions |

`cpp/CMakeLists.txt` builds it as `synp_sqlite3`, with FTS5 and without extension loading, unless the host gives its
own SQLite (`SYNP_SQLITE_TARGET`). So a build of synp needs no network. To take a newer SQLite, replace both files
from a newer amalgamation and change this file; the catalog needs FTS5 and the JSON functions (3.38 or later).
