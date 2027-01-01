# synp

**One patch library for synths and plug-ins.**

synp stores synth patches and packs in one file format, and searches all of them at once. Use it from C++ or TypeScript
in any plug-in, editor or web page.

![FSVR browsing a pack through synp](docs/fsvr-browser.png)

```mermaid
flowchart LR
  app["Your app"] -- "search · load · save" --> synp["synp"]
  synp --> packs[("Packs on disk")]
  synp --> catalog[("Search catalog")]
  server["Pack server<br/>online"] -. "download (planned)" .-> synp
```

## A pack and a patch

```text
Greatest Pads/            a pack: a folder, or one .synpack file
├── pack.json             title, author, cover, licence
├── cover.jpg
└── Warm Pad.synp         a patch: a zip
    ├── meta.json         name, synth, kind, category, tags, creators
    ├── patch.syx         what the synth loads
    └── preview.ogg       a clip to audition (optional)
```

## Use it

- **C++17**, for plug-ins and native apps: [cpp/](cpp/README.md)
- **TypeScript**, for the browser and Node: [ts/](ts/README.md)

Both pass the same [tests](conformance/README.md).

## The spec

- [Format](spec/format.md): patches, packs and tags
- [Catalog](spec/catalog.md): search
- [Library](spec/library.md) (draft): finding packs, saving, stars and undo
- [Browser](spec/browse.md) (draft): how a patch browser behaves
- [Download](spec/download.md) (draft, not built yet): getting packs from a server

## License

Code: [MIT](LICENSE). Spec and docs: [CC BY 4.0](LICENSE-spec). SQLite: public domain.
