import { useEffect, useRef, useState } from "react";
import { CircleCheck, Upload as UploadIcon, X } from "lucide-react";
import { RAW_MIN, RAW_SECTOR, sortFiles, type Sorted } from "@/lib/cdimage";
import { ApiError, uploadImage, type FolderId, type Upload } from "@/lib/api";
import { useBoard } from "@/lib/board";
import { useConfirm } from "@/lib/confirm";
import { formatSize } from "@/lib/format";
import { CD_MIN, CD_SECTOR, FS_LABEL, FS_UNKNOWN, HD_MIN, MB, driveName, isFloppySize } from "@/lib/labels";
import { asImageName, imageNameError, proposeImageName, type ImageExt } from "@/lib/names";
import { toast } from "@/lib/toast";
import { Button } from "@/components/ui/button";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { Input } from "@/components/ui/input";
import { NativeSelect } from "@/components/ui/native-select";
import { Progress } from "@/components/ui/progress";

type Dest = "floppy" | "hdd" | "cdrom";
interface Item {
  key: number;
  file: File;
  name: string;
  /** stored as a floppy image, as a hard disk image or as a CD image */
  dest: Dest;
  /** a raw CD dump (2352-byte sectors, told by its first bytes): always a CD image */
  raw: boolean;
  /** how its name ends as a CD image: .BIN for a raw dump, .ISO for a plain one */
  cdExt: ".ISO" | ".BIN";
  /** what a cue dropped with it says about the disc */
  cueNote: string | null;
  status: "pending" | "uploading" | "done" | "error";
  progress: number;
  error: string | null;
}

let itemKey = 1;
const DEST_LABEL: Record<Dest, string> = { floppy: "Floppy", hdd: "Hard disk", cdrom: "CD-ROM" };

const NO_SKIPPED: Omit<Sorted, "images"> = { companions: [], tracks: [], audioOnly: [] };
const plural = (n: number, one: string) => (n === 1 ? `1 ${one}` : `${n} ${one}s`);

/**
 * What a chosen file is taken for. A CD image is told by its content or its name, not
 * its size: a raw dump whatever it is called (a CloneCD .img too), a file called *.iso or
 * *.bin, and, while the page shows a folder of CD images, any file not called *.img.
 * Everything else is a floppy or a hard disk image by its size.
 */
function proposeDest(file: File, raw: boolean, folder: FolderId): Dest {
  if (raw || /\.(iso|bin)$/i.test(file.name)) return "cdrom";
  if (folder.split("/")[0] === "cdrom" && !/\.img$/i.test(file.name)) return "cdrom";
  return isFloppySize(file.size) || file.size < HD_MIN ? "floppy" : "hdd";
}
/** A raw dump is called .BIN, a plain image .ISO (a .bin that is neither keeps its .BIN:
 *  its size is what is said about it). */
const proposeCdExt = (file: File, raw: boolean): ".ISO" | ".BIN" =>
  raw || (/\.bin$/i.test(file.name) && file.size % CD_SECTOR !== 0) ? ".BIN" : ".ISO";
const extOf = (it: Pick<Item, "dest" | "cdExt">): ImageExt => (it.dest === "cdrom" ? it.cdExt : ".IMG");

/** What a cue dropped with the image says, for the user. */
function cueNote(audio: number, others: number): string | null {
  const said = [];
  if (audio)
    said.push(`This disc has ${plural(audio, "audio track")}: its data will work, its music will not play (the drive has no CD audio).`);
  if (others)
    said.push(`The cue names ${others + 1} files, one per track: only this one, the data track, is the disc. The others are not uploaded.`);
  return said.join(" ") || null;
}

/** "Floppy", "Hard disk / DOS / GAMES", "CD-ROM / GAMES" */
export function folderLabel(folder: FolderId): string {
  const [top, ...rest] = folder.split("/");
  return [top === "builtin" ? "Built-in" : DEST_LABEL[top as Dest], ...rest].join(" / ");
}

/**
 * Upload image files, one after the other. Each is stored as a floppy or a hard disk
 * image (proposed from its size) under an 8.3 name ending in .IMG, or as a CD image
 * (see proposeDest) under one ending in .ISO or, a raw dump, .BIN. A disc is one file:
 * .cue, .ccd and .sub files chosen with it are not uploaded (lib/cdimage). Images of the
 * kind of the folder the page shows go into that folder, the others to the top of their kind.
 */
