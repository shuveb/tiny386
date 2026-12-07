// In-memory mock of the disk manager API (see ../API.md). No dependencies.
// Used by the Vite dev server (vite.config.ts) and by mock/server.mjs.
//
// Extra endpoint for testing, not part of the firmware:
//   GET /mock/set?sd=0|1&unreadable=0|1&formatfail=0|1&paused=0|1&free=<bytes>&busy=<image id>&idle=<image id>
//                &foreign=<folder id>&slow=0|1&jobfail=0|1&jobms=<ms>&fs=exfat|fat32|fat16|unknown&sderror=<text>
//                &partfail=<n>&fixed=<drive letter>&reset=1
// It answers with the current mock settings.
//
// Images have a size and a file tree but no content (of a CD image only `raw` is kept:
// whether it began with a raw sector's sync bytes): an upload is counted, hashed
// (SHA-256 of the bytes in the order they came, in `last` of the settings) and thrown
// away, so an image of many GB costs no memory.

import { createHash } from "node:crypto";

const NAME_CHARS = "A-Z0-9_\\-~!#$%&()@^{}'";
const NAME_RE = new RegExp(`^[${NAME_CHARS}]{1,8}(\\.[${NAME_CHARS}]{1,3})?$`);
// The floppy formats of misc.c (fmt[]): sectors per track, tracks, heads. 160 KB to 3.84 MB.
const FLOPPY_SIZES = new Set(
  [
    [18, 80, 2], [20, 80, 2], [21, 80, 2], [21, 82, 2], [21, 83, 2], [22, 80, 2], [23, 80, 2], [24, 80, 2],
    [36, 80, 2], [39, 80, 2], [40, 80, 2], [44, 80, 2], [48, 80, 2],
    [9, 80, 2], [10, 80, 2], [10, 82, 2], [10, 83, 2], [13, 80, 2], [14, 80, 2],
    [15, 80, 2], [18, 82, 2], [18, 83, 2], [11, 80, 2],
    [9, 40, 2], [9, 40, 1], [10, 41, 2], [10, 42, 2], [8, 40, 2], [8, 40, 1],
  ].map(([sec, tracks, heads]) => sec * tracks * heads * 512),
);
const HD_SIZES_MB = [32, 64, 128, 256, 504, 1024, 2048, 4096, 8192, 16384, 32768];
const KEEP_DATA_MAX = 4 * 1024 * 1024; // uploaded file content kept up to this size
const MB = 1024 * 1024;

let S; // all mock state, see reset()

function pad(n) {
  return String(n).padStart(2, "0");
}
function now() {
  const d = new Date(Date.now() + S.clockOffset);
  return (
    `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())}` +
    `T${pad(d.getHours())}:${pad(d.getMinutes())}:${pad(d.getSeconds())}`
  );
}

const dir = (name, children = [], mtime = "2026-12-03T09:11:00") => ({
  name, dir: true, size: 0, mtime, children,
});
const file = (name, size, mtime = "2026-12-03T09:11:00", data = null) => ({
  name, dir: false, size, mtime, data,
});

function freedosFiles() {
  return [
    file("KERNEL.SYS", 46485, "2025-04-02T12:00:00"),
    file("COMMAND.COM", 87772, "2025-04-02T12:00:00"),
    file("FDCONFIG.SYS", 412, "2026-12-01T18:30:00", Buffer.from("DEVICE=\\FREEDOS\\HIMEMX.EXE\r\nDOS=HIGH\r\nFILES=40\r\n")),
    file("FDAUTO.BAT", 301, "2026-12-01T18:30:00", Buffer.from("@ECHO OFF\r\nPATH A:\\FREEDOS\r\nCTMOUSE\r\n")),
    dir("FREEDOS", [
      file("HIMEMX.EXE", 6877, "2025-04-02T12:00:00"),
      file("CTMOUSE.EXE", 20538, "2025-04-02T12:00:00"),
      file("EDIT.EXE", 68166, "2025-04-02T12:00:00"),
      file("MEM.EXE", 30494, "2025-04-02T12:00:00"),
    ]),
  ];
}

/** folder: "builtin", "floppy", "hdd", "cdrom", or a folder on the card below the last three ("hdd/WIN"). */
function image(folder, name, kind, size, root) {
  const dirName = folder.split("/")[0];
  return {
    // (the board spells every id in upper case, also for the built-in images)
    id: `${folder}/${name.toUpperCase()}`, name, folder, dir: dirName, kind, size,
    builtin: dirName === "builtin", busy: 0, root,
  };
}

// The settings, as esp/main/settings.c has them.
const SETTINGS = [
  {
    key: "scale", label: "Picture size", type: "choice", default: "1x",
    help: "Actual size: one HDMI pixel for each dot the VGA puts out, small. Full height, 4:3: fills the height in the shape a PC monitor gives every mode. Largest, square pixels: as big as fits in the shape of the VGA's own dots (640x400 for a 320x200 mode); text is as wide as fits. The picture is never pulled out of shape to fill the screen. Bigger pictures cost the PC some speed.",
    choices: [
      { value: "1x", label: "Actual size" },
      { value: "4:3", label: "Full height, 4:3" },
      { value: "square", label: "Largest, square pixels" },
    ],
  },
  {
    key: "filter", label: "Scaling", type: "choice", default: "smooth",
    help: "For the two scaled sizes. Smooth: even letters and lines, slightly soft edges. Sharp: hard edges, but some rows and columns come out thicker than others.",
    choices: [
      { value: "sharp", label: "Sharp" },
      { value: "smooth", label: "Smooth" },
    ],
  },
  {
    key: "gfx_fps", label: "Graphics refresh", type: "number", default: 10, min: 5, max: 30, step: 5, unit: "per second", zero: null,
    help: "How often a second a graphics picture is looked at for changes. More is smoother to watch and leaves the PC less time: games get fewer frames of their own done. Text is not affected.",
  },
  {
    key: "volume", label: "Volume", type: "number", default: 80, min: 0, max: 100, step: 5, unit: "%", zero: "Off",
    help: "Of the headphone socket: Sound Blaster, AdLib and the PC speaker together. 0 is silence.",
  },
  {
    key: "panel", label: "Drive panel", type: "choice", default: "on",
    help: "The small strip in the top left corner: which image is in each drive, with a green light for reads and a pink one for writes. Off: the bar is plain black. With it on, the widest pictures of Largest, square pixels (text, and 640x350 graphics) are a little smaller, to leave it room.",
    choices: [
      { value: "off", label: "Off" },
      { value: "on", label: "On" },
    ],
  },
];
const SETTINGS_NOT_STORED = "Changed, but it could not be stored: it is gone at the next start";

