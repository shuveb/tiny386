# Disk manager web UI

The page the board serves on port 80 to manage floppy, hard disk and CD images of the
emulated PC, and to change its settings (picture size on HDMI, volume ...). Vite + React + TypeScript + Tailwind, shadcn/ui-style components in
`src/components/ui/`. The HTTP API it talks to is in [`API.md`](API.md).

The built, gzipped page is committed in `../main/www/` (`index.html.gz`, `app.js.gz`,
`app.css.gz`), so **a firmware build needs no Node**. Rebuild and commit those three
files whenever something here changes.

## Develop

```sh
npm install
npm run dev          # http://localhost:5173/ with the mock API, no board needed
```

The mock (`mock/api.mjs`) implements all of `API.md` in memory and runs inside the Vite
dev server. Its state is changed for testing with `GET /mock/set?...`:

| Query | Effect |
|---|---|
| `sd=0` / `sd=1` | SD card removed / inserted |
| `unreadable=1` / `unreadable=0` | a card with no file system (it can be formatted) / readable again |
| `formatfail=1` | formatting the card fails |
| `fs=exfat` / `fs=fat32` / `fs=fat16` | the card's file system (exFAT at the start; FAT32 and FAT16 stop images at 4 GB) |
| `fs=unknown` | the card is there (`state` `ok`) but its file system could not be read: `fs` null, `max_image` 0, create and upload answer 500 |
| `sderror=<text>` / `sderror=` | `sd.error` set with state `ok` (a note about the card) / cleared |
| `paused=1` / `paused=0` | on-screen menu open / closed |
| `free=<bytes>` / `free=` | SD free space forced / computed again (for 507) |
| `busy=<image id>` / `idle=<image id>` | mark an image busy / not busy |
| `slow=1` | uploads are throttled, so progress bars can be seen |
| `partfail=<n>` / `partfail=0` | part `n` of an image upload (1 = the first, or a whole upload) fails with a 500 after it arrived / none fails |
| `jobfail=1` | the next "create hard disk" job fails half-way |
| `jobms=<ms>` | how long a create job takes (default 5000) |
| `settingsfail=1` / `settingsfail=0` | a change of settings takes effect but answers 500 "could not be stored" / is stored |
| `set=<key>:<value>` | a setting changed on the board itself, as from its on-screen menu (`set=volume:40`, `set=scale:4:3`: the value is what follows the first colon) |
| `mode=<W>x<H>` | the size of the PC's picture, its video mode (`mode=640x480`; 720x400 at the start) |
| `fixed=<letters>` / `fixed=` | drives that `tiny386.ini` uses for something else: `drives.X.fixed` is true and a change answers 400 (`fixed=e`) / none |
| `reset=1` | back to the initial images, drives and settings |

The answer is the mock's settings, with `upload` (the upload in parts in progress,
between two parts), `receiving` (the image a request is bringing right now) and `last`
(id, size and SHA-256 of the last image upload that finished).

`floppy/NOFS.IMG` is an image without a file system (400 from `/api/fs`).
The mock starts with the folders `hdd/WIN` (one image), `hdd/WIN/OLD` (empty),
`floppy/BOOT` (one image) and `cdrom/GAMES` (one CD image, `QUAKE.ISO`), three CD images
at the top of `cdrom` (`FD14LIVE.ISO`, `DRIVERS.ISO` and a raw dump, `WOLF3D.BIN`) and an empty CD-ROM drive
(drive `e`). CD images have no content in the mock, as nothing looks into them; of an uploaded one
it keeps whether it began with a raw sector's 12 sync bytes, which is what the CD-ROM
drive asks of an image that has a raw dump's size only. `/mock/set?foreign=<folder id>` puts a file that is no image
into a folder: it cannot be deleted then, as on the board.

## Build

```sh
npm run build        # tsc, vite build, scripts/pack.mjs
npm run preview      # http://localhost:8086/: ../main/www/*.gz as the board serves them + mock API
npm run test:e2e     # drives the preview in the installed Chrome (playwright-core), all pages
```

`vite build` writes exactly `dist/index.html`, `dist/app.js` and `dist/app.css` (fixed
names, one chunk, no source maps). `scripts/pack.mjs` then:

- fails if `dist/` holds any other file, or a file has a source map reference;
- fails if `index.html` refers to anything but `/app.js`, `/app.css` and `data:` URIs;
- fails on any absolute (`http://`, `https://`, `ws://`…) or protocol-relative URL the
  browser would load (`src=`, `href=`, `url()`, `@import`, `fetch()`, `import`, …), and
  on any other absolute URL that is not in its short whitelist of plain strings (XML
  namespace URIs, React's error link, Tailwind's licence comment). It prints what it
  let through;
- gzips the three files (level 9) into `../main/www/`, prints the sizes and fails if
  the total is over 1 MB.

Nothing is loaded from another host at run time: fonts are the system's, icons
(lucide) are in the bundle.
