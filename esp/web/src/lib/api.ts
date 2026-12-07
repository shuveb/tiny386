// Client for the board's HTTP API. The contract is ../../API.md.

/** a, b: floppy drives; c, d: hard disks; e: the CD-ROM drive (DOS gives it another letter) */
export type DriveLetter = "a" | "b" | "c" | "d" | "e";
export type ImageKind = "floppy" | "hd" | "cd";
export type ImageDir = "floppy" | "hdd" | "cdrom" | "builtin";
export type SdFs = "exfat" | "fat32" | "fat16";

export interface Drive {
  image: string | null;
  path: string | null;
  /** the kind of image the drive takes */
  kind: ImageKind;
  /** set in tiny386.ini (a CD-ROM, the raw SD card): cannot be changed here */
  fixed: boolean;
}
/** A folder of images: "floppy", "hdd", "cdrom" and "builtin" (always there), or one made
 *  on the card below one of the first three, "hdd/DOS/GAMES". */
export type FolderId = string;
export interface DiskImage {
  /** its folder and its name: "hdd/DOS/GAMES.IMG", "cdrom/QUAKE.ISO" */
  id: string;
  name: string;
  /** the folder it is in: "hdd/DOS" */
  folder: FolderId;
  dir: ImageDir;
  kind: ImageKind;
  size: number;
  builtin: boolean;
  in_use: DriveLetter | null;
  busy: boolean;
}
export interface Job {
  kind: string;
  name: string;
  done: number;
  total: number;
  error: string | null;
  finished: boolean;
}
export interface BoardState {
  drives: Record<DriveLetter, Drive>;
  images: DiskImage[];
  /** the folders made on the card ("hdd/DOS"), without "floppy", "hdd" and "cdrom" themselves */
  folders: FolderId[];
  /** how many folders can lie below each other under floppy, hdd or cdrom */
  folder_depth: number;
  /** the lists are not everything on the card (over 160 images or 64 folders, or a folder that cannot be read) */
  truncated: boolean;
  sd: {
    present: boolean;
    /** unreadable: a card with no FAT32 or exFAT file system; it can be formatted. */
    state: "none" | "ok" | "unreadable" | "formatting";
    /** what is wrong with the card: why the last format failed, or, with state "ok",
     *  something to tell the user about a mounted card (it cannot be used, it was not
     *  formatted after all, a broken upload left a RESCUEn.IMG) */
    error: string | null;
    /** the card's file system; null without a readable card, and (with state "ok")
     *  when the board could not read which it is: nothing can be created or uploaded */
    fs: SdFs | null;
    /** largest image file in bytes the card can hold and the drive can use
     *  (4 GB less one sector unless the card is exFAT); 0 when fs is null */
    max_image: number;
    total: number;
    free: number;
  };
  /** the sizes POST /api/images takes */
  hd_sizes_mb: number[];
  job: Job | null;
  net: { ip: string; hostname: string };
  /** The board's clock, which is the PC's. Absent from a board without it.
   *  local: its time now, no zone; source: where that is from (none: never set, it
   *  shows 1970; stored: from before the restart, or the time last stored; browser:
   *  this page; sntp: network time); utc_offset: minutes east of UTC. */
  clock?: { local: string; source: "none" | "stored" | "browser" | "sntp"; utc_offset: number };
  paused: boolean;
}
interface SettingBase {
  /** "scale": its name in a POST /api/settings body */
  key: string;
  label: string;
  /** a sentence or two for the user */
  help: string;
}
/** A setting that is one of a list of named values. */
export interface ChoiceSetting extends SettingBase {
  type: "choice";
  value: string;
  default: string;
  choices: { value: string; label: string }[];
}
/** A setting that is a whole number between min and max. */
export interface NumberSetting extends SettingBase {
  type: "number";
  value: number;
  default: number;
  min: number;
  max: number;
  step: number;
  unit: string;
  /** what the value 0 is called ("Off"), if it has a name */
  zero: string | null;
}
export type Setting = ChoiceSetting | NumberSetting;
export interface Settings {
  settings: Setting[];
  /** what the PC shows and how big it is on HDMI right now: "640x400 shown 960x720" */
  picture: string;
}