/** "640x400 shown 960x720": the picture's size and what the scale setting makes of it on 1280x720. */
function pictureText() {
  const [w, h] = S.mode.split("x").map(Number);
  let dw = w, dh = h;
  if (S.settings.scale === "4:3") [dw, dh] = [960, 720];
  else if (S.settings.scale === "square") {
    // (hdmi_scale_fit_beside(): the drive panel keeps 88 columns on the left)
    const fit = (fw) => (720 * w <= fw * h ? [Math.floor((720 * w) / h) & ~3, 720] : [fw, Math.floor((fw * h) / w)]);
    [dw, dh] = fit(1280);
    if (S.settings.panel === "on" && (((1280 - dw) / 2) & ~3) < 88) [dw, dh] = fit(1192);
  }
  return `${w}x${h} shown ${dw}x${dh}`;
}
function settingsJson() {
  return { settings: SETTINGS.map((d) => ({ ...d, value: S.settings[d.key] })), picture: pictureText() };
}
/** POST /api/settings: every setting in the body is checked before one is changed. */
async function settingsPost(req, res) {
  const body = await readJson(req);
  if (!body) return fail(res, 400, "Bad request");
  const changes = {};
  for (const d of SETTINGS) {
    if (!(d.key in body)) continue;
    const v = body[d.key];
    const good = d.type === "choice"
      ? typeof v === "string" && d.choices.some((c) => c.value === v)
      : typeof v === "number" && Number.isInteger(v) && v >= d.min && v <= d.max;
    if (!good) return fail(res, 400, `Not a value for ${d.key}`);
    changes[d.key] = v;
  }
  if (Object.keys(changes).length === 0) return fail(res, 400, "No setting in the request");
  Object.assign(S.settings, changes);
  if (S.settingsFail) return fail(res, 500, SETTINGS_NOT_STORED);
  send(res, 200, settingsJson());
}

function reset() {
  const images = new Map();
  const add = (im) => images.set(im.id, im);
  add(image("builtin", "freedos.img", "floppy", 1474560, dir("", freedosFiles())));
  add(image("builtin", "hd.img", "hd", 12386304, dir("", [
    dir("DOSBENCH", [
      file("BENCH.BAT", 2210),
      dir("DOOM", [file("DOOM.EXE", 715493), file("DOOM1.WAD", 4196020)]),
      dir("3DBENCH", [file("3DBENCH.EXE", 86312)]),
    ]),
    dir("TOPBENCH", [file("TOPBENCH.EXE", 104857), file("DATABASE.INI", 189440)]),
    dir("GAMES", [
      file("README.TXT", 689, "2026-12-03T09:11:00", Buffer.from("Games on this disk\r\n\r\nDAVE\\DAVE.EXE   Dangerous Dave\r\n")),
      dir("DAVE", [file("DAVE.EXE", 172848)]),
      dir("KEEN", [file("KEEN1.EXE", 99974), file("EGAHEAD.CK1", 15568)]),
    ]),
  ])));
  add(image("floppy", "DOS622.IMG", "floppy", 1474560, dir("", [
    file("IO.SYS", 40774, "1994-05-31T06:22:00"),
    file("MSDOS.SYS", 38138, "1994-05-31T06:22:00"),
    file("COMMAND.COM", 54645, "1994-05-31T06:22:00"),
  ])));
  add(image("floppy", "UTILS.IMG", "floppy", 737280, dir("", [
    file("README.TXT", 1200, "2026-11-20T10:00:00", Buffer.from("Utilities floppy\r\n")),
    dir("NC", [file("NC.EXE", 3250), file("NCMAIN.EXE", 182000)]),
    dir("EMPTY", []),
  ])));
  add(image("floppy", "NOFS.IMG", "floppy", 1474560, null)); // no FAT file system
  add(image("hdd", "GAMES.IMG", "hd", 528482304, dir("", [
    dir("GAMES", [
      dir("KEEN", [file("KEEN4E.EXE", 263488), file("GAMEMAPS.CK4", 53418)]),
      dir("DOOM", [file("DOOM.EXE", 715493), file("DOOM1.WAD", 4196020)]),
      file("README.TXT", 689, "2026-12-03T09:11:00", Buffer.from("Games\r\n")),
    ]),
    file("AUTOEXEC.BAT", 120, "2026-11-28T21:05:00", Buffer.from("@ECHO OFF\r\nPROMPT $P$G\r\n")),
    file("CONFIG.SYS", 88, "2026-11-28T21:05:00", Buffer.from("FILES=40\r\nBUFFERS=20\r\n")),
  ])));
  add(image("hdd", "WORK.IMG", "hd", 67108864, dir("", [dir("TP7", [file("TURBO.EXE", 402698)]), dir("SRC", [])])));
  add(image("hdd", "WIN31.IMG", "hd", 134217728, dir("", [dir("WINDOWS", [file("WIN.COM", 44170), dir("SYSTEM", [file("KRNL386.EXE", 76400)])])])));

  add(image("hdd/WIN", "WIN95.IMG", "hd", 268435456, dir("", [dir("WINDOWS", [file("WIN.COM", 22679)])])));
  add(image("floppy/BOOT", "DOS5.IMG", "floppy", 1474560, dir("", [file("COMMAND.COM", 47845, "1991-04-09T05:00:00")])));
  // CD images: plain ISO files, whole 2048-byte sectors; they cannot be looked into
  add(image("cdrom", "FD14LIVE.ISO", "cd", 201728 * 2048, null));
  add(image("cdrom", "DRIVERS.ISO", "cd", 9216 * 2048, null));
  add(image("cdrom/GAMES", "QUAKE.ISO", "cd", 298496 * 2048, null));
  // a raw dump (2352-byte sectors), as the .bin of a BIN/CUE is
  add({ ...image("cdrom", "WOLF3D.BIN", "cd", 9000 * 2352, null), raw: true });

  S = {
    images,
    folders: new Set(["hdd/WIN", "hdd/WIN/OLD", "floppy/BOOT", "cdrom/GAMES"]),
    foreign: new Set(),
    jobFolder: null,
    drives: { a: "builtin/FREEDOS.IMG", b: null, c: "builtin/HD.IMG", d: null, e: null },
    fixed: new Set(),   // drives tiny386.ini uses for something else (drives.X.fixed)
    sd: true,
    sdState: "ok",      // none | ok | unreadable | formatting (S.sd is true only with "ok")
    sdError: null,
    sdFs: "exfat",      // exfat | fat32 | fat16, or null: mounted, but the board could not read which
    sdNote: null,       // sd.error with state "ok": a note about a card that is mounted
    upload: null,       // an upload in parts, between two parts: { id, total, received, parts, hash }
    receiving: null,    // id of the image a request is bringing right now
    partFail: 0,        // part of that number (1 = the first) fails with a 500 after it arrived
    last: null,         // the last image upload that finished: { id, size, sha256 }
    formatFail: false,
    sdTotal: 31902400512,
    sdFreeOverride: null,
    paused: false,
    slow: false,
    jobFail: false,
    jobMs: 5000,
    job: null,
    jobTimer: S?.jobTimer ?? null,
    clockOffset: 0,
    clockSource: "stored",   // none, stored, browser, sntp (hostclock.c)
    utcOffset: 0,
    resets: 0,
    settings: Object.fromEntries(SETTINGS.map((d) => [d.key, d.default])),
    settingsFail: false, // POST /api/settings changes the value but answers "not stored" (500)
    mode: "720x400",     // the size of the PC's picture (its video mode)
  };
  if (S.jobTimer) clearInterval(S.jobTimer);
  S.jobTimer = null;
}
reset();

