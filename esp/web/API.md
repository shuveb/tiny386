# Disk manager HTTP API

Served by the board (`esp/main/web.c`) on port 80, no login. JSON bodies are UTF-8.
Every error from an API route is an HTTP status with `{"error": "text for the user"}`:
400 bad request, 404 not found, 409 in use / busy, 413 too big, 507 no space, 500 other.
"An image (or file) of that name exists" also carries `"code": "exists"`, so that a
client can tell it from the other 409s.
(A path that is no route, or a wrong method, gets the server's own plain-text 404 or 405.)

## Image ids

An image is named by `<dir>/<name>`: `dir` is `floppy` (`/sdcard/FLOPPY`), `hdd`
(`/sdcard/HDD`) or `builtin` (on-board flash, read-only), in lower case. `name` is an
upper-case 8.3 file name ending in `.IMG` (`GAMES.IMG`): only `*.IMG` files are listed
as images, and any other name under `floppy` or `hdd` answers 400. Built-in images are
shown the same way (`builtin/FREEDOS.IMG` for `/spiflash/freedos.img`); only their names
are matched without regard to case.

## State

`GET /api/state`

```json
{
  "drives": {
    "a": {"image": "builtin/FREEDOS.IMG", "path": "/spiflash/freedos.img", "fixed": false},
    "b": {"image": null, "path": null, "fixed": false},
    "c": {"image": "builtin/HD.IMG", "path": "/spiflash/hd.img", "fixed": false},
    "d": {"image": "hdd/GAMES.IMG", "path": "/sdcard/HDD/GAMES.IMG", "fixed": false}
  },
  "images": [
    {"id": "builtin/FREEDOS.IMG", "name": "FREEDOS.IMG", "dir": "builtin",
     "kind": "floppy", "size": 1474560, "builtin": true, "in_use": "a", "busy": false},
    {"id": "hdd/GAMES.IMG", "name": "GAMES.IMG", "dir": "hdd",
     "kind": "hd", "size": 528482304, "builtin": false, "in_use": "d", "busy": false}
  ],
  "sd": {"present": true, "state": "ok", "error": null,
         "fs": "exfat", "max_image": 137438952960,
         "total": 31902400512, "free": 30000000000},
  "hd_sizes_mb": [32, 64, 128, 256, 504, 1024, 2048, 4096, 8192, 16384, 32768],
  "job": null,
  "net": {"ip": "192.168.1.37", "hostname": "tiny386"},
  "paused": false
}
```

- `drives.X.image` is null when the drive is empty; it is also null, with `path` set,
  when the drive holds a file from outside the three folders (set in `tiny386.ini`).
- `drives.X.fixed` is true when the drive cannot be changed from here (the ini file
  made it a CD-ROM or the raw SD card); `PUT /api/drive/X` then answers 400.
- `in_use`: drive letter the image is attached to, or null. `busy`: the web side is
  reading or writing it (upload, download, browse) right now.
- `kind`: `floppy` or `hd`.
- `sd.present` false: no usable SD card; then only built-in images exist and nothing
  can be uploaded or created. `sd.state` says why: `none` (no card; the board looks
  for one only when it starts), `unreadable` (a card with no FAT32 or exFAT file
  system: it can be formatted, below), `formatting`; `ok` goes with `present` true.
  `sd.error`: null, or what is wrong with the card: why the last format failed, or,
  with state `ok`, something the user should know about a card that is mounted: it
  cannot be used (the `FLOPPY` and `HDD` folders could not be made), a format was
  asked for but the card could be read after all and was left alone, or an upload
  that broke off left the image it was replacing as `RESCUEn.IMG`.
- `sd.fs`: the card's file system, `exfat`, `fat32` or `fat16`; null without a readable
  card. `sd.max_image`: the largest image file, in bytes, the card can hold and the
  emulated drive can use: 137438952960 (128 GiB less one sector, where the drive's
  28-bit sector numbers end) on exFAT, 4294966784 (4 GiB less one sector) on FAT32
  and FAT16, whose files stop there; 0 without a readable card, and when the card's
  file system could not be read (`fs` is null then, with state `ok`: creating and
  uploading answer 500). Images of 4 GB and more need exFAT.
- `hd_sizes_mb`: the sizes `POST /api/images` takes.
- `job`: a running or just finished hard disk creation:
  `{"kind": "create", "name": "NEW.IMG", "done": 1048576, "total": 134217728, "error": null, "finished": false}`.
  It stays, with `finished: true` (and `error` set if it failed), until the next job.
- `paused`: the on-screen overlay is open on the board (the PC is paused).

## SD card

`POST /api/sd/format` with `{"confirm": "erase", "fs": "exfat"}` formats a card whose
state is `unreadable`: one partition, with the file system `fs` names: `exfat` (the
default when `fs` is left out, and what the page offers first: images up to 128 GiB, the
emulated drive's limit) or `fat32` (for devices that read nothing else; files, so images, stop
at 4 GB; FAT16 on a card under about 1 GB). **Everything on the card is
erased**; the page asks before it sends this. Answers 202 at once; `sd.state` in the
state is `formatting`, then `ok`, or `unreadable` again with `sd.error` saying why.
The card is erased only when a second look finds no file system on it: one that
cannot be read reliably is left alone (`unreadable`, with the reason), and one that
mounts after all becomes `ok` as it is, with a note in `sd.error`.
400: the body does not say `erase`, `fs` is something else, or there is no card. 409: the card is readable
(a readable card is never formatted from here), or a format is running.

## Drives

- A change that worked but could not be stored (it is lost at the board's next start)
  answers 500 with a text that says so; the drive has changed all the same.
- `PUT /api/drive/{a|b|c|d}` body `{"image": "hdd/GAMES.IMG"}` attaches, `{"image": null}`
  empties the drive. a/b take `floppy` kind images, c/d take `hd` kind. Floppy changes
  are live. **c/d reset the emulated PC.** 409 when the image is busy or already in
  another drive, 413 when it is bigger than the emulated drive can use (128 GiB). Returns `{"ok": true}`.
- `POST /api/reset` resets the emulated PC.
- `POST /api/defaults` forgets the stored drive choices: the drives go back to what
  `tiny386.ini` says, and the PC resets.

## Images

- `POST /api/images` body `{"name": "NEW.IMG", "size_mb": 128, "kind": "empty"}` creates
  a hard disk image in `hdd`. `size_mb` is one of `state.hd_sizes_mb` (32 MB to 32 GB).
  `kind`: `empty` (one formatted partition: FAT16 up to 2048, FAT32 from 4096) or
  `freedos` (the same, bootable, with FreeDOS). Returns 202 `{"ok": true}` at once;
  progress is in `state.job`.
  409 when the name exists (`"code": "exists"`) or a job is running, 507 when the card lacks the space
  (the image and 1 MB), 413 when the image would be bigger than `sd.max_image` (4096
  and up on a card that is not exFAT; the text says so). While it is made the image is listed as `busy`: it cannot be
  put in a drive, deleted or browsed.
- `PUT /api/images/{dir}/{name}` raw body = the image file. `dir` is `floppy` or `hdd`.
  `Content-Length` is required. Floppy images must be a standard floppy size (160 KB to
  3.84 MB: 163840, 184320, 327680, 368640, 737280, 1228800, 1474560, 1763328, 1802240,
  1884160, 2949120 ... 3932160); hard disk images are 2064384 bytes (4 cylinders) to
  `sd.max_image` and a multiple of 512 (413 above that); the firmware answers 400
  otherwise, after reading the whole body. One request carries at most 4 GB less one
  byte (the server's own 413 above that): bigger images go in parts, below. Add `?overwrite=1` to replace an existing image (without
  it 409 with `"code": "exists"` in the body beside `error`; the other 409s, an image
  in a drive or busy, have no `code`). The new image is complete on the card before the old one goes, so a broken
  upload leaves the old one as it was, and the card needs room for the new image and
  1 MB whatever it replaces (507; also when the card fills up while the image arrives).
  If the board loses power just as the new image takes the old one's name, the old
  one is listed as `RESCUE0.IMG` (to `RESCUE9.IMG`) at the next start.
- **In parts:** `PUT /api/images/{dir}/{name}?offset=N&total=T`, raw body = the bytes
  of the image from `N` on; `T` is the size of the whole image and the same in every
  part. Any upload that starts at 0 (the first part, or a whole
  upload, of any image) drops an unfinished upload in parts; every other part must start where the last one ended. Answers
  `{"ok": true, "received": M}` (`M` bytes are there now); the part that ends at `T`
  puts the image in place and answers as a whole upload does. The rules above hold for
  `T` (size, 413, 507) and `overwrite=1`, which goes on every part. `offset` and `total`
  go together (400 for one without the other, and for a part that is empty or reaches
  past `T`). 409 (no `code`) when `offset` or `total` do not continue the upload in
  progress: start again from 0. There is none after the board restarts, after 15
  minutes without a part, or after a part that was accepted and then failed
  (connection lost, write error, the image put in a drive meanwhile); a part refused
  with 400 or 409 leaves the upload as it was. A part can be any size
  under 4 GB; the page sends 32 MB at a time for files over 64 MB. Between parts the
  image is not `busy`. One upload in parts at a time.
- `DELETE /api/upload` drops an upload in parts that will not be finished (the page
  sends it when one is cancelled or fails after its first part was accepted, not
  when the first part was refused: the upload on the board may be someone else's);
  what arrived so far is deleted. `{"ok":
  true}` also when there was none. Without it the bytes stay on the card until the
  next upload starts, 15 minutes have passed or the board restarts.
- `GET /api/images/{dir}/{name}` downloads (`application/octet-stream`).
- `DELETE /api/images/{dir}/{name}` deletes. 409 when in use or busy; 400 for built-in.

## Files inside an image

`{image}` below is an image id (`hdd/GAMES.IMG`). All of these answer 409 while the
image is attached to a drive. `path` is a URL-encoded path inside the image, `/`
separated, starting with `/` (`/GAMES/KEEN`).

- `GET /api/fs/{image}?path=/GAMES`
  ```json
  {"path": "/GAMES", "readonly": false, "truncated": false,
   "free": 1234567, "total": 10000000,
   "entries": [
     {"name": "KEEN", "dir": true, "size": 0, "mtime": "2026-12-03T09:11:00"},
     {"name": "README.TXT", "dir": false, "size": 689, "mtime": "2026-12-03T09:11:00"}
   ]}
  ```
  `readonly` is true for built-in images. `truncated` is true when the folder has more
  entries than fit in one answer (about 400). 400 `{"error": ...}` when the image holds
  no FAT file system the firmware can read (FAT12, FAT16 and FAT32 are read); 409 when the browser's slot is taken for more
  than 3 s (FreeDOS being copied to a new image).
- `GET /api/file/{image}?path=/GAMES/README.TXT` downloads the file.
- `PUT /api/file/{image}?path=/GAMES/NEW.TXT` raw body = file content; replaces an
  existing file (409 when that file is read-only). The last path part must be a valid
  upper-case 8.3 name (`A-Z 0-9 _ - ~ ! # $ % & ( ) @ ^ { } '`), else 400. 507 when
  the image is full. The new content arrives under the name `~UPLOAD~.TMP` in the same
  folder and takes the file's place when complete, so a broken upload leaves the old
  file as it was; only when the image has no room for both is the old file overwritten
  in place.
- `DELETE /api/file/{image}?path=/GAMES/OLD` deletes a file or an **empty** folder
  (409 for a folder that is not empty; add `&recursive=1` to delete it with its content:
  400 when folders in it are nested more than 16 deep).
- `POST /api/mkdir/{image}?path=/GAMES/NEW` makes a folder (8.3 name rule as above).

## Clock

`POST /api/time` body `{"local": "2026-12-03T17:45:00"}` sets the board's clock (it has
no battery clock) to the browser's local time; file dates in images come from it. The
page sends it once when it loads.

## Static files

`GET /` and `GET /index.html` → `index.html`, `GET /app.js`, `GET /app.css`, all served gzip-encoded from the
firmware image. Nothing else is served; the page must not load anything from another
host.