export interface FsEntry {
  name: string;
  dir: boolean;
  size: number;
  mtime: string;
}
export interface FsListing {
  path: string;
  readonly: boolean;
  free: number;
  total: number;
  /** the folder has more entries than the board lists in one answer */
  truncated: boolean;
  entries: FsEntry[];
}

export class ApiError extends Error {
  status: number;
  /** status 0: the request never got an answer (network) or was cancelled. */
  cancelled: boolean;
  /** "exists": a 409 because that name is taken. The other 409s (in a
   *  drive, busy, a part that continues no upload) have none. */
  code: string | null;
  constructor(status: number, message: string, cancelled = false, code: string | null = null) {
    super(message);
    this.name = "ApiError";
    this.status = status;
    this.cancelled = cancelled;
    this.code = code;
  }
}

/** The error an answer that is not 2xx stands for: {"error": text, "code": word}. */
function answerError(status: number, body: string): ApiError {
  let text = `The board answered HTTP ${status}`;
  let code: string | null = null;
  try {
    const j = JSON.parse(body);
    if (j && typeof j.error === "string" && j.error) text = j.error;
    if (j && typeof j.code === "string" && j.code) code = j.code;
  } catch {
    /* not JSON */
  }
  return new ApiError(status, text, false, code);
}

const UNREACHABLE = "The board does not answer";

async function request<T>(method: string, url: string, body?: unknown): Promise<T> {
  let res: Response;
  try {
    res = await fetch(url, {
      method,
      cache: "no-store",
      headers: body !== undefined ? { "Content-Type": "application/json" } : undefined,
      body: body !== undefined ? JSON.stringify(body) : undefined,
    });
  } catch {
    throw new ApiError(0, UNREACHABLE);
  }
  const text = await res.text().catch(() => "");
  if (!res.ok) throw answerError(res.status, text);
  try {
    return JSON.parse(text) as T;
  } catch {
    throw new ApiError(res.status, "The board sent an answer that is not JSON");
  }
}

/** An image's or a folder's id as part of a URL. */
function idPath(id: string): string {
  return id.split("/").map(encodeURIComponent).join("/");
}

/** Join a folder path inside an image and a name: ("/GAMES", "KEEN") -> "/GAMES/KEEN". */
export function joinPath(dir: string, name: string): string {
  return dir === "/" || dir === "" ? `/${name}` : `${dir}/${name}`;
}

export const urls = {
  image: (id: string) => `/api/images/${idPath(id)}`,
  file: (id: string, path: string) => `/api/file/${idPath(id)}?path=${encodeURIComponent(path)}`,
};

type Ok = { ok: true };

export const api = {
  state: () => request<BoardState>("GET", "/api/state"),
  setDrive: (letter: DriveLetter, image: string | null) =>
    request<Ok>("PUT", `/api/drive/${letter}`, { image }),
  reset: () => request<Ok>("POST", "/api/reset"),
  defaults: () => request<Ok>("POST", "/api/defaults"),
  /** The browser's time and its offset from UTC in minutes, east positive. */
  setTime: (local: string, utc_offset: number) => request<Ok>("POST", "/api/time", { local, utc_offset }),
  settings: () => request<Settings>("GET", "/api/settings"),
  /** In force at once and stored; the answer is all the settings as they are then. */
  setSettings: (changes: Record<string, string | number>) => request<Settings>("POST", "/api/settings", changes),
  settingsDefaults: () => request<Settings>("POST", "/api/settings/defaults"),
  /** Erases the card. Only an unreadable card is formatted. */
  formatSd: (fs: "exfat" | "fat32") => request<Ok>("POST", "/api/sd/format", { confirm: "erase", fs }),
  createImage: (folder: FolderId, name: string, size_mb: number, kind: "empty" | "freedos") =>
    request<Ok>("POST", "/api/images", { name, size_mb, kind, folder }),
  makeFolder: (id: FolderId) => request<Ok>("POST", "/api/folders", { path: id }),
  /** recursive: with the images and folders in it */
  deleteFolder: (id: FolderId, recursive = false) =>
    request<Ok>("DELETE", `/api/folders/${idPath(id)}${recursive ? "?recursive=1" : ""}`),
  /** Rename or move an image or a folder: ids before and after. */
  move: (from: string, to: string) => request<Ok>("POST", "/api/move", { from, to }),
  deleteImage: (id: string) => request<Ok>("DELETE", urls.image(id)),
  list: (id: string, path: string) =>
    request<FsListing>("GET", `/api/fs/${idPath(id)}?path=${encodeURIComponent(path)}`),
  deleteFile: (id: string, path: string, recursive = false) =>
    request<Ok>("DELETE", urls.file(id, path) + (recursive ? "&recursive=1" : "")),
  mkdir: (id: string, path: string) =>
    request<Ok>("POST", `/api/mkdir/${idPath(id)}?path=${encodeURIComponent(path)}`),
  /** Rename or move a file or folder inside an image: paths before and after. */
  renameFile: (id: string, path: string, to: string) =>
    request<Ok>("POST", `/api/rename/${idPath(id)}?path=${encodeURIComponent(path)}&to=${encodeURIComponent(to)}`),
};