const DEFAULT_DRIVES = { a: "builtin/FREEDOS.IMG", b: null, c: "builtin/HD.IMG", d: null, e: null };
const LETTERS = "abcde";
/** The kind of image a drive takes: a, b floppies, c, d hard disks, e the CD-ROM drive. */
const driveKind = (l) => (l === "e" ? "cd" : l === "c" || l === "d" ? "hd" : "floppy");
const KIND_WORD = { floppy: "floppy", hd: "hard disk", cd: "CD" };
const SD_DIR = { floppy: "FLOPPY", hdd: "HDD", cdrom: "CDROM" };
/** What the board takes as a CD image upload: whole 2048-byte sectors, 17 at least. */
const CD_SECTOR = 2048;
const CD_MIN = 17 * CD_SECTOR;
/** ... or, a raw dump, whole 2352-byte sectors, 17 at least. */
const RAW_SECTOR = 2352;
const RAW_MIN = 17 * RAW_SECTOR;
const cdSizeOk = (size) =>
  (size % CD_SECTOR === 0 && size >= CD_MIN) || (size % RAW_SECTOR === 0 && size >= RAW_MIN);
/** How a raw sector starts. */
const RAW_SYNC = Buffer.from([0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0]);
const NO_CD_FS = "CD images cannot be looked into";
/** What the board takes as a hard disk image upload (web.c, image_put). */
const HD_MIN = 4 * 1008 * 512;
/** sd.max_image: where the drive's 28-bit sector numbers end, or the largest FAT file. */
const MAX_IMAGE_EXFAT = (2 ** 28 - 1) * 512;
const MAX_IMAGE_FAT = 4 * 1024 * MB - 512;
/** One request carries at most 4 GB less one byte. */
const REQUEST_MAX = 4 * 1024 * MB - 1;
const NEEDS_EXFAT = "Images of 4 GB and more need an SD card formatted exFAT";
const maxImage = () => (!S.sd || !S.sdFs ? 0 : S.sdFs === "exfat" ? MAX_IMAGE_EXFAT : MAX_IMAGE_FAT);
/** Why an image of `size` bytes cannot be on this card: [status, text], or null
 *  (diskmgr_size_err). A card whose file system is not known answers 500. */
function sizeError(size) {
  if (!S.sdFs) return [500, "Read or write error"];
  if (size > MAX_IMAGE_EXFAT) return [413, "The image is too big for the emulated drive (128 GB at most)"];
  if (S.sdFs !== "exfat" && size > MAX_IMAGE_FAT) return [413, NEEDS_EXFAT];
  return null;
}
const EXISTS = "The name is already taken";
const FOLDER_RE = new RegExp(`^[${NAME_CHARS}]{1,8}$`);
const FOLDER_NAME_ERROR = "Folder names are 1 to 8 characters, upper-case, without a dot (like GAMES)";
const FOLDER_DEPTH = 4;
const NO_FOLDER = "No such folder";
const isTop = (id) => id === "floppy" || id === "hdd" || id === "cdrom";
const topOf = (id) => id.split("/")[0];
const folderExists = (id) => isTop(id) || S.folders.has(id);
const parentOf = (id) => id.slice(0, id.lastIndexOf("/"));
const lastOf = (id) => id.slice(id.lastIndexOf("/") + 1);
/** Why `id` cannot be a folder's id on the card: [status, text], or null (parse_id in diskmgr.c). */
function folderIdError(id) {
  const [top, ...names] = id.split("/");
  if (!isTop(top)) return [400, "Bad request"];
  if (!names.every((n) => FOLDER_RE.test(n))) return [400, FOLDER_NAME_ERROR];
  if (names.length > FOLDER_DEPTH) return [400, "Folders go 4 deep at most"];
  return null;
}
/** The images in a folder, however deep. */
const imagesIn = (id) => [...S.images.values()].filter((im) => im.id.startsWith(id + "/"));
const IMAGE_NAME_ERROR = "Image names are upper-case 8.3 and end in .IMG (like GAMES.IMG)";
const CD_NAME_ERROR = "CD image names are upper-case 8.3 and end in .ISO or .BIN (like GAMES.ISO)";
/** top: the top folder the image is (or would be) under: *.ISO and *.BIN under cdrom, *.IMG elsewhere. */
const imageNameOk = (name, top = "hdd") =>
  NAME_RE.test(name) && (top === "cdrom" ? name.endsWith(".ISO") || name.endsWith(".BIN") : name.endsWith(".IMG"));
const imageNameError = (top) => (top === "cdrom" ? CD_NAME_ERROR : IMAGE_NAME_ERROR);
/** Built-in images are found whatever the case; names on the card are upper-case only. */
const imageKey = (id) => (id.startsWith("builtin/") ? id.toUpperCase().replace(/^BUILTIN/, "builtin") : id);

// ---- helpers ---------------------------------------------------------------

function visible(im) {
  return im.builtin || S.sd;
}
function inUse(id) {
  for (const l of LETTERS) if (S.drives[l] === id) return l;
  return null;
}
function sdFree() {
  if (S.sdFreeOverride != null) return S.sdFreeOverride;
  let used = 1200 * MB;
  for (const im of S.images.values()) if (!im.builtin) used += im.size;
  return Math.max(0, S.sdTotal - used);
}
function treeUsed(node) {
  if (!node.dir) return Math.ceil(node.size / 4096) * 4096;
  let n = 0;
  for (const c of node.children) n += treeUsed(c);
  return n;
}
function fsTotal(im) {
  return Math.floor(im.size * 0.985);
}
function fsFree(im) {
  return Math.max(0, fsTotal(im) - treeUsed(im.root));
}
function lookup(root, path) {
  let node = root;
  for (const part of path.split("/").filter(Boolean)) {
    if (!node.dir) return null;
    node = node.children.find((c) => c.name === part);
    if (!node) return null;
  }
  return node;
}
function splitPath(path) {
  const parts = path.split("/").filter(Boolean);
  const name = parts.pop() ?? "";
  return { parent: "/" + parts.join("/"), name };
}

