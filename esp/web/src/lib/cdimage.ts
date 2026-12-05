// CD images as files: what a raw dump looks like, and what a cue sheet says about one.

/** A raw dump (the .bin of a BIN/CUE, CloneCD's .img) has sectors of 2352 bytes: 12 sync
 *  bytes, 4 of header, the 2048 data bytes among the rest. The board wants 17 at least. */
export const RAW_SECTOR = 2352;
export const RAW_MIN = 17 * RAW_SECTOR;
const SYNC = [0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0];

/** The file is a raw CD dump: whole 2352-byte sectors, and it starts with a sector's sync
 *  bytes. Only its first 12 bytes are read. */
export async function isRawCd(file: File): Promise<boolean> {
  if (file.size < RAW_SECTOR || file.size % RAW_SECTOR) return false;
  try {
    const head = new Uint8Array(await file.slice(0, SYNC.length).arrayBuffer());
    return head.length === SYNC.length && SYNC.every((b, i) => head[i] === b);
  } catch {
    return false;
  }
}

/** Files that come with a raw dump and describe it: the board needs none of them. */
export const isCompanion = (name: string) => /\.(cue|ccd|sub)$/i.test(name);

export interface CueFile {
  /** the file's name as the cue has it, without folders */
  name: string;
  /** its tracks: audio, or data (MODE1/2352, MODE2/2352, ...) */
  tracks: ("data" | "audio")[];
}

/** The FILE lines of a cue sheet, each with its TRACK lines. */
export function parseCue(text: string): CueFile[] {
  const files: CueFile[] = [];
  for (const line of text.split(/\r?\n/)) {
    const file = /^\s*FILE\s+(?:"([^"]*)"|(\S+))/i.exec(line);
    if (file) {
      const path = file[1] ?? file[2];
      files.push({ name: path.slice(Math.max(path.lastIndexOf("/"), path.lastIndexOf("\\")) + 1), tracks: [] });
      continue;
    }
    const track = /^\s*TRACK\s+\d+\s+(\S+)/i.exec(line);
    if (track && files.length) files[files.length - 1].tracks.push(/^AUDIO$/i.test(track[1]) ? "audio" : "data");
  }
  return files;
}

export interface Sorted {
  /** the files to upload, in the order they were chosen */
  images: {
    file: File;
    raw: boolean;
    /** what a cue dropped with it says: audio tracks on the disc, and the other files
     *  (one per track) the cue names beside this one */
    audio: number;
    others: number;
  }[];
  /** not uploaded: .cue, .ccd and .sub files */
  companions: string[];
  /** not uploaded: files a cue names that are not the disc's data track */
  tracks: string[];
  /** cue sheets with no data track at all: audio discs */
  audioOnly: string[];
}

const base = (name: string) => name.replace(/\.[^.]*$/, "").toLowerCase();

/**
 * What to do with the files chosen for upload. Companion files are set aside; a cue among
 * them is read: the file of its first data track is the disc, the files of its other
 * tracks are left out, and its audio tracks are counted.
 */
export async function sortFiles(files: File[]): Promise<Sorted> {
  const rest = files.filter((f) => !isCompanion(f.name));
  const out: Sorted = { images: [], companions: files.filter((f) => isCompanion(f.name)).map((f) => f.name), tracks: [], audioOnly: [] };
  const left = new Set<File>();
  const told = new Map<File, { audio: number; others: number }>();
  for (const cue of files.filter((f) => /\.cue$/i.test(f.name) && f.size <= 1024 * 1024)) {
    const list = parseCue(await cue.text().catch(() => ""));
    if (list.length === 0) continue;
    const find = (name: string) => rest.find((f) => f.name.toLowerCase() === name.toLowerCase());
    let found = list.map((c) => find(c.name));
    // (a cue of one file whose image was renamed: the one called as the cue is)
    if (list.length === 1 && !found[0])
      found = [rest.find((f) => base(f.name) === base(cue.name) && /\.(bin|img|iso)$/i.test(f.name))];
    const disc = list.findIndex((c) => c.tracks.includes("data"));
    const audio = list.reduce((n, c) => n + c.tracks.filter((t) => t === "audio").length, 0);
    if (disc < 0) out.audioOnly.push(cue.name);
    found.forEach((f, i) => {
      if (!f) return;
      if (i === disc) told.set(f, { audio, others: list.length - 1 });
      else left.add(f);
    });
  }
  for (const file of rest) {
    if (left.has(file) && !told.has(file)) out.tracks.push(file.name);
    else out.images.push({ file, raw: await isRawCd(file), ...(told.get(file) ?? { audio: 0, others: 0 }) });
  }
  return out;
}