export interface Upload {
  promise: Promise<void>;
  cancel: () => void;
}

/** PUT a File (or a slice of one) as the raw request body, with upload progress (0..1). */
export function upload(url: string, file: Blob, onProgress: (fraction: number) => void): Upload {
  const xhr = new XMLHttpRequest();
  const promise = new Promise<void>((resolve, reject) => {
    xhr.open("PUT", url);
    xhr.setRequestHeader("Content-Type", "application/octet-stream");
    xhr.upload.onprogress = (e) => {
      if (e.lengthComputable && e.total > 0) onProgress(e.loaded / e.total);
    };
    xhr.onload = () => {
      if (xhr.status >= 200 && xhr.status < 300) {
        onProgress(1);
        resolve();
      } else reject(answerError(xhr.status, xhr.responseText));
    };
    xhr.onerror = () => reject(new ApiError(0, "The upload failed: connection to the board lost"));
    xhr.onabort = () => reject(new ApiError(0, "Upload cancelled", true));
    xhr.send(file);
  });
  return { promise, cancel: () => xhr.abort() };
}

/** Image files over this go to the board in parts. */
const PARTS_OVER = 64 * 1024 * 1024;
const PART_SIZE = 32 * 1024 * 1024;

/**
 * Upload an image file: in one request up to 64 MB, in parts of 32 MB above that
 * (one request cannot carry 4 GB). Progress (0..1) is over the whole file.
 */
export function uploadImage(id: string, file: File, overwrite: boolean, onProgress: (fraction: number) => void): Upload {
  const url = urls.image(id);
  if (file.size <= PARTS_OVER) return upload(url + (overwrite ? "?overwrite=1" : ""), file, onProgress);

  let cancelled = false;
  let part: Upload | null = null;
  /** parts of this upload the board has taken */
  let accepted = 0;
  const run = async () => {
    try {
      for (let offset = 0; offset < file.size; offset += PART_SIZE) {
        if (cancelled) throw new ApiError(0, "Upload cancelled", true);
        const body = file.slice(offset, offset + PART_SIZE);
        part = upload(
          `${url}?offset=${offset}&total=${file.size}${overwrite ? "&overwrite=1" : ""}`,
          body,
          (f) => onProgress((offset + f * body.size) / file.size),
        );
        await part.promise;
        accepted++;
      }
    } catch (e) {
      // Tell the board to drop what arrived, but only when it took a part of this
      // upload: if the first part was refused, the upload in progress on the board is
      // someone else's, and one that broke off in its first part the board has dropped
      // itself. Waited for, so that it cannot reach the board after the first part of
      // a new try; whether it worked does not matter.
      if (accepted > 0) await fetch("/api/upload", { method: "DELETE", cache: "no-store" }).catch(() => undefined);
      throw e;
    }
  };
  return {
    promise: run(),
    cancel: () => {
      cancelled = true;
      part?.cancel();
    },
  };
}