function send(res, status, body, headers = {}) {
  const text = JSON.stringify(body);
  res.writeHead(status, {
    "Content-Type": "application/json",
    "Content-Length": Buffer.byteLength(text),
    "Cache-Control": "no-store",
    ...headers,
  });
  res.end(text);
}
/** code: a word a program can tell the error by ("exists"), as the board sends it. */
const fail = (res, status, error, code) => send(res, status, code ? { error, code } : { error });
const ok = (res, status = 200) => send(res, status, { ok: true });

/** Read the whole request body. Keeps the bytes only up to `keep`; `hash` gets them all. */
function consume(req, keep = 0, hash = null) {
  return new Promise((resolve, reject) => {
    let size = 0;
    let head = Buffer.alloc(0); // the first bytes, for the look at a CD image's start
    const chunks = [];
    req.on("data", (c) => {
      if (head.length < RAW_SYNC.length) head = Buffer.concat([head, c.subarray(0, RAW_SYNC.length - head.length)]);
      size += c.length;
      hash?.update(c);
      if (size <= keep) chunks.push(c);
      if (S.slow) {
        req.pause();
        setTimeout(() => req.resume(), 25);
      }
    });
    req.on("end", () => resolve({ size, head, data: size <= keep ? Buffer.concat(chunks) : null }));
    req.on("error", reject);
    req.on("aborted", () => reject(new Error("aborted")));
  });
}
/** Answer an error to a request with a body: drain it first so the client sees the answer. */
async function failBody(req, res, status, error, code) {
  try {
    await consume(req);
  } catch {
    return;
  }
  fail(res, status, error, code);
}
async function readJson(req) {
  const { data } = await consume(req, 65536);
  try {
    const v = JSON.parse((data ?? Buffer.alloc(0)).toString("utf8"));
    return v && typeof v === "object" ? v : null;
  } catch {
    return null;
  }
}

function stateJson() {
  const drives = {};
  for (const l of LETTERS) {
    const im = S.drives[l] ? S.images.get(S.drives[l]) : null;
    const rest = { kind: driveKind(l), fixed: S.fixed.has(l) };
    drives[l] = im
      ? {
          image: im.id,
          path: im.builtin ? `/spiflash/${im.name}` : `/sdcard/${SD_DIR[im.dir]}${im.id.slice(im.dir.length)}`,
          ...rest,
        }
      : { image: null, path: null, ...rest };
  }
  const images = [...S.images.values()].filter(visible).map((im) => ({
    id: im.id, name: im.name, folder: im.folder, dir: im.dir, kind: im.kind, size: im.size,
    builtin: im.builtin, in_use: inUse(im.id), busy: im.busy > 0,
  }));
  return {
    drives,
    images,
    folders: S.sd ? [...S.folders] : [],
    folder_depth: FOLDER_DEPTH,
    truncated: false,
    sd: S.sd
      ? { present: true, state: "ok", error: S.sdNote, fs: S.sdFs, max_image: maxImage(), total: S.sdTotal, free: sdFree() }
      : { present: false, state: S.sdState, error: S.sdError, fs: null, max_image: 0, total: 0, free: 0 },
    hd_sizes_mb: HD_SIZES_MB,
    job: S.job,
    net: { ip: "192.168.1.37", hostname: "espc386" },
    clock: { local: now(), source: S.clockSource, utc_offset: S.utcOffset },
    paused: S.paused,
  };
}

function sendZeros(res, size, name) {
  res.writeHead(200, {
    "Content-Type": "application/octet-stream",
    "Content-Length": size,
    "Content-Disposition": `attachment; filename="${name}"`,
  });
  const chunk = Buffer.alloc(65536);
  let left = size;
  const pump = () => {
    while (left > 0) {
      const n = Math.min(left, chunk.length);
      left -= n;
      if (!res.write(n === chunk.length ? chunk : chunk.subarray(0, n))) {
        res.once("drain", pump);
        return;
      }
    }
    res.end();
  };
  res.on("close", () => (left = 0));
  pump();
}

// ---- endpoints -------------------------------------------------------------

async function drivePut(req, res, letter) {
  const body = await readJson(req);
  if (!body || !("image" in body)) return fail(res, 400, "Bad request: image is missing");
  const kind = driveKind(letter);
  if (S.fixed.has(letter)) return fail(res, 400, "This drive is set in tiny386.ini");
  if (body.image === null) {
    S.drives[letter] = null;
  } else {
    const im = S.images.get(imageKey(String(body.image)));
    if (!im || !visible(im)) return fail(res, 404, `No image ${body.image}`);
    // (a CD image the size of a raw dump only, that does not begin as one: the drive cannot read it)
    if (im.kind !== kind || (kind === "cd" && im.size % CD_SECTOR !== 0 && !im.raw))
      return fail(res, 400, `${im.name} is not a ${KIND_WORD[kind]} image`);
    if (im.busy > 0) return fail(res, 409, `${im.name} is busy`);
    const used = inUse(im.id);
    if (used && used !== letter) return fail(res, 409, `${im.name} is already in drive ${used.toUpperCase()}:`);
    S.drives[letter] = im.id;
  }
  // a floppy or a CD is changed while the PC runs; a hard disk change resets it
  if (kind === "hd") S.resets++;
  ok(res);
}

async function imageCreate(req, res) {
  const body = await readJson(req);
  if (!body) return fail(res, 400, "Bad request");
  const name = String(body.name ?? "");
  if (!imageNameOk(name)) return fail(res, 400, IMAGE_NAME_ERROR);
  if (!HD_SIZES_MB.includes(body.size_mb)) return fail(res, 400, "Unsupported size");
  if (body.kind !== "empty" && body.kind !== "freedos") return fail(res, 400, "Unknown kind");
  if (!S.sd) return fail(res, 400, "No SD card");
  const total = body.size_mb * MB;
  const sizeErr = sizeError(total);
  if (sizeErr) return fail(res, ...sizeErr);
  const folder = body.folder === undefined ? "hdd" : String(body.folder);
  const folderErr = folderIdError(folder);
  if (folderErr) return fail(res, ...folderErr);
  if (folder.split("/")[0] !== "hdd") return fail(res, 400, "Hard disk images are made under hdd");
  if (!folderExists(folder)) return fail(res, 404, NO_FOLDER);
  if (S.images.has(`${folder}/${name}`)) return fail(res, 409, EXISTS, "exists");
  if (total + MB > sdFree()) return fail(res, 507, "Not enough space on the SD card");
  if (S.job && !S.job.finished) return fail(res, 409, "The image is busy");

  const job = { kind: "create", name, done: 0, total, error: null, finished: false };
  S.job = job;
  S.jobFolder = folder;
  const failAt = S.jobFail ? 0.5 : 2;
  const step = 200;
  if (S.jobTimer) clearInterval(S.jobTimer);
  S.jobTimer = setInterval(() => {
    job.done = Math.min(total, job.done + Math.ceil((total * step) / S.jobMs));
    if (job.done / total >= failAt) {
      job.error = "SD card write error";
      job.finished = true;
    } else if (job.done >= total) {
      job.finished = true;
      const root = dir("", body.kind === "freedos" ? freedosFiles() : []);
      if (folderExists(folder)) S.images.set(`${folder}/${name}`, image(folder, name, "hd", total, root));
      else job.error = "The file could not be created";
    }
    if (job.finished) {
      clearInterval(S.jobTimer);
      S.jobTimer = null;
    }
  }, step);
  S.jobTimer.unref?.();
  send(res, 202, { ok: true });
}

