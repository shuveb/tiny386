import type { DiskImage, SdFs } from "@/lib/api";

export const kindLabel = (im: DiskImage) => (im.kind === "hd" ? "Hard disk" : "Floppy");

/** The folders an image lies in below floppy or hdd: "DOS/GAMES", or "" for none. */
export function subFolder(im: DiskImage): string {
  const i = im.folder.indexOf("/");
  return i < 0 ? "" : im.folder.slice(i + 1);
}

/** "Built-in", "SD hard disk", "SD hard disk · DOS/GAMES" */
export function whereLabel(im: DiskImage): string {
  if (im.dir === "builtin") return "Built-in";
  const sub = subFolder(im);
  return (im.dir === "hdd" ? "SD hard disk" : "SD floppy") + (sub ? ` · ${sub}` : "");
}

/** What the board takes as a hard disk image: 4 cylinders at least (and state.sd.max_image
 *  at most), whole sectors. */
export const HD_MIN = 4 * 1008 * 512;
export const MB = 1024 * 1024;
export const FS_UNKNOWN = "The board could not read the SD card's file system";

/** The floppy sizes the board takes (misc.c, fmt[]): sectors per track, tracks, heads. */
const FLOPPY_FORMATS = [
  [18, 80, 2], [20, 80, 2], [21, 80, 2], [21, 82, 2], [21, 83, 2], [22, 80, 2], [23, 80, 2], [24, 80, 2],
  [36, 80, 2], [39, 80, 2], [40, 80, 2], [44, 80, 2], [48, 80, 2],
  [9, 80, 2], [10, 80, 2], [10, 82, 2], [10, 83, 2], [13, 80, 2], [14, 80, 2],
  [15, 80, 2], [18, 82, 2], [18, 83, 2], [11, 80, 2],
  [9, 40, 2], [9, 40, 1], [10, 41, 2], [10, 42, 2], [8, 40, 2], [8, 40, 1],
];
const FLOPPY_SIZES = new Set(FLOPPY_FORMATS.map(([s, t, h]) => s * t * h * 512));
/** A standard floppy size, 160 KB to 3.84 MB: what the board takes as a floppy image. */
export const isFloppySize = (bytes: number) => FLOPPY_SIZES.has(bytes);

export const FS_LABEL: Record<SdFs, string> = { exfat: "exFAT", fat32: "FAT32", fat16: "FAT16" };
