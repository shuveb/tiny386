// Upper-case 8.3 names, the rule from API.md:
// A-Z 0-9 _ - ~ ! # $ % & ( ) @ ^ { } '
const CH = "A-Z0-9_\\-~!#$%&()@^{}'";
const NAME_RE = new RegExp(`^[${CH}]{1,8}(\\.[${CH}]{1,3})?$`);
const NOT_CH = new RegExp(`[^${CH}]`, "g");
const HAS_BAD = new RegExp(`[^${CH}.]`);
const RESERVED = /^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])$/;

/** Null when `name` is a valid upper-case 8.3 name, else what is wrong with it. */
export function nameError(name: string): string | null {
  if (!name) return "Enter a name";
  if (NAME_RE.test(name)) {
    return RESERVED.test(name.split(".")[0]) ? "This name is reserved by DOS" : null;
  }
  if (/[a-z]/.test(name)) return "Use upper-case letters";
  const dots = name.split(".").length - 1;
  if (dots > 1) return "Only one dot is allowed";
  const [base, ext = ""] = name.split(".");
  if (HAS_BAD.test(name)) return "Allowed: A-Z 0-9 _ - ~ ! # $ % & ( ) @ ^ { } '";
  if (base.length === 0) return "The name before the dot is missing";
  if (base.length > 8) return "At most 8 characters before the dot";
  if (dots === 1 && ext.length === 0) return "The extension after the dot is missing";
  if (ext.length > 3) return "At most 3 characters after the dot";
  return "Not a valid 8.3 name";
}

/** Upper-case 8.3 name proposed for a file called `original`. */
export function proposeName(original: string, defaultExt = ""): string {
  const up = original.toUpperCase().trim();
  const dot = up.lastIndexOf(".");
  const clean = (s: string) => s.replace(NOT_CH, "");
  let base = clean(dot > 0 ? up.slice(0, dot) : up).slice(0, 8);
  let ext = clean(dot > 0 ? up.slice(dot + 1) : "").slice(0, 3);
  if (!base) base = "FILE";
  if (RESERVED.test(base)) base = (base + "_").slice(0, 8);
  if (!ext) ext = defaultExt;
  return ext ? `${base}.${ext}` : base;
}

/** Null when `name` can be a folder's name on the card (1 to 8 characters, no dot), else
 *  what is wrong with it. */
export function folderNameError(name: string): string | null {
  if (name.includes(".")) return "Folder names have no dot";
  return nameError(name);
}

/** How image names end: ".ISO" or ".BIN" under cdrom (CD images; .BIN is meant for a raw
 *  dump), ".IMG" under floppy and hdd. */
export type ImageExt = ".IMG" | ".ISO" | ".BIN";
/** The ending for a folder's or an image's id ("cdrom", "cdrom/GAMES", "hdd/A.IMG"): the
 *  one a CD image has, .ISO where there is none yet. */
export const imageExt = (id: string): ImageExt =>
  id.split("/")[0] !== "cdrom" ? ".IMG" : id.endsWith(".BIN") ? ".BIN" : ".ISO";

/** Adds the extension when the name has none: the board lists only *.IMG (under cdrom:
 *  *.ISO and *.BIN) as images. */
export function asImageName(name: string, ext: ImageExt = ".IMG"): string {
  return name && !name.includes(".") ? `${name}${ext}` : name;
}

/** Null when `name` can be an image's name (8.3 ending in .IMG; for a CD image, `ext`
 *  .ISO or .BIN, in either of the two), else what is wrong with it. */
export function imageNameError(name: string, ext: ImageExt = ".IMG"): string | null {
  if (ext === ".IMG") return nameError(name) ?? (name.endsWith(".IMG") ? null : "Image names end in .IMG");
  return nameError(name) ?? (name.endsWith(".ISO") || name.endsWith(".BIN") ? null : "CD image names end in .ISO or .BIN");
}

/** Upper-case 8.3 image name proposed for a file called `original`: its base name and
 *  the extension. */
export function proposeImageName(original: string, ext: ImageExt = ".IMG"): string {
  return `${proposeName(original).split(".")[0]}${ext}`;
}