// As image_put() in web.c, check for check. The board serves one request at a time;
// here two can overlap, and the second image upload is refused as busy.
async function imagePut(req, res, id, query) {
  const folder = parentOf(id);
  const name = lastOf(id);
  const d = id.split("/")[0];
  if (!isTop(d)) return failBody(req, res, 400, "Images can only be uploaded to floppy, hdd or cdrom");
  if (!S.sd) return failBody(req, res, 400, "No SD card");
  if (!imageNameOk(name, d)) return failBody(req, res, 400, imageNameError(d));
  const folderErr = folderIdError(folder);
  if (folderErr) return failBody(req, res, ...folderErr);
  const len = req.headers["content-length"];
  if (len == null) return failBody(req, res, 400, "Content-Length is required");
  const bodySize = Number(len);
  if (bodySize > REQUEST_MAX) return failBody(req, res, 413, "Request too big");
  // In parts: ?offset=N&total=T. The rules are about T, the size of the whole image.
  const parts = query.has("total");
  if (parts !== query.has("offset")) return failBody(req, res, 400, "An upload in parts needs offset and total");
  const offset = parts ? Number(query.get("offset")) : 0;
  const size = parts ? Number(query.get("total")) : bodySize;
  if (parts && (!Number.isInteger(offset) || !Number.isInteger(size) || offset < 0 || size <= 0 ||
                bodySize === 0 || offset + bodySize > size))
    return failBody(req, res, 400, "This part does not fit in the upload");
  if (size === 0) return failBody(req, res, 400, "Empty upload (Content-Length is needed)");
  if (d === "floppy" && !FLOPPY_SIZES.has(size))
    return failBody(req, res, 400, `${size} bytes is not a standard floppy size`);
  if (d === "hdd" && (size < HD_MIN || size % 512))
    return failBody(req, res, 400, "Not the size of a hard disk image");
  if (d === "cdrom" && !cdSizeOk(size))
    return failBody(req, res, 400, "Not the size of a CD image");
  const sizeErr = sizeError(size);
  if (sizeErr) return failBody(req, res, ...sizeErr);
  if (!folderExists(folder)) return failBody(req, res, 404, NO_FOLDER);
  const old = S.images.get(id);
  if (old && query.get("overwrite") !== "1") return failBody(req, res, 409, EXISTS, "exists");

  let up;
  if (offset === 0) {
    // Any upload that starts at 0, whole or in parts, drops an unfinished one in parts.
    S.upload = null;
    // room for it and 1 MB, while the image it replaces is still on the card
    if (size + MB > sdFree()) return failBody(req, res, 507, "Not enough space on the SD card");
    up = { id, total: size, received: 0, parts: 0, hash: createHash("sha256") };
  } else if (!S.upload || S.upload.id !== id || S.upload.total !== size || S.upload.received !== offset) {
    // (what is there of another upload stays: this request may be the stray one)
    return failBody(req, res, 409, "This part does not continue the upload in progress: start again from the beginning");
  } else up = S.upload;
  // From here the part is accepted. There is no upload in progress until it is in:
  // one that fails now (in a drive, busy, connection lost, write error) drops it.
  S.upload = null;
  const l = inUse(id);
  if (l) return failBody(req, res, 409, "The image is attached to a drive");
  if ((old && old.busy > 0) || S.receiving) return failBody(req, res, 409, "The image is busy");

  // Until the last byte is in, the bytes are in a file of their own: the image is not
  // listed, or the one it replaces is still there, busy while a request brings bytes.
  S.receiving = id;
  if (old) old.busy++;
  let got;
  try {
    got = await consume(req, 0, up.hash);
  } catch {
    got = null; // connection lost: no answer
  }
  if (old) old.busy--;
  S.receiving = null;
  if (!got) return;
  if (got.size !== bodySize) return fail(res, 400, "Upload was cut short");
  if (offset === 0) up.raw = size % RAW_SECTOR === 0 && got.head.equals(RAW_SYNC);
  up.parts++;
  if (S.partFail === up.parts) return fail(res, 500, "Read or write error");
  up.received += bodySize;
  if (up.received < size) {
    S.upload = up; // more parts to come
    return send(res, 200, { ok: true, received: up.received });
  }
  if (!folderExists(folder)) return fail(res, 500, "Read or write error"); // deleted meanwhile
  S.images.set(id, d === "cdrom" ? { ...image(folder, name, "cd", size, null), raw: up.raw } : image(folder, name, d === "floppy" ? "floppy" : "hd", size, dir("", [])));
  S.last = { id, size, sha256: up.hash.digest("hex") };
  send(res, 200, { ok: true });
}

function imageGet(res, im) {
  const l = inUse(im.id);
  if (l) return fail(res, 409, "The image is attached to a drive");
  im.busy++;
  res.on("close", () => im.busy--);
  sendZeros(res, im.size, im.name);
}

function imageDelete(res, im) {
  if (im.builtin) return fail(res, 400, "Built-in images cannot be deleted");
  const l = inUse(im.id);
  if (l) return fail(res, 409, `${im.name} is attached to drive ${l.toUpperCase()}:`);
  if (im.busy > 0) return fail(res, 409, `${im.name} is busy`);
  S.images.delete(im.id);
  ok(res);
}

// ---- folders on the card ------------------------------------------------------

async function folderCreate(req, res) {
  const body = await readJson(req);
  if (!body || typeof body.path !== "string") return fail(res, 400, "Bad request");
  const id = body.path;
  if (!S.sd) return fail(res, 400, "No SD card");
  const err = folderIdError(id);
  if (err) return fail(res, ...err);
  if (isTop(id)) return fail(res, 409, EXISTS, "exists");
  if (!folderExists(parentOf(id))) return fail(res, 404, NO_FOLDER);
  if (S.folders.has(id)) return fail(res, 409, EXISTS, "exists");
  if (S.folders.size >= 64) return fail(res, 400, "The card has 64 folders of images: no more can be made");
  S.folders.add(id);
  ok(res);
}