export function UploadImagesDialog({
  files, folder, onClose,
}: {
  /** The dialog is open while this is not null. */
  files: File[] | null;
  folder: FolderId;
  onClose: () => void;
}) {
  const { state, refresh } = useBoard();
  const confirm = useConfirm();
  const [items, setItems] = useState<Item[]>([]);
  const [running, setRunning] = useState(false);
  /** the chosen files are being looked at (the first bytes of each, a cue's text) */
  const [reading, setReading] = useState(false);
  const [skipped, setSkipped] = useState(NO_SKIPPED);
  const current = useRef<Upload | null>(null);
  const stop = useRef(false);

  useEffect(() => {
    if (!files) return;
    let stale = false;
    setItems([]);
    setSkipped(NO_SKIPPED);
    setRunning(false);
    setReading(true);
    void sortFiles(files).then(({ images, ...rest }) => {
      if (stale) return;
      setItems(
        images.map(({ file, raw, audio, others }) => {
          const dest = proposeDest(file, raw, folder);
          const cdExt = proposeCdExt(file, raw);
          return {
            key: itemKey++,
            file,
            name: proposeImageName(file.name, extOf({ dest, cdExt })),
            dest,
            raw,
            cdExt,
            cueNote: cueNote(audio, others),
            status: "pending",
            progress: 0,
            error: null,
          };
        }),
      );
      setSkipped(rest);
      setReading(false);
    });
    return () => {
      stale = true;
    };
  }, [files]);

  if (!state) return null;
  const { sd } = state;

  const patch = (key: number, p: Partial<Item>) =>
    setItems((list) => list.map((it) => (it.key === key ? { ...it, ...p } : it)));

  const target = (dest: Dest): FolderId => (folder.split("/")[0] === dest ? folder : dest);
  const finalName = (it: Item) => asImageName(it.name, extOf(it));
  const idOf = (it: Item) => `${target(it.dest)}/${finalName(it)}`;
  /** Another kind: a name that ended as the old kind's do ends as the new one's. */
  const setDest = (it: Item, dest: Dest) => {
    const was = extOf(it);
    const name = it.name.endsWith(was) ? it.name.slice(0, -was.length) + extOf({ ...it, dest }) : it.name;
    patch(it.key, { dest, name, status: "pending", error: null });
  };

  /** What the board would refuse an image of that size for on this card, whatever is in it. */
  const badOnCard = (size: number): string | null =>
    !sd.fs
      ? `${FS_UNKNOWN}.`
      : size > sd.max_image
        ? sd.fs !== "exfat"
          ? `Too big for this card: ${FS_LABEL[sd.fs]} holds files up to 4 GB. Format the card exFAT for bigger images.`
          : "Too big for the emulated drive (128 GB at most)."
        : null;
  /** What the board would refuse a hard disk image of that size for, known before sending. */
  const badHd = (size: number): string | null =>
    badOnCard(size) ??
    (size < HD_MIN
          ? `Too small for a hard disk image (${formatSize(HD_MIN)} at least).`
          : size % 512
          ? "Not a hard disk image: its size is not a whole number of 512-byte sectors."
          : null);
  /** The same for a CD image: a plain one is whole 2048-byte sectors, a raw dump whole
   *  2352-byte ones, 17 at least of either. The board would take a file of a raw dump's
   *  size that is none, but its drive would not: that is said here. */
  const badCd = ({ raw, file: { size } }: Item): string | null =>
    badOnCard(size) ??
    (raw
      ? size < RAW_MIN
        ? `Too small for a raw CD image (${formatSize(RAW_MIN)} at least).`
        : null
      : size % CD_SECTOR
        ? size % RAW_SECTOR === 0
          ? "Not a CD image: its size is not a whole number of 2048-byte sectors, and it does not start as a raw dump (2352-byte sectors) does."
          : "Not a CD image: its size is not a whole number of 2048-byte sectors, nor of a raw dump's 2352-byte ones."
        : size < CD_MIN
          ? `Too small for a CD image (${formatSize(CD_MIN)} at least).`
          : null);

  const todo = items.filter((it) => it.status !== "done");
  const problems = new Map<number, string>();
  const notes = new Map<number, string>();
  const replaces = new Map<number, string>();
  for (const it of todo) {
    const final = finalName(it);
    const id = idOf(it);
    const existing = state.images.find((im) => im.id === id);
    const nameErr = imageNameError(final, extOf(it));
    const hd = it.dest === "hdd" ? badHd(it.file.size) : it.dest === "cdrom" ? badCd(it) : null;
    if (nameErr) problems.set(it.key, nameErr);
    else if (items.some((o) => o.key !== it.key && idOf(o) === id)) problems.set(it.key, "The same name is used twice");
    else if (hd) problems.set(it.key, hd);
    else if (existing?.in_use) problems.set(it.key, `${final} is in ${driveName(existing.in_use)} — ${existing.in_use === "e" ? "eject" : "detach"} it first`);
    else if (existing?.busy) problems.set(it.key, `${final} is busy`);
    else if (existing) {
      replaces.set(it.key, final);
      notes.set(it.key, `Replaces the image that is there (${formatSize(existing.size)}); you will be asked first`);
    } else if (it.dest === "floppy" && !isFloppySize(it.file.size))
      notes.set(it.key, `${formatSize(it.file.size)} is not a usual floppy size; the board may refuse it`);
    else if (final !== it.name) notes.set(it.key, `Stored as ${final}`);
  }
  const totalSize = todo.reduce((n, it) => n + it.file.size, 0);
  // The board wants room for an image (and 1 MB) while the one it replaces is still there.
  const noRoom = todo.length > 0 && totalSize + MB > sd.free;

  const start = async () => {
    const queue = todo;
    if (replaces.size) {
      const names = [...replaces.values()];
      const ok = await confirm({
        title: names.length === 1 ? `Replace ${names[0]}?` : `Replace ${names.length} images?`,
        description:
          names.length === 1
            ? `${names[0]} already exists. Its content is replaced by the uploaded file.`
            : `${names.join(", ")} already exist. Their content is replaced by the uploaded files.`,
        confirmText: "Replace",
        destructive: true,
      });
      if (!ok) return;
    }
    setRunning(true);
    stop.current = false;
    let failed = 0;
    let sent = 0;
    let last: Item | null = null;
    for (const it of queue) {
      if (stop.current) break;
      const id = idOf(it);
      const final = finalName(it);
      let overwrite = replaces.has(it.key);
      for (;;) {
        patch(it.key, { status: "uploading", progress: 0, error: null });
        const up = uploadImage(id, it.file, overwrite, (f) => patch(it.key, { progress: f }));
        current.current = up;
        try {
          await up.promise;
          patch(it.key, { status: "done", progress: 1 });
          sent++;
          last = it;
        } catch (e) {
          const err = e as ApiError;
          if (err.cancelled) {
            patch(it.key, { status: "pending", progress: 0 });
            stop.current = true;
            break;
          }
          // Only "the name exists" is answered by replacing; an image in a drive or busy,
          // or a part that continues no upload, is a 409 too and has no code.
          if (err.status === 409 && err.code === "exists" && !overwrite) {
            const ok = await confirm({
              title: `Replace ${final}?`,
              description: `The board says: ${err.message}.\nUpload again and replace the image?`,
              confirmText: "Replace",
              destructive: true,
            });
            if (ok) {
              overwrite = true;
              continue;
            }
          }
          failed++;
          patch(it.key, { status: "error", error: err.message });
        }
        break;
      }
    }
    current.current = null;
    setRunning(false);
    void refresh();
    if (!failed && !stop.current) {
      toast("success", sent === 1 && last ? `${finalName(last)} uploaded (${formatSize(last.file.size)})` : `${sent} images uploaded`);
      onClose();
    }
  };

  // Leaving the page stops the uploads: nothing would show them or could cancel them.
  useEffect(
    () => () => {
      stop.current = true;
      current.current?.cancel();
    },
    [],
  );

  const close = () => {
    stop.current = true;
    current.current?.cancel();
    onClose();
  };

  return (
    <Dialog open={files !== null} onOpenChange={(o) => !o && close()}>
      <DialogContent className="max-w-xl" onInteractOutside={(e) => running && e.preventDefault()}>
        <DialogHeader>
          <DialogTitle>Upload {items.length === 1 ? "a disk image" : reading ? "disk images" : `${items.length} disk images`}</DialogTitle>
          <DialogDescription>
            Raw floppy or hard disk image files, stored on the SD card under an 8.3 name ending in .IMG, and CD images:
            plain .ISO files or raw dumps (the .BIN of a BIN/CUE, a CloneCD .IMG; one file a disc, no .cue needed),
            stored under a name ending in .ISO or .BIN. Floppy images are a standard floppy size up to 3.84 MB
            <span data-testid="hd-limit">{sd.fs ? `; hard disk images go up to ${formatSize(sd.max_image)} on this card, and so do CD images` : ""}</span>.
          </DialogDescription>
        </DialogHeader>

        <ul className="flex flex-col gap-3" data-testid="image-queue">
          {items.map((it) => {
            const problem = problems.get(it.key);
            const editable = !running && it.status !== "done";
            return (
              <li key={it.key} className="flex flex-col gap-1" data-testid={`queued-${it.file.name}`}>
                <div className="flex flex-wrap items-center gap-2">
                  <Input
                    value={it.name}
                    disabled={!editable}
                    maxLength={12}
                    spellCheck={false}
                    autoComplete="off"
                    aria-label={`Name for ${it.file.name}`}
                    aria-invalid={!!problem}
                    className="h-8 w-36 shrink-0 font-mono"
                    onChange={(e) => patch(it.key, { name: e.target.value.toUpperCase(), status: "pending", error: null })}
                  />
                  <NativeSelect
                    className="w-28 shrink-0 [&_select]:h-8"
                    aria-label={`Kind of ${it.file.name}`}
                    value={it.dest}
                    disabled={!editable}
                    onChange={(e) => setDest(it, e.target.value as Dest)}
                  >
                    <option value="floppy">Floppy</option>
                    <option value="hdd">Hard disk</option>
                    <option value="cdrom">CD-ROM</option>
                  </NativeSelect>
                  <div className="min-w-0 flex-1 basis-32 text-xs text-muted-foreground">
                    <div className="truncate" title={it.file.name}>
                      {it.file.name}
                    </div>
                    <div className="tabular-nums">
                      {formatSize(it.file.size)} → {folderLabel(target(it.dest))}
                    </div>
                  </div>
                  {it.status === "done" ? (
                    <CircleCheck className="size-4 shrink-0 text-success" aria-label="Uploaded" />
                  ) : (
                    <Button
                      variant="ghost"
                      size="icon"
                      disabled={running}
                      aria-label={`Do not upload ${it.file.name}`}
                      title="Remove from the list"
                      onClick={() => setItems((l) => l.filter((x) => x.key !== it.key))}
                    >
                      <X />
                    </Button>
                  )}
                </div>
                {it.status === "uploading" && (
                  <div className="flex items-center gap-2" data-testid="upload-progress">
                    <Progress value={it.progress * 100} className="h-1.5 flex-1" />
                    <span className="w-9 text-right text-xs tabular-nums text-muted-foreground">{Math.round(it.progress * 100)}%</span>
                  </div>
                )}
                {it.status === "error" && <p className="text-xs text-destructive" data-testid="upload-error">{it.error}</p>}
                {it.status !== "done" && problem && <p className="text-xs text-destructive" data-testid="upload-problem">{problem}</p>}
                {it.status === "pending" && !problem && notes.has(it.key) && (
                  <p className="text-xs text-muted-foreground">{notes.get(it.key)}</p>
                )}
                {it.status !== "done" && it.dest === "cdrom" && it.cueNote && (
                  <p className="text-xs text-warning-foreground" data-testid="cue-note">{it.cueNote}</p>
                )}
              </li>
            );
          })}
          {items.length === 0 && (
            <li className="text-sm text-muted-foreground">{reading ? "Looking at the files…" : "No files left to upload."}</li>
          )}
        </ul>

        {skipped.companions.length + skipped.tracks.length + skipped.audioOnly.length > 0 && (
          <div className="flex flex-col gap-1 text-xs text-muted-foreground" data-testid="upload-skipped">
            {skipped.companions.length > 0 && (
              <p>Not needed, not uploaded: {skipped.companions.join(", ")}. A disc is one image file here.</p>
            )}
            {skipped.tracks.length > 0 && (
              <p>Not uploaded, tracks that are not the disc's data: {skipped.tracks.join(", ")}.</p>
            )}
            {skipped.audioOnly.length > 0 && (
              <p>{skipped.audioOnly.join(", ")}: an audio disc, with no data track. The drive has no CD audio.</p>
            )}
          </div>
        )}

        {noRoom && (
          <p className="text-xs text-destructive">
            The card has only {formatSize(sd.free)} free.
          </p>
        )}

        <DialogFooter>
          <Button variant="outline" onClick={close}>
            {running ? "Cancel" : "Close"}
          </Button>
          <Button onClick={start} disabled={running || todo.length === 0 || problems.size > 0}>
            <UploadIcon /> {items.some((it) => it.status === "error") ? "Try again" : "Upload"}
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}
