# Disk manager HTTP API

Served by the board (`esp/main/web.c`) on port 80, no login. Besides the disks it has
the board's settings (picture size, volume: "Settings" below). JSON bodies are UTF-8.
Every error from an API route is an HTTP status with `{"error": "text for the user"}`:
400 bad request, 404 not found, 409 in use / busy, 413 too big, 507 no space, 500 other.
"The name is already taken" (an image, a folder, the target of a rename or of a file
upload) also carries `"code": "exists"`, so that a client can tell it from the other
409s; `POST /api/mkdir` on a name that is there answers the text without the code.
(A path that is no route, or a wrong method, gets the server's own plain-text 404 or 405.)

## Image ids

An image is named by `<dir>/<name>`: `dir` is `floppy` (`/sdcard/FLOPPY`), `hdd`
(`/sdcard/HDD`), `cdrom` (`/sdcard/CDROM`) or `builtin` (on-board flash, read-only), in
lower case. `name` is an upper-case 8.3 file name ending in `.IMG` (`GAMES.IMG`) under
`floppy` and `hdd`, and in `.ISO` or `.BIN` (`QUAKE.ISO`, `WOLF3D.BIN`) under `cdrom`: only `*.IMG` files are
listed as images there, only `*.ISO` and `*.BIN` files under `cdrom`, and a name with another ending
for its top folder answers 400 (`cdrom/GAMES.IMG`, `hdd/QUAKE.ISO`, `hdd/WOLF3D.BIN`). Built-in images are
shown the same way (`builtin/FREEDOS.IMG` for `/spiflash/freedos.img`); only their names
are matched without regard to case.

**CD images** are one file a disc, of one of two kinds: a plain ISO file (the disc's
2048-byte sectors one after the other), or a raw dump (2352-byte sectors, each
beginning with the 12 sync bytes `00 FF FF FF FF FF FF FF FF FF FF 00`: the `.bin` of a
BIN/CUE, CloneCD's `.img`). `.BIN` is meant for a raw dump and `.ISO` for a plain file,
but the drive tells the two by the file's first sector, not by its name. A cue sheet is
never stored or needed (nor a `.ccd` or `.sub`), there is no folder per disc, and audio
tracks do not play: of a disc with music, the data works. There are no built-in CD
images.

Under `floppy`, `hdd` and `cdrom` there can be **folders**, up to 4 below each other
(`state.folder_depth`): an image in one is `hdd/DOS/GAMES.IMG`, and the folder itself is
named `hdd/DOS` (its *folder id*; `floppy`, `hdd` and `cdrom` are the ids of the three
top folders, which are always there). A folder's name is 1 to 8 characters of `A-Z 0-9 _ - ~ ! # $ %
& ( ) @ ^ { } '`, without a dot (400 otherwise, also for a name in lower case). Folders
on the card with other names (long ones, ones with a dot) are not listed, nor is
anything in them. There are no folders under `builtin`. An image is a floppy, a hard
disk or a CD image by the top folder it is under, wherever below it lies.

## State

`GET /api/state`

```json
{
  "drives": {
    "a": {"image": "builtin/FREEDOS.IMG", "path": "/spiflash/freedos.img", "kind": "floppy", "fixed": false},
    "b": {"image": null, "path": null, "kind": "floppy", "fixed": false},
    "c": {"image": "builtin/HD.IMG", "path": "/spiflash/hd.img", "kind": "hd", "fixed": false},
    "d": {"image": "hdd/DOS/GAMES.IMG", "path": "/sdcard/HDD/DOS/GAMES.IMG", "kind": "hd", "fixed": false},
    "e": {"image": "cdrom/GAMES/QUAKE.ISO", "path": "/sdcard/CDROM/GAMES/QUAKE.ISO", "kind": "cd", "fixed": false}
  },
  "images": [
    {"id": "builtin/FREEDOS.IMG", "name": "FREEDOS.IMG", "folder": "builtin", "dir": "builtin",
     "kind": "floppy", "size": 1474560, "builtin": true, "in_use": "a", "busy": false},
    {"id": "hdd/DOS/GAMES.IMG", "name": "GAMES.IMG", "folder": "hdd/DOS", "dir": "hdd",
     "kind": "hd", "size": 528482304, "builtin": false, "in_use": "d", "busy": false},
    {"id": "cdrom/GAMES/QUAKE.ISO", "name": "QUAKE.ISO", "folder": "cdrom/GAMES", "dir": "cdrom",
     "kind": "cd", "size": 611319808, "builtin": false, "in_use": "e", "busy": false}
  ],
  "folders": ["hdd/DOS", "hdd/DOS/OLD", "floppy/BOOT", "cdrom/GAMES"],
  "folder_depth": 4,
  "truncated": false,
  "sd": {"present": true, "state": "ok", "error": null,
         "fs": "exfat", "max_image": 137438952960,
         "total": 31902400512, "free": 30000000000},
  "hd_sizes_mb": [32, 64, 128, 256, 504, 1024, 2048, 4096, 8192, 16384, 32768],
  "job": null,
  "net": {"ip": "192.168.1.37", "hostname": "espc386"},
  "clock": {"local": "2026-12-03T17:45:07", "source": "sntp", "utc_offset": 330},
  "paused": false
}
```

- The drives: `a` and `b` are the floppy drives, `c` and `d` the hard disks, `e` the
  PC's CD-ROM drive (ATAPI, on the secondary IDE channel). `e` is this API's name for
  it, not its letter in the PC: DOS gives the CD-ROM the first free letter after the
  hard disks (D: with one hard disk), so the page calls it "CD-ROM".
- `drives.X.kind`: the kind of image the drive takes: `floppy` (a, b), `hd` (c, d),
  `cd` (e).
- `drives.X.image` is null when the drive is empty; it is also null, with `path` set,
  when the drive holds a file from outside the image folders (set in `tiny386.ini`).
- `drives.X.fixed` is true when the drive cannot be changed from here (the ini file
  made it a CD-ROM or the raw SD card; for `e`: the ini file uses that IDE position
  for something else); `PUT /api/drive/X` then answers 400.
- `in_use`: the drive the image is in (`a` to `e`), or null. `busy`: the web side is
  reading or writing it (upload, download, browse) right now.
- `kind`: `floppy`, `hd` or `cd`.
- `images[].folder`: the id of the folder the image is in (its id without the name).
  `folders`: the folders made on the card, every one with its full id, in no order
  (`floppy`, `hdd` and `cdrom` themselves are not in it); empty without a card. At most 160
  images and 64 folders are listed, over the three top folders together; `truncated` is true when the card holds more, or
  when a folder could not be read: the lists are then not everything on the card (a
  folder may hold images that are not shown). `busy` is also true for every image in a folder
  that is being moved or deleted.
- `sd.present` false: no usable SD card; then only built-in images exist and nothing
  can be uploaded or created. `sd.state` says why: `none` (no card; the board looks
  for one only when it starts), `unreadable` (a card with no FAT32 or exFAT file
  system: it can be formatted, below), `formatting`; `ok` goes with `present` true.
  `sd.error`: null, or what is wrong with the card: why the last format failed, or,
  with state `ok`, something the user should know about a card that is mounted: it
  cannot be used (the `FLOPPY`, `HDD` and `CDROM` folders could not be made), a format was
  asked for but the card could be read after all and was left alone, or an upload
  that broke off left the image it was replacing as `RESCUEn.IMG` (a CD image:
  `RESCUEn.ISO`).
- `sd.fs`: the card's file system, `exfat`, `fat32` or `fat16`; null without a readable
  card. `sd.max_image`: the largest image file, in bytes, the card can hold and the
  emulated drive can use: 137438952960 (128 GiB less one sector, where the drive's
  28-bit sector numbers end) on exFAT, 4294966784 (4 GiB less one sector) on FAT32
  and FAT16, whose files stop there; 0 without a readable card, and when the card's
  file system could not be read (`fs` is null then, with state `ok`: creating and
  uploading answer 500). Images of 4 GB and more need exFAT. CD images have the same
  limit.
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
- `PUT /api/drive/{a|b|c|d|e}` body `{"image": "hdd/GAMES.IMG"}` attaches, `{"image": null}`
  empties the drive. a/b take `floppy` kind images, c/d take `hd` kind, e takes `cd`
  kind (`{"image": "cdrom/GAME.ISO"}` puts a disc in, `{"image": null}` ejects it); an
  image of another kind answers 400, and so does a CD image the drive cannot read: one
  whose size is a whole number of 2352-byte sectors but not of 2048-byte ones, and that
  does not begin with the sync bytes of a raw dump. Floppy and CD changes
  are live: the PC is not reset, and sees the new disc at its next access. **c/d reset the emulated PC.** 404 when there is no such image, 409 when the image is busy or already in
  another drive, 413 when it is bigger than the emulated drive can use (128 GiB). Returns `{"ok": true}`.
- `POST /api/reset` resets the emulated PC.
- `POST /api/defaults` forgets the stored drive choices, that of the CD-ROM drive among
  them: the drives go back to what `tiny386.ini` says, and the PC resets.

## Images

- `POST /api/images` body `{"name": "NEW.IMG", "size_mb": 128, "kind": "empty"}` creates
  a hard disk image in `hdd`, or, with `"folder": "hdd/DOS"`, in that folder (404 when
  it is not there, 400 for one under `floppy` or `cdrom`: only hard disk images are
  made here). `size_mb` is one of `state.hd_sizes_mb` (32 MB to 32 GB).
  `kind`: `empty` (one formatted partition: FAT16 up to 2048, FAT32 from 4096) or
  `freedos` (the same, bootable, with FreeDOS). Returns 202 `{"ok": true}` at once;
  progress is in `state.job`.
  409 when the name exists (`"code": "exists"`) or a job is running, 507 when the card lacks the space
  (the image and 1 MB), 413 when the image would be bigger than `sd.max_image` (4096
  and up on a card that is not exFAT; the text says so). While it is made the image is listed as `busy`: it cannot be
  put in a drive, deleted or browsed.
- `PUT /api/images/{dir}/{name}` raw body = the image file. `dir` is `floppy`, `hdd` or
  `cdrom`, or a folder under one of them (`/api/images/hdd/DOS/NEW.IMG`,
  `/api/images/cdrom/GAMES/QUAKE.ISO`; 404 when the folder is
  not there: an upload makes no folders). The name ends in `.IMG` under `floppy` and
  `hdd` and in `.ISO` or `.BIN` under `cdrom` (400 otherwise).
  `Content-Length` is required. Floppy images must be a standard floppy size (160 KB to
  3.84 MB: 163840, 184320, 327680, 368640, 737280, 1228800, 1474560, 1763328, 1802240,
  1884160, 2949120 ... 3932160); hard disk images are 2064384 bytes (4 cylinders) to
  `sd.max_image` and a multiple of 512 (413 above that); CD images are a whole number
  of 2048-byte sectors, 34816 bytes (17 sectors) at least, or, a raw dump, a whole
  number of 2352-byte sectors, 39984 bytes (17 sectors) at least, and `sd.max_image`
  at most (413 above that; 400 "Not the size of a CD image" for the others, whatever
  the name ends in); the firmware answers 400
  otherwise, after reading the whole body. What is in the file is not looked at when it is uploaded. One request carries at most 4 GB less one
  byte (the server's own 413 above that): bigger images go in parts, below. Add `?overwrite=1` to replace an existing image (without
  it 409 with `"code": "exists"` in the body beside `error`; the other 409s, an image
  in a drive or busy, have no `code`). The new image is complete on the card before the old one goes, so a broken
  upload leaves the old one as it was, and the card needs room for the new image and
  1 MB whatever it replaces (507; also when the card fills up while the image arrives).
  If the board loses power just as the new image takes the old one's name, the old
  one is listed as `RESCUE0.IMG` (to `RESCUE9.IMG`) at the next start; a CD image as
  `RESCUE0.ISO` (to `RESCUE9.ISO`), also one that was called `.BIN`. All of this is the same for the three kinds.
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
- `GET /api/images/{dir}/{name}` downloads (`application/octet-stream`). 409 when the
  image is in a drive.
- `DELETE /api/images/{dir}/{name}` deletes. 409 when in use or busy; 400 for built-in.
- A CD image is uploaded, downloaded, renamed, moved and deleted like the others, and
  like them not while it is in its drive (409). A download is the file as it is
  stored: a raw dump stays one.

## Folders of images

- `POST /api/folders` body `{"path": "hdd/DOS"}` makes a folder. The folder it goes
  into must be there (404). 409 with `"code": "exists"` when the name is taken, 400
  for a bad name, a fifth level, or when 64 folders are there.
- `DELETE /api/folders/hdd/DOS` deletes an empty folder (409 when something is in it).
  With `?recursive=1` the images and folders in it are deleted too. Every `*.IMG` in it (under `cdrom`: every `*.ISO` and `*.BIN`) goes, also one a
  cut list (`truncated`) did not show. Files that are not images are never deleted: they stay, the folders
  they are in with them, and the answer is 409 saying so (everything else in it is
  gone by then).
  409 without anything deleted when an image in the folder is in a drive or busy.
- `POST /api/move` body `{"from": "hdd/A.IMG", "to": "hdd/DOS/B.IMG"}` renames or moves
  an image (both ids end in `.IMG`, or, under `cdrom`, each in `.ISO` or `.BIN`: a CD image
  can be renamed from one to the other; 400 for a name
  that does not end as its top folder wants), or, with two folder ids
  (`{"from": "hdd/DOS", "to": "hdd/OLD/DOS"}`), a folder with all that is in it.
  The same id twice does nothing (200). 404 when `from` or the folder `to` goes into
  is not there; 409 with `"code": "exists"` when `to` is; 409 when the image, or an
  image in the folder, is in a drive or busy; 400 for a move between two of `floppy`,
  `hdd` and `cdrom`, a folder into itself, a move that would put folders more than 4 deep, the
  top folders themselves and anything `builtin`. A drive's stored choice does not
  follow a move, which is one reason an image in a drive cannot be moved.

## Files inside an image

`{image}` below is the id of a floppy or hard disk image (`hdd/GAMES.IMG`). **A CD
image cannot be looked into:** for an image under `cdrom` every route of this section
answers 400 "CD images cannot be looked into", whether it is in the drive or not. All of these answer 409 while the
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
- `POST /api/rename/{image}?path=/GAMES/OLD.TXT&to=/DOCS/NEW.TXT` renames or moves a
  file or a folder (with its content) inside the image. The last part of `to` follows
  the 8.3 name rule (400); the folder it names must be there (404). 409 with
  `"code": "exists"` when `to` is taken; 400 for a folder moved into itself and for
  the top folder. The same path twice does nothing.

## Settings

What the user changes while the PC runs: how big its picture is on HDMI, the volume.
The same settings are in the board's on-screen menu. A change is in force at once,
without a reset of the PC, and is stored on the board.

`GET /api/settings`

```json
{
  "settings": [
    {"key": "scale", "label": "Picture size", "help": "Actual size: ...",
     "type": "choice", "value": "4:3", "default": "1x",
     "choices": [{"value": "1x", "label": "Actual size"},
                 {"value": "4:3", "label": "Full height, 4:3"},
                 {"value": "square", "label": "Largest, square pixels"}]},
    {"key": "filter", "label": "Scaling", "help": "...", "type": "choice",
     "value": "smooth", "default": "smooth",
     "choices": [{"value": "sharp", "label": "Sharp"}, {"value": "smooth", "label": "Smooth"}]},
    {"key": "gfx_fps", "label": "Graphics refresh", "help": "...", "type": "number",
     "value": 10, "default": 10, "min": 5, "max": 30, "step": 5, "unit": "per second",
     "zero": null},
    {"key": "volume", "label": "Volume", "help": "...", "type": "number",
     "value": 80, "default": 80, "min": 0, "max": 100, "step": 5, "unit": "%", "zero": "Off"},
    {"key": "panel", "label": "Drive panel", "help": "...", "type": "choice",
     "value": "on", "default": "on",
     "choices": [{"value": "off", "label": "Off"}, {"value": "on", "label": "On"}]}
  ],
  "picture": "640x400 shown 960x720"
}
```

- A setting of type `choice` has one of its `choices` as its value, a string; one of
  type `number` a whole number from `min` to `max` (`step` is what a slider should move
  by; every whole number in between is taken; `zero` is what the value 0 is called,
  or null). `label`, `help` and the choices' labels
  are text for the user. A page should show whatever is in the list: more settings
  will come.
- `scale`: `1x` shows the PC's picture a pixel for a pixel; `4:3` scales it up to the
  full height of the 1280x720 frame, 960x720, the shape a PC monitor gives every video
  mode; `square` scales it up as far as it goes with the shape of the picture as the
  VGA puts it out (640x400 becomes 1152x720, and so does a 320x200 mode, which the
  VGA puts out as 640x400; text of 720x400 becomes 1280x711, or 1192x662 with the
  drive panel on, which keeps 88 columns on the left). **No value
  fills the frame by changing the picture's shape.** `filter` is how the scaled
  picture is made: `smooth` (each pixel on HDMI is the mean of what it covers) or
  `sharp` (nearest pixel).
- `gfx_fps`: how often a second a graphics mode's video memory is looked at for
  changes. `volume`: 0 is silence.
- `panel`: the drive panel on HDMI, a small strip in the frame's top left corner, in
  the black bar beside the picture, with a drawing, the letter and the image's name
  for each drive and lights for reads (green) and writes (pink; the CD drive, labelled
  CD, has only the first). `off`: the
  bar is black.
- `picture`: the size of the PC's picture right now (its video mode) and the size it
  is shown at on HDMI. After a change of `scale` it follows within a tenth of a
  second or so, not in the answer to that request (up to a second while the board's
  own menu is open). While that menu is open over a video mode smaller than the
  menu, a scaled view shows the whole 800x600 buffer, and that is what this says.
  When scaling cannot be done the text says so: `720x400 shown 720x400 (no memory
  for scaling)`.

`POST /api/settings` body `{"scale": "4:3", "volume": 60}`: any number of the settings,
by `key`. All values are checked before one is changed: 400 for a value that is not
one of the setting's (a number as a string, a choice that is not listed, a number
outside `min` to `max` or not whole, `true`, `null`, a list) or a body that names no
setting, and then nothing has changed.
The answer is the same as `GET /api/settings` gives, after the change. 500 with the
text "Changed, but it could not be stored: ..." when the values are in force but the
board could not store them: they are gone at its next start.

`POST /api/settings/defaults` puts every setting back to its `default`; same answers.

## Clock

The board's clock is the emulated PC's (its CMOS clock gives the board's time whenever
it is read) and dates the files written into images. The board has no battery clock:
the time comes from network time (SNTP, when the LAN has a way to a time server), from
this request, or from what the board last stored. It runs in local time.

`POST /api/time` body `{"local": "2026-12-03T17:45:00", "utc_offset": 330}`: the
browser's local time and its offset from UTC in minutes, east positive (-720 to 840);
either or both. The time is taken unless the board has network time, which it keeps;
the offset is always taken and stored (network time is UTC: the board adds it). The
page sends both once when it loads. 400 for a time that is none or before 2026, an
offset out of range or not a whole number, or a body with neither; 500 when it is in
force but could not be stored.

`GET /api/state` has `"clock": {"local": "2026-12-03T17:45:07", "source": "sntp",
"utc_offset": 330}`: the board's time now and where it is from: `none` (never set,
1970), `stored` (from before a restart, or the time last stored), `browser` (this
request), `sntp` (network time).

## Static files

`GET /` and `GET /index.html` → `index.html`, `GET /app.js`, `GET /app.css`, all served gzip-encoded from the
firmware image. Nothing else is served; the page must not load anything from another
host.