/** Why a folder cannot be moved or deleted now: an image in it is in a drive or busy. */
function folderHeld(id) {
  // (an image being made holds the folders it is in, as on the board)
  if (S.job && !S.job.finished && S.jobFolder && (S.jobFolder + "/").startsWith(id + "/")) return "The image is busy";
  for (const im of imagesIn(id)) {
    if (inUse(im.id)) return "The image is attached to a drive";
    if (im.busy > 0) return "The image is busy";
  }
  return null;
}

function folderDelete(res, id, recursive) {
  if (!S.sd) return fail(res, 400, "No SD card");
  const err = folderIdError(id);
  if (err) return fail(res, ...err);
  if (isTop(id)) return fail(res, 400, "Bad request");
  if (!S.folders.has(id)) return fail(res, 404, NO_FOLDER);
  const held = folderHeld(id);
  if (held) return fail(res, 409, held);
  const below = [...S.folders].filter((f) => f.startsWith(id + "/"));
  // folders with a file in them that is no image (/mock/set?foreign=): they stay, and
  // so do the folders they are in
  const kept = (f) => [...S.foreign].some((x) => (x + "/").startsWith(f + "/"));
  if (!recursive && (below.length || imagesIn(id).length || kept(id))) return fail(res, 409, "The folder is not empty");
  for (const im of imagesIn(id)) S.images.delete(im.id);
  for (const f of below) if (!kept(f)) S.folders.delete(f);
  if (kept(id))
    return fail(res, 409, "The folder holds files that are not images: they are left, and the folder with them");
  S.folders.delete(id);
  ok(res);
}

async function moveEndpoint(req, res) {
  const body = await readJson(req);
  if (!body || typeof body.from !== "string" || typeof body.to !== "string") return fail(res, 400, "Bad request");
  const { from, to } = body;
  if (from.startsWith("builtin") || to.startsWith("builtin")) return fail(res, 400, "Built-in images cannot be changed");
  if (!S.sd) return fail(res, 400, "No SD card");
  // (folders have no dot in their names: with one it is an image, *.IMG or, under cdrom, *.ISO)
  const isImage = lastOf(from).includes(".");
  const CROSS = "Floppy images stay under floppy, hard disk images under hdd and CD images under cdrom, and a folder cannot go into itself";
  if (isImage) {
    for (const id of [from, to]) {
      if (!imageNameOk(lastOf(id), topOf(id))) return fail(res, 400, imageNameError(topOf(id)));
      const err = folderIdError(parentOf(id));
      if (err) return fail(res, ...err);
    }
    if (from.split("/")[0] !== to.split("/")[0]) return fail(res, 400, CROSS);
    const im = S.images.get(from);
    if (!im) return fail(res, 404, "No such image");
    if (from === to) return ok(res);
    if (S.images.has(to)) return fail(res, 409, EXISTS, "exists");
    if (!folderExists(parentOf(to))) return fail(res, 404, NO_FOLDER);
    if (inUse(from)) return fail(res, 409, "The image is attached to a drive");
    if (im.busy > 0) return fail(res, 409, "The image is busy");
    S.images.delete(from);
    S.images.set(to, { ...im, id: to, name: lastOf(to), folder: parentOf(to) });
    return ok(res);
  }
  for (const id of [from, to]) {
    const err = folderIdError(id);
    if (err) return fail(res, ...err);
    if (isTop(id)) return fail(res, 400, "Bad request");
  }
  if (from.split("/")[0] !== to.split("/")[0]) return fail(res, 400, CROSS);
  if (!S.folders.has(from)) return fail(res, 404, NO_FOLDER);
  if (from === to) return ok(res);
  if (to.startsWith(from + "/")) return fail(res, 400, CROSS);
  if (S.folders.has(to)) return fail(res, 409, EXISTS, "exists");
  if (!folderExists(parentOf(to))) return fail(res, 404, NO_FOLDER);
  const below = [...S.folders].filter((f) => f.startsWith(from + "/"));
  const depth = (id) => id.split("/").length - 1;
  const height = Math.max(0, ...below.map((f) => depth(f) - depth(from)));
  if (depth(to) + height > FOLDER_DEPTH) return fail(res, 400, "Folders go 4 deep at most");
  const held = folderHeld(from);
  if (held) return fail(res, 409, held);
  const moved = (id) => to + id.slice(from.length);
  for (const im of imagesIn(from)) {
    S.images.delete(im.id);
    const id = moved(im.id);
    S.images.set(id, { ...im, id, folder: parentOf(id) });
  }
  for (const f of [from, ...below]) {
    S.folders.delete(f);
    S.folders.add(moved(f));
  }
  ok(res);
}

/** Common checks for the file endpoints; answers and returns null on failure. */
function fsImage(res, im, write) {
  const l = inUse(im.id);
  if (l) return fail(res, 409, `${im.name} is attached to drive ${l.toUpperCase()}:`), null;
  if (!im.root) return fail(res, 400, `${im.name} holds no FAT file system`), null;
  if (write && im.builtin) return fail(res, 400, "Built-in images are read-only"), null;
  return im;
}

async function fsEndpoint(req, res, what, im, query) {
  const path = query.get("path") ?? "/";
  const method = req.method;
  const hasBody = method === "PUT";
  const bad = async (status, error) => (hasBody ? failBody(req, res, status, error) : fail(res, status, error));
  // nothing inside a CD image is read or written, in the drive or not
  if (im.kind === "cd") return bad(400, NO_CD_FS);
  if (!path.startsWith("/")) return bad(400, "path must start with /");

  if (what === "fs" && method === "GET") {
    if (!fsImage(res, im, false)) return;
    const node = lookup(im.root, path);
    if (!node || !node.dir) return fail(res, 404, `No folder ${path}`);
    return send(res, 200, {
      path: "/" + path.split("/").filter(Boolean).join("/"),
      readonly: im.builtin,
      free: fsFree(im),
      total: fsTotal(im),
      truncated: false,
      entries: node.children.map(({ name, dir: d, size, mtime }) => ({ name, dir: d, size, mtime })),
    });
  }

  if (what === "mkdir" && method === "POST") {
    if (!fsImage(res, im, true)) return;
    const { parent, name } = splitPath(path);
    const p = lookup(im.root, parent);
    if (!p || !p.dir) return fail(res, 404, `No folder ${parent}`);
    if (!NAME_RE.test(name)) return fail(res, 400, `"${name}" is not a valid 8.3 name`);
    // (the board's FatFs answer: a 409 without a code)
    if (p.children.some((c) => c.name === name)) return fail(res, 409, "The name is already taken");
    if (fsFree(im) < 4096) return fail(res, 507, "The image is full");
    p.children.push(dir(name, [], now()));
    return ok(res);
  }

  if (what === "rename" && method === "POST") {
    if (!fsImage(res, im, true)) return;
    const to = query.get("to") ?? "";
    const src = splitPath(path);
    const dst = splitPath(to);
    if (!to.startsWith("/") || !src.name) return fail(res, 400, "Bad path");
    if (!NAME_RE.test(dst.name)) return fail(res, 400, "Names inside an image are upper-case 8.3 (like GAME.EXE)");
    const norm = (p) => "/" + p.split("/").filter(Boolean).join("/");
    if ((norm(to) + "/").startsWith(norm(path) + "/") && norm(to) !== norm(path))
      return fail(res, 400, "A folder cannot be moved into itself");
    const sp = lookup(im.root, src.parent);
    const node = sp && sp.dir ? sp.children.find((c) => c.name === src.name) : null;
    if (!node) return fail(res, 404, "No such file or folder");
    if (norm(to) === norm(path)) return ok(res);
    const dp = lookup(im.root, dst.parent);
    if (!dp || !dp.dir) return fail(res, 404, "No such file or folder");
    if (dp.children.some((c) => c.name === dst.name)) return fail(res, 409, EXISTS, "exists");
    sp.children.splice(sp.children.indexOf(node), 1);
    node.name = dst.name;
    dp.children.push(node);
    return ok(res);
  }

  if (what !== "file") return bad(404, "Not found");

  if (method === "GET") {
    if (!fsImage(res, im, false)) return;
    const node = lookup(im.root, path);
    if (!node || node.dir) return fail(res, 404, `No file ${path}`);
    if (node.data) {
      res.writeHead(200, {
        "Content-Type": "application/octet-stream",
        "Content-Length": node.data.length,
        "Content-Disposition": `attachment; filename="${node.name}"`,
      });
      return res.end(node.data);
    }
    return sendZeros(res, node.size, node.name);
  }

  if (method === "PUT") {
    const l = inUse(im.id);
    if (l) return bad(409, `${im.name} is attached to drive ${l.toUpperCase()}:`);
    if (!im.root) return bad(400, `${im.name} holds no FAT file system`);
    if (im.builtin) return bad(400, "Built-in images are read-only");
    const { parent, name } = splitPath(path);
    const p = lookup(im.root, parent);
    if (!p || !p.dir) return bad(404, `No folder ${parent}`);
    if (!NAME_RE.test(name)) return bad(400, `"${name}" is not a valid 8.3 name`);
    const old = p.children.find((c) => c.name === name);
    if (old?.dir) return bad(409, `${name} is a folder`);
    const size = Number(req.headers["content-length"] ?? NaN);
    const room = fsFree(im) + (old ? treeUsed(old) : 0);
    if (Number.isFinite(size) && size > room) return bad(507, "The image is full");
    im.busy++;
    let got;
    try {
      got = await consume(req, KEEP_DATA_MAX);
    } catch {
      im.busy--;
      return;
    }
    im.busy--;
    if (got.size > room) return fail(res, 507, "The image is full");
    const node = file(name, got.size, now(), got.data);
    if (old) p.children[p.children.indexOf(old)] = node;
    else p.children.push(node);
    return send(res, 200, { ok: true, size: got.size });
  }

  if (method === "DELETE") {
    if (!fsImage(res, im, true)) return;
    const { parent, name } = splitPath(path);
    const p = lookup(im.root, parent);
    const node = p && p.dir ? p.children.find((c) => c.name === name) : null;
    if (!node) return fail(res, 404, `No file ${path}`);
    if (node.dir && node.children.length > 0 && query.get("recursive") !== "1")
      return fail(res, 409, `Folder ${name} is not empty`);
    p.children.splice(p.children.indexOf(node), 1);
    return ok(res);
  }

  return bad(400, "Bad request");
}

function mockSet(res, q) {
  const flag = (k) => (q.has(k) ? q.get(k) !== "0" : null);
  if (q.get("reset") === "1") reset();
  const sd = flag("sd");
  if (flag("formatfail") !== null) S.formatFail = flag("formatfail");
  if (flag("unreadable") !== null) {
    // an unformatted card: nothing on it is visible
    S.sd = !flag("unreadable");
    S.sdState = S.sd ? "ok" : "unreadable";
    S.sdError = null;
    if (!S.sd) {
      for (const [id, im] of S.images) if (!im.builtin) S.images.delete(id);
      S.folders.clear();
      for (const l of LETTERS) if (S.drives[l] && !S.images.has(S.drives[l])) S.drives[l] = null;
    }
  }
  if (sd !== null) {
    S.sd = sd;
    S.sdState = sd ? "ok" : "none";
    if (!sd) for (const l of LETTERS) if (S.drives[l] && !S.images.get(S.drives[l])?.builtin) S.drives[l] = null;
  }
  if (["exfat", "fat32", "fat16"].includes(q.get("fs"))) S.sdFs = q.get("fs");
  // a card that is mounted ("ok") but whose file system the board could not read
  if (q.get("fs") === "unknown") S.sdFs = null;
  // sd.error with state "ok": a note about a card that is mounted
  if (q.has("sderror")) S.sdNote = q.get("sderror") || null;
  if (q.has("partfail")) S.partFail = Number(q.get("partfail")) || 0;
  if (flag("paused") !== null) S.paused = flag("paused");
  if (flag("slow") !== null) S.slow = flag("slow");
  if (flag("jobfail") !== null) S.jobFail = flag("jobfail");
  if (q.has("jobms")) S.jobMs = Math.max(200, Number(q.get("jobms")) || 5000);
  if (q.has("free")) S.sdFreeOverride = q.get("free") === "" ? null : Number(q.get("free"));
  if (q.has("foreign")) S.foreign.add(q.get("foreign"));
  // a drive tiny386.ini uses for something else: fixed=e, and fixed= for none
  if (q.has("fixed")) S.fixed = new Set([...q.get("fixed")].filter((l) => LETTERS.includes(l)));
  if (flag("settingsfail") !== null) S.settingsFail = flag("settingsfail");
  if (["none", "stored", "browser", "sntp"].includes(q.get("clocksource"))) S.clockSource = q.get("clocksource");
  if (/^[1-9]\d{2}x[1-9]\d{2}$/.test(q.get("mode") ?? "")) S.mode = q.get("mode");
  // a setting changed on the board itself (its on-screen menu): set=volume:40
  if (q.has("set")) {
    // (at the first colon: a value may have one, "4:3")
    const text = q.get("set");
    const key = text.slice(0, text.indexOf(":"));
    const value = text.slice(text.indexOf(":") + 1);
    const d = SETTINGS.find((x) => x.key === key);
    if (d) S.settings[key] = d.type === "number" ? Number(value) : value;
  }
  if (q.has("busy")) {
    const im = S.images.get(q.get("busy"));
    if (im) im.busy = 1;
  }
  if (q.has("idle")) {
    const im = S.images.get(q.get("idle"));
    if (im) im.busy = 0;
  }
  send(res, 200, {
    sd: S.sd, paused: S.paused, slow: S.slow, jobfail: S.jobFail, jobms: S.jobMs,
    free: S.sdFreeOverride, fs: S.sdFs, sderror: S.sdNote, partfail: S.partFail,
    upload: S.upload && { id: S.upload.id, total: S.upload.total, received: S.upload.received },
    receiving: S.receiving, last: S.last, resets: S.resets, clock: now(),
    settings: S.settings, settingsfail: S.settingsFail, mode: S.mode,
  });
}

/**
 * Handle one request. Resolves to false when the URL is not the mock's
 * (the caller then serves static files).
 */
export async function handle(req, res) {
  const url = new URL(req.url ?? "/", "http://mock");
  if (!url.pathname.startsWith("/api/") && !url.pathname.startsWith("/mock/")) return false;
  let seg;
  try {
    seg = url.pathname.split("/").filter(Boolean).map(decodeURIComponent);
  } catch {
    fail(res, 400, "Bad URL");
    return true;
  }
  const q = url.searchParams;
  const m = req.method ?? "GET";

  try {
    if (seg[0] === "mock") {
      if (seg[1] === "set") mockSet(res, q);
      else fail(res, 404, "Not found");
      return true;
    }
    const [, what, a] = seg;
    const n = seg.length;
    /** what follows /api/<what>/: an image's or a folder's id */
    const id = seg.slice(2).join("/");

    if (what === "state" && n === 2 && m === "GET") {
      send(res, 200, stateJson());
    } else if (what === "drive" && n === 3 && m === "PUT" && LETTERS.includes(a) && a.length === 1) {
      await drivePut(req, res, a);
    } else if (what === "reset" && n === 2 && m === "POST") {
      await consume(req);
      S.resets++;
      ok(res);
    } else if (what === "defaults" && n === 2 && m === "POST") {
      await consume(req);
      for (const l of LETTERS) {
        const id = DEFAULT_DRIVES[l];
        S.drives[l] = id && S.images.has(id) ? id : null;
      }
      S.resets++;
      ok(res);
    } else if (what === "time" && n === 2 && m === "POST") {
      const body = await readJson(req);
      // as time_post() in web.c: either or both; the time is not taken over network time
      const has = (k) => body && Object.hasOwn(body, k);
      const t = has("local") && typeof body.local === "string" ? new Date(body.local) : null;
      const off = body?.utc_offset;
      if (!has("local") && !has("utc_offset")) fail(res, 400, "Bad request");
      else if (has("local") && (!t || Number.isNaN(t.getTime()))) fail(res, 400, "Bad time");
      else if (has("utc_offset") && !(Number.isInteger(off) && off >= -720 && off <= 840))
        fail(res, 400, "utc_offset is minutes east of UTC, -720 to 840");
      else {
        if (has("utc_offset")) {
          if (S.clockSource === "sntp") S.clockOffset += (off - S.utcOffset) * 60000;
          S.utcOffset = off;
        }
        if (t && S.clockSource !== "sntp") {
          S.clockOffset = t.getTime() - Date.now();
          S.clockSource = "browser";
        }
        ok(res);
      }
    } else if (what === "sd" && a === "format" && n === 3 && m === "POST") {
      const body = await readJson(req);
      const fs = body?.fs ?? "exfat";
      if (!body || body.confirm !== "erase") fail(res, 400, "Bad request");
      else if (fs !== "exfat" && fs !== "fat32") fail(res, 400, "The file system is exfat or fat32");
      else if (S.sdState === "none") fail(res, 400, "No SD card");
      else if (S.sdState === "ok") fail(res, 409, "The SD card is readable: it is not formatted from here");
      else if (S.sdState === "formatting") fail(res, 409, "The image is busy");
      else {
        S.sdState = "formatting";
        S.sdError = null;
        setTimeout(() => {
          if (S.sdState !== "formatting") return;
          if (S.formatFail) {
            S.sdState = "unreadable";
            S.sdError = "The SD card could not be formatted";
          } else {
            S.sdState = "ok";
            S.sd = true;
            S.sdFs = fs;
            S.sdNote = null;
          }
        }, 3000);
        send(res, 202, { ok: true });
      }
    } else if (what === "settings" && n === 2 && m === "GET") {
      send(res, 200, settingsJson());
    } else if (what === "settings" && n === 2 && m === "POST") {
      await settingsPost(req, res);
    } else if (what === "settings" && a === "defaults" && n === 3 && m === "POST") {
      await consume(req);
      for (const d of SETTINGS) S.settings[d.key] = d.default;
      if (S.settingsFail) fail(res, 500, SETTINGS_NOT_STORED);
      else send(res, 200, settingsJson());
    } else if (what === "upload" && n === 2 && m === "DELETE") {
      S.upload = null;
      ok(res);
    } else if (what === "images" && n === 2 && m === "POST") {
      await imageCreate(req, res);
    } else if (what === "folders" && n === 2 && m === "POST") {
      await folderCreate(req, res);
    } else if (what === "folders" && n >= 3 && m === "DELETE") {
      folderDelete(res, id, q.get("recursive") === "1");
    } else if (what === "move" && n === 2 && m === "POST") {
      await moveEndpoint(req, res);
    } else if (what === "images" && n >= 4 && m === "PUT") {
      await imagePut(req, res, id, q);
    } else if (what === "images" && n >= 4 && (m === "GET" || m === "DELETE")) {
      const im = S.images.get(imageKey(id));
      if (!im || !visible(im)) fail(res, 404, `No image ${id}`);
      else if (m === "GET") imageGet(res, im);
      else imageDelete(res, im);
    } else if ((what === "fs" || what === "file" || what === "mkdir" || what === "rename") && n >= 4) {
      const im = S.images.get(imageKey(id));
      if (!im || !visible(im)) {
        if (m === "PUT") await failBody(req, res, 404, `No image ${id}`);
        else fail(res, 404, `No image ${id}`);
      } else await fsEndpoint(req, res, what, im, q);
    } else {
      if (m === "PUT" || m === "POST") await failBody(req, res, 404, "Not found");
      else fail(res, 404, "Not found");
    }
  } catch (e) {
    if (!res.headersSent) fail(res, 500, String(e?.message ?? e));
    else res.destroy();
  }
  return true;
}
