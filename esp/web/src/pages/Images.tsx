import { useEffect, useRef, useState } from "react";
import { CircleAlert, CircleCheck, Download, FolderOpen, HardDrive, Plus, Trash2, Upload as UploadIcon } from "lucide-react";
import { ApiError, api, uploadImage, urls, type DiskImage, type Job, type Upload } from "@/lib/api";
import { useBoard } from "@/lib/board";
import { useConfirm } from "@/lib/confirm";
import {
  AlertDialog, AlertDialogAction, AlertDialogCancel, AlertDialogContent, AlertDialogDescription,
  AlertDialogFooter, AlertDialogHeader, AlertDialogTitle,
} from "@/components/ui/alert-dialog";
import { formatSize, percent } from "@/lib/format";
import { FS_LABEL, isFloppySize, kindLabel, whereLabel } from "@/lib/labels";
import { asImageName, imageNameError, proposeImageName } from "@/lib/names";
import { browseHref } from "@/lib/route";
import { toast, toastError } from "@/lib/toast";
import { Alert } from "@/components/ui/alert";
import { Badge } from "@/components/ui/badge";
import { Button } from "@/components/ui/button";
import { Card, CardContent } from "@/components/ui/card";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";
import { NativeSelect } from "@/components/ui/native-select";
import { Progress } from "@/components/ui/progress";
import { RadioGroup } from "@/components/ui/radio-group";
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from "@/components/ui/table";

const MB = 1024 * 1024;
/** What the board takes as a hard disk image: 4 cylinders at least (and state.sd.max_image
 *  at most), whole sectors. */
const HD_MIN = 4 * 1008 * 512;
const DISMISSED_JOB = "tiny386-dismissed-job";
/** New hard disks get FAT16 up to this size, FAT32 above (the board's rule). */
const FAT16_MAX_MB = 2048;
/** Up to this size the partition has the type every DOS knows; above it, one for LBA. */
const CHS_MAX_MB = 504;
const NEEDS_EXFAT = "Images of 4 GB and more need an SD card formatted exFAT";
const FS_UNKNOWN = "The board could not read the SD card's file system";
const sizeLabel = (mb: number) => (mb < 1024 ? `${mb} MB` : `${mb / 1024} GB`);
/** Where the emulated drive ends (sd.max_image on exFAT: 28-bit sector numbers), and
 *  the largest file on FAT32. */
const DRIVE_MAX = (2 ** 28 - 1) * 512;
const FAT_FILE_MAX = 4 * 1024 * MB - 512;

type DiskFormat = "fat16" | "fat16lba" | "fat32";
const diskFormat = (mb: number): DiskFormat =>
  mb > FAT16_MAX_MB ? "fat32" : mb > CHS_MAX_MB ? "fat16lba" : "fat16";
/** Which systems read a new disk of each format. */
const READERS: Record<DiskFormat, string> = {
  fat16: "Every DOS reads it (FreeDOS, MS-DOS 3.31 and later), and Windows 3.x.",
  fat16lba:
    "Needs a DOS that uses LBA: FreeDOS, or MS-DOS 7 / Windows 95 and later. MS-DOS 6.22 and older cannot read it.",
  fat32:
    "Needs FreeDOS, MS-DOS 7.1 or Windows 95 OSR2 (95B) and later. MS-DOS 6.22 and older and Windows 3.1 cannot read it.",
};

/** "1 GB", "1 GB and 2 GB", "4 GB to 32 GB"; null for an empty list. */
function sizeRange(list: number[]): string | null {
  if (list.length === 0) return null;
  const lo = sizeLabel(Math.min(...list));
  const hi = sizeLabel(Math.max(...list));
  return list.length === 1 ? lo : list.length === 2 ? `${lo} and ${hi}` : `${lo} to ${hi}`;
}

/** The limits to tell the user about, from the sizes the board makes. A value is null
 *  when no size of the list is of that kind (or the list is empty: no state yet). */
function limits(sizesMb: number[]) {
  const most = (list: number[]) => (list.length ? sizeLabel(Math.max(...list)) : null);
  const of = (f: DiskFormat) => sizesMb.filter((mb) => diskFormat(mb) === f);
  return {
    /** largest disk made here, and largest on a FAT32 card */
    made: most(sizesMb),
    madeOnFat: most(sizesMb.filter((mb) => mb * MB <= FAT_FILE_MAX)),
    /** largest FAT16 disk every DOS reads; the FAT16 sizes above it; the FAT32 sizes */
    fat16Max: most(of("fat16")),
    fat16Lba: sizeRange(of("fat16lba")),
    fat16Most: most(sizesMb.filter((mb) => diskFormat(mb) !== "fat32")),
    fat32: sizeRange(of("fat32")),
    drive: formatSize(DRIVE_MAX),
  };
}

/** The limits of each format in one place, folded away. */
function WhatFits({ sizesMb }: { sizesMb: number[] }) {
  const l = limits(sizesMb);
  return (
    <details className="mt-1 max-w-xl text-xs text-muted-foreground" data-testid="what-fits">
      <summary className="cursor-pointer">What fits</summary>
      <ul className="mt-1 flex list-disc flex-col gap-1 pl-4">
        <li>
          Card formatted exFAT: image files up to {l.drive}.{l.made && ` Disks made here go up to ${l.made}.`}
        </li>
        <li>
          Card formatted FAT32: a file stops at 4 GB{l.madeOnFat ? `, so disks made here go up to ${l.madeOnFat}.` : "."}
        </li>
        {l.fat16Max && (
          <li>
            Disks up to {l.fat16Max} get one FAT16 partition. {READERS.fat16}
          </li>
        )}
        {l.fat16Lba && (
          <li>
            Disks of {l.fat16Lba} get one FAT16 partition too. {READERS.fat16lba}
          </li>
        )}
        {l.fat32 && (
          <li>
            Disks of {l.fat32} get one FAT32 partition. {READERS.fat32}
          </li>
        )}
        <li>
          The emulated drive takes uploaded images up to {l.drive}; partition those yourself with FDISK in the PC.
        </li>
      </ul>
    </details>
  );
}

function FieldError({ children }: { children: React.ReactNode }) {
  return children ? <p className="text-xs text-destructive">{children}</p> : null;
}

function JobProgress({ job }: { job: Job }) {
  const pct = percent(job.done, job.total);
  return (
    <div className="flex flex-col gap-2" data-testid="job">
      <div className="flex items-center gap-2 text-sm">
        {job.error ? (
          <CircleAlert className="size-4 shrink-0 text-destructive" />
        ) : job.finished ? (
          <CircleCheck className="size-4 shrink-0 text-success" />
        ) : (
          <HardDrive className="size-4 shrink-0 text-muted-foreground" />
        )}
        <span className="min-w-0 flex-1">
          {job.error ? "Creating " : job.finished ? "Created " : "Creating "}
          <span className="font-mono font-medium">{job.name}</span>
          {job.error ? " failed" : job.finished ? "" : "…"}
        </span>
        <span className="shrink-0 text-xs tabular-nums text-muted-foreground">
          {job.finished && !job.error ? formatSize(job.total) : `${formatSize(job.done)} of ${formatSize(job.total)}`}
        </span>
      </div>
      <Progress
        value={job.finished && !job.error ? 100 : pct}
        tone={job.error ? "destructive" : job.finished ? "success" : "primary"}
      />
      {job.error && (
        <p className="text-sm text-destructive" data-testid="job-error">
          {job.error}
        </p>
      )}
    </div>
  );
}

// ---- Upload an image ---------------------------------------------------------

function UploadImageDialog({ open, onClose }: { open: boolean; onClose: () => void }) {
  const { state, refresh } = useBoard();
  const confirm = useConfirm();
  const [file, setFile] = useState<File | null>(null);
  const [name, setName] = useState("");
  const [dest, setDest] = useState<"floppy" | "hdd">("floppy");
  const [progress, setProgress] = useState<number | null>(null);
  const [error, setError] = useState<string | null>(null);
  const current = useRef<Upload | null>(null);

  useEffect(() => {
    if (open) {
      setFile(null);
      setName("");
      setProgress(null);
      setError(null);
    }
  }, [open]);

  const uploading = progress !== null;
  const finalName = asImageName(name);
  const nameErr = file ? imageNameError(finalName) : null;
  const id = `${dest}/${finalName}`;
  const existing = state?.images.find((im) => im.id === id);
  // The board wants room for the new image (and 1 MB) while the one it replaces is still there.
  const tooBig = !!file && !!state && file.size + MB > state.sd.free;
  // Known before sending: the board reads a whole upload before it answers.
  const badHd =
    !file || dest !== "hdd"
      ? null
      : state && !state.sd.fs
        ? `${FS_UNKNOWN}.`
        : state && file.size > state.sd.max_image
          ? state.sd.fs !== "exfat"
            ? `Too big for this card: ${FS_LABEL[state.sd.fs!]} holds files up to 4 GB. Format the card exFAT for bigger images.`
            : "Too big for the emulated drive (128 GB at most)."
          : file.size < HD_MIN
            ? `Too small for a hard disk image (${formatSize(HD_MIN)} at least).`
            : file.size % 512
              ? "Not a hard disk image: its size is not a whole number of 512-byte sectors."
              : null;
  const oddFloppy = !!file && dest === "floppy" && !isFloppySize(file.size);

  const choose = (f: File | null) => {
    setFile(f);
    setError(null);
    if (f) {
      setName(proposeImageName(f.name));
      setDest(isFloppySize(f.size) || f.size < HD_MIN ? "floppy" : "hdd");
    }
  };

  const send = async (overwrite: boolean): Promise<void> => {
    if (!file) return;
    setError(null);
    setProgress(0);
    const up = uploadImage(id, file, overwrite, setProgress);
    current.current = up;
    try {
      await up.promise;
      toast("success", `${finalName} uploaded (${formatSize(file.size)})`);
      void refresh();
      onClose();
    } catch (e) {
      setProgress(null);
      void refresh();
      const err = e as ApiError;
      if (err.cancelled) return;
      // Only "the name exists" is answered by replacing; an image in a drive or busy,
      // or a part that continues no upload, is a 409 too and has no code.
      if (err.status === 409 && err.code === "exists" && !overwrite) {
        const ok = await confirm({
          title: `Replace ${finalName}?`,
          description: `The board says: ${err.message}.\nUpload again and replace the image?`,
          confirmText: "Replace",
          destructive: true,
        });
        if (ok) return send(true);
        return;
      }
      setError(err.message);
    }
  };

  const start = async () => {
    if (existing) {
      // Known to exist: ask before sending, not after the whole file went over the wire.
      const ok = await confirm({
        title: `Replace ${finalName}?`,
        description: `${whereLabel(existing)} image ${finalName} (${formatSize(existing.size)}) already exists. Its content is replaced by the uploaded file.`,
        confirmText: "Replace",
        destructive: true,
      });
      if (!ok) return;
      return send(true);
    }
    return send(false);
  };

  const close = () => {
    current.current?.cancel();
    onClose();
  };

  return (
    <Dialog open={open} onOpenChange={(o) => !o && close()}>
      <DialogContent onInteractOutside={(e) => uploading && e.preventDefault()}>
        <DialogHeader>
          <DialogTitle>Upload a disk image</DialogTitle>
          <DialogDescription>A raw floppy or hard disk image file is stored on the SD card.</DialogDescription>
        </DialogHeader>

        <div className="flex flex-col gap-1.5">
          <Label htmlFor="up-file">Image file</Label>
          <Input
            id="up-file"
            type="file"
            disabled={uploading}
            className="h-auto py-1.5 file:mr-3 file:rounded-sm file:border-0 file:bg-secondary file:px-2 file:py-1 file:text-sm"
            onChange={(e) => choose(e.target.files?.[0] ?? null)}
          />
          {file && <p className="text-xs text-muted-foreground">{formatSize(file.size)} ({file.size.toLocaleString("en-US")} bytes)</p>}
        </div>

        {file && (
          <>
            <div className="flex flex-col gap-1.5">
              <Label htmlFor="up-name">Name on the card</Label>
              <Input
                id="up-name"
                value={name}
                disabled={uploading}
                maxLength={12}
                spellCheck={false}
                autoComplete="off"
                aria-invalid={!!nameErr}
                className="font-mono"
                onChange={(e) => setName(e.target.value.toUpperCase())}
              />
              <FieldError>{nameErr}</FieldError>
              {!nameErr && finalName !== name && (
                <p className="text-xs text-muted-foreground">
                  Stored as <span className="font-mono">{finalName}</span>
                </p>
              )}
              {!nameErr && existing && (
                <p className="text-xs text-warning-foreground">
                  <span className="rounded-sm bg-warning px-1">{finalName} exists</span> — you will be asked before it
                  is replaced.
                </p>
              )}
            </div>

            <div className="flex flex-col gap-1.5">
              <Label>Store as</Label>
              <RadioGroup
                name="up-dest"
                aria-label="Store as"
                value={dest}
                onValueChange={setDest}
                disabled={uploading}
                options={[
                  { value: "floppy", label: "Floppy image", hint: "For drives A: and B:, a standard floppy size up to 3.84 MB" },
                  {
                    value: "hdd",
                    label: "Hard disk image",
                    hint: (
                      <span data-testid="hd-limit">
                        {state?.sd.fs
                          ? `For drives C: and D:, up to ${formatSize(state.sd.max_image)} on this card`
                          : "For drives C: and D:"}
                      </span>
                    ),
                  },
                ]}
              />
              {oddFloppy && (
                <p className="text-xs text-muted-foreground">
                  {formatSize(file.size)} is not a usual floppy size; the board may refuse it.
                </p>
              )}
              {badHd && <p className="text-xs text-destructive" data-testid="bad-hd-size">{badHd}</p>}
              {tooBig && <p className="text-xs text-destructive">The card has only {formatSize(state!.sd.free)} free.</p>}
            </div>
          </>
        )}

        {uploading && (
          <div className="flex flex-col gap-1.5" data-testid="upload-progress">
            <div className="flex justify-between text-xs text-muted-foreground">
              <span>Uploading {finalName}…</span>
              <span className="tabular-nums">{Math.round(progress * 100)}%</span>
            </div>
            <Progress value={progress * 100} />
          </div>
        )}
        {error && (
          <Alert variant="destructive">
            <CircleAlert />
            <div>{error}</div>
          </Alert>
        )}

        <DialogFooter>
          <Button variant="outline" onClick={close}>
            Cancel
          </Button>
          <Button onClick={start} disabled={!file || !!nameErr || !!badHd || uploading}>
            <UploadIcon /> Upload
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}

// ---- Create a hard disk ------------------------------------------------------

function CreateDiskDialog({ open, onClose }: { open: boolean; onClose: () => void }) {
  const { state, refresh } = useBoard();
  const [name, setName] = useState("");
  const [sizeMb, setSizeMb] = useState(128);
  const [kind, setKind] = useState<"empty" | "freedos">("empty");
  const [sending, setSending] = useState(false);
  const [error, setError] = useState<string | null>(null);
  /** Name of the job this dialog started; its progress is then shown from state.job. */
  const [started, setStarted] = useState<string | null>(null);

  useEffect(() => {
    if (open) {
      setName("");
      setSending(false);
      setError(null);
      setStarted(null);
    }
  }, [open]);

  if (!state) return null;
  const finalName = asImageName(name);
  const nameErr = name ? imageNameError(finalName) : null;
  const exists = state.images.some((im) => im.id === `hdd/${finalName}`);
  // The board wants room for the image and 1 MB.
  const noRoom = sizeMb * MB + MB > state.sd.free;
  const fsUnknown = !state.sd.fs;
  const tooBig = (mb: number) => mb * MB > state.sd.max_image;
  const format = diskFormat(sizeMb);
  const partition = format === "fat32" ? "FAT32" : "FAT16";
  const l = limits(state.hd_sizes_mb);
  const jobRunning = !!state.job && !state.job.finished;
  const job = started && state.job?.name === started ? state.job : null;

  const submit = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!name || nameErr || exists) return;
    setSending(true);
    setError(null);
    try {
      await api.createImage(finalName, sizeMb, kind);
      await refresh();
      setStarted(finalName);
    } catch (err) {
      setError((err as Error).message);
      void refresh();
    } finally {
      setSending(false);
    }
  };

  return (
    <Dialog open={open} onOpenChange={(o) => !o && onClose()}>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>Create a hard disk</DialogTitle>
          <DialogDescription>
            {started
              ? "The board writes the image to the SD card. You can close this; progress stays on the Images page."
              : `A new image with one formatted ${partition} partition, stored on the SD card.`}
          </DialogDescription>
        </DialogHeader>

        {started ? (
          <>
            {job ? <JobProgress job={job} /> : <p className="text-sm text-muted-foreground">Starting…</p>}
            <DialogFooter>
              {job?.error && (
                <Button variant="outline" onClick={() => setStarted(null)}>
                  Back
                </Button>
              )}
              <Button variant={job?.finished ? "default" : "outline"} onClick={onClose}>
                {job?.finished ? "Close" : "Close, keep creating"}
              </Button>
            </DialogFooter>
          </>
        ) : (
          <form onSubmit={submit} className="flex flex-col gap-4">
            <div className="flex flex-col gap-1.5">
              <Label htmlFor="new-name">Name</Label>
              <Input
                id="new-name"
                value={name}
                placeholder="NEW.IMG"
                maxLength={12}
                spellCheck={false}
                autoComplete="off"
                aria-invalid={!!nameErr || exists}
                className="font-mono"
                onChange={(e) => setName(e.target.value.toUpperCase())}
              />
              <FieldError>{nameErr ?? (exists ? `${finalName} already exists` : null)}</FieldError>
              {name && !nameErr && !exists && finalName !== name && (
                <p className="text-xs text-muted-foreground">
                  Created as <span className="font-mono">{finalName}</span>
                </p>
              )}
            </div>
            <div className="flex flex-col gap-1.5">
              <Label htmlFor="new-size">Size</Label>
              <NativeSelect id="new-size" value={sizeMb} onChange={(e) => setSizeMb(Number(e.target.value))}>
                {state.hd_sizes_mb.map((mb) => (
                  <option key={mb} value={mb} disabled={tooBig(mb)}>
                    {sizeLabel(mb)}
                  </option>
                ))}
              </NativeSelect>
              <p className="text-xs text-muted-foreground" data-testid="size-format">
                One {partition} partition. {READERS[format]}
                {format !== "fat32" && l.fat16Most && ` ${l.fat16Most} is the most FAT16 holds.`}
              </p>
              {fsUnknown && <p className="text-xs text-destructive">{FS_UNKNOWN}.</p>}
              {!fsUnknown && state.hd_sizes_mb.some(tooBig) && (
                <p className="text-xs text-muted-foreground" data-testid="size-hint">
                  {NEEDS_EXFAT}
                  {state.sd.fs ? ` (this card is ${FS_LABEL[state.sd.fs]})` : ""}.
                </p>
              )}
              {!fsUnknown && noRoom && <p className="text-xs text-destructive">The card has only {formatSize(state.sd.free)} free.</p>}
            </div>
            <div className="flex flex-col gap-1.5">
              <Label>Content</Label>
              <RadioGroup
                name="new-kind"
                aria-label="Content"
                value={kind}
                onValueChange={setKind}
                options={[
                  { value: "empty", label: `Empty ${partition}`, hint: "One formatted partition, no system" },
                  { value: "freedos", label: "Bootable FreeDOS", hint: "The same, with FreeDOS installed: boots from C:" },
                ]}
              />
            </div>
            {jobRunning && <p className="text-xs text-muted-foreground">Another disk is being created; wait for it to finish.</p>}
            {error && (
              <Alert variant="destructive">
                <CircleAlert />
                <div>{error}</div>
              </Alert>
            )}
            <DialogFooter>
              <Button variant="outline" onClick={onClose}>
                Cancel
              </Button>
              <Button type="submit" disabled={!name || !!nameErr || exists || fsUnknown || tooBig(sizeMb) || sending || jobRunning}>
                <Plus /> Create
              </Button>
            </DialogFooter>
          </form>
        )}
      </DialogContent>
    </Dialog>
  );
}

// ---- Page --------------------------------------------------------------------

function ImageRow({ im }: { im: DiskImage }) {
  const { refresh } = useBoard();
  const confirm = useConfirm();
  const [deleting, setDeleting] = useState(false);

  const del = async () => {
    const ok = await confirm({
      title: `Delete ${im.name}?`,
      description: `The ${kindLabel(im).toLowerCase()} image (${formatSize(im.size)}) is deleted from the SD card with everything in it. This cannot be undone.`,
      confirmText: "Delete",
      destructive: true,
    });
    if (!ok) return;
    setDeleting(true);
    try {
      await api.deleteImage(im.id);
      toast("success", `${im.name} deleted`);
    } catch (e) {
      toastError(e);
    } finally {
      await refresh();
      setDeleting(false);
    }
  };

  const noDelete = im.builtin
    ? "Built-in images cannot be deleted"
    : im.in_use
      ? `Attached to ${im.in_use.toUpperCase()}: — detach it first`
      : im.busy
        ? "Busy"
        : null;

  const noDownload = im.in_use
    ? `Attached to ${im.in_use.toUpperCase()}: — detach it to download it`
    : im.busy
      ? "Busy"
      : null;

  const badges = (
    <>
      {im.in_use && <Badge>in {im.in_use.toUpperCase()}:</Badge>}
      {im.busy && <Badge variant="warning">busy</Badge>}
    </>
  );

  return (
    <TableRow data-testid={`image-${im.id}`}>
      <TableCell>
        <a href={browseHref(im.id)} className="font-mono font-medium hover:underline">
          {im.name}
        </a>
        <div className="flex flex-wrap items-center gap-1 text-xs text-muted-foreground sm:hidden">
          <span>{im.builtin ? `${kindLabel(im)} · ${whereLabel(im)}` : whereLabel(im)}</span>
          {badges}
        </div>
      </TableCell>
      <TableCell className="hidden sm:table-cell">{kindLabel(im)}</TableCell>
      <TableCell className="whitespace-nowrap text-right tabular-nums">{formatSize(im.size)}</TableCell>
      <TableCell className="hidden whitespace-nowrap sm:table-cell">{whereLabel(im)}</TableCell>
      <TableCell className="hidden sm:table-cell">
        <div className="flex flex-wrap gap-1">{badges}</div>
      </TableCell>
      <TableCell>
        <div className="flex justify-end gap-0.5">
          <Button variant="ghost" size="icon" asChild title="Browse files">
            <a href={browseHref(im.id)} aria-label={`Browse ${im.name}`}>
              <FolderOpen />
            </a>
          </Button>
          {noDownload ? (
            <Button variant="ghost" size="icon" disabled title={noDownload} aria-label={`Download ${im.name}`}>
              <Download />
            </Button>
          ) : (
            <Button variant="ghost" size="icon" asChild title="Download">
              <a href={urls.image(im.id)} download={im.name} aria-label={`Download ${im.name}`}>
                <Download />
              </a>
            </Button>
          )}
          <Button
            variant="ghost"
            size="icon"
            title={noDelete ?? "Delete"}
            aria-label={`Delete ${im.name}`}
            disabled={!!noDelete || deleting}
            onClick={del}
            className="hover:text-destructive"
          >
            <Trash2 />
          </Button>
        </div>
      </TableCell>
    </TableRow>
  );
}

const ORDER = { builtin: 0, floppy: 1, hdd: 2 } as const;

/** The card is there but has no file system the board reads: say so, offer to format it. */
function UnreadableCard({ error }: { error: string | null }) {
  const { state, refresh } = useBoard();
  const l = limits(state?.hd_sizes_mb ?? []);
  const [asking, setAsking] = useState(false);
  const [fs, setFs] = useState<"exfat" | "fat32">("exfat");
  const [starting, setStarting] = useState(false);

  const ask = () => {
    setFs("exfat");
    setAsking(true);
  };
  const format = async () => {
    setAsking(false);
    setStarting(true);
    try {
      await api.formatSd(fs);
      await refresh();
    } catch (e) {
      toastError(e);
    } finally {
      setStarting(false);
    }
  };

  return (
    <Alert variant="warning" data-testid="sd-unreadable" className="items-center">
      <CircleAlert />
      <div className="min-w-0 flex-1">
        <b>The SD card cannot be read.</b> It needs a FAT32 or exFAT file system. Format it here, or on a
        computer if there is anything on it you want to keep.
        {error && <div className="mt-1">Last try: {error}.</div>}
      </div>
      <Button variant="outline" size="sm" disabled={starting} onClick={ask} data-testid="sd-format">
        Format card…
      </Button>
      {/* The page's confirmation (lib/confirm) with a choice in it. */}
      <AlertDialog open={asking} onOpenChange={(o) => !o && setAsking(false)}>
        <AlertDialogContent>
          <AlertDialogHeader>
            <AlertDialogTitle>Format the SD card?</AlertDialogTitle>
            <AlertDialogDescription>
              Everything on the card is erased and it gets a new, empty file system. This cannot be undone.
            </AlertDialogDescription>
          </AlertDialogHeader>
          <RadioGroup
            name="sd-fs"
            aria-label="File system"
            value={fs}
            onValueChange={setFs}
            options={[
              {
                value: "exfat",
                label: "exFAT (recommended)",
                hint: `Images up to ${l.drive}` + (l.made ? `; disks made here up to ${l.made}` : ""),
              },
              {
                value: "fat32",
                label: "FAT32",
                hint:
                  "For devices that read nothing else. A file stops at 4 GB" +
                  (l.madeOnFat ? `: disks made here up to ${l.madeOnFat}` : ""),
              },
            ]}
          />
          <AlertDialogFooter>
            <AlertDialogCancel>Cancel</AlertDialogCancel>
            <AlertDialogAction destructive onClick={format}>
              Erase and format
            </AlertDialogAction>
          </AlertDialogFooter>
        </AlertDialogContent>
      </AlertDialog>
    </Alert>
  );
}

export default function ImagesPage() {
  const { state } = useBoard();
  const [uploadOpen, setUploadOpen] = useState(false);
  const [createOpen, setCreateOpen] = useState(false);
  // The board shows a failed job until the next one starts; here it can be put away.
  const [dismissed, setDismissed] = useState(() => sessionStorage.getItem(DISMISSED_JOB));
  if (!state) return null;

  const { sd, job } = state;
  const jobKey = job ? `${job.name}:${job.total}:${job.error ?? ""}` : null;
  const dismiss = () => {
    if (!jobKey) return;
    sessionStorage.setItem(DISMISSED_JOB, jobKey);
    setDismissed(jobKey);
  };
  // A card that is mounted, but the board does not know its file system: creating and
  // uploading answer 500, so they are not offered.
  const fsUnknown = sd.state === "ok" && !sd.fs;
  const canAdd = sd.present && !fsUnknown;
  const images = [...state.images].sort(
    (a, b) => ORDER[a.dir] - ORDER[b.dir] || a.name.localeCompare(b.name),
  );

  return (
    <>
      {sd.state === "unreadable" && <UnreadableCard error={sd.error} />}
      {sd.state === "formatting" && (
        <Alert variant="warning" data-testid="sd-formatting">
          <CircleAlert />
          <div>
            <b>Formatting the SD card…</b> Do not take the card out.
          </div>
        </Alert>
      )}
      {sd.state === "ok" && sd.error && (
        <Alert variant="warning" data-testid="sd-error">
          <CircleAlert />
          <div>
            <b>SD card:</b> {sd.error}.
          </div>
        </Alert>
      )}
      {fsUnknown && (
        <Alert variant="destructive" data-testid="sd-fs-unknown">
          <CircleAlert />
          <div>
            <b>{FS_UNKNOWN}.</b> Nothing can be uploaded or created. Check the card and restart the board.
          </div>
        </Alert>
      )}
      {sd.state === "none" && (
        <Alert variant="warning" data-testid="no-sd">
          <CircleAlert />
          <div>
            <b>No SD card.</b> Only the built-in images are available; nothing can be uploaded or created until a
            card is inserted.
          </div>
        </Alert>
      )}

      <div className="flex flex-wrap items-end gap-x-6 gap-y-3">
        <div className="min-w-0 flex-1 basis-56" data-testid="sd-space">
          <div className="text-xs uppercase tracking-wide text-muted-foreground">SD card</div>
          {sd.present ? (
            <>
              <div className="text-sm">
                <span className="font-medium tabular-nums">{formatSize(sd.free)}</span> free of{" "}
                <span className="tabular-nums">{formatSize(sd.total)}</span>
                {sd.fs && <span className="text-muted-foreground" data-testid="sd-fs"> · {FS_LABEL[sd.fs]}</span>}
              </div>
              <Progress className="mt-1 h-1.5 max-w-xs" value={percent(sd.total - sd.free, sd.total)} aria-label="SD card space used" />
              {sd.fs && sd.fs !== "exfat" && (
                <p className="mt-1 text-xs text-muted-foreground" data-testid="sd-fs-note">
                  {NEEDS_EXFAT}.
                </p>
              )}
              {!fsUnknown && <WhatFits sizesMb={state.hd_sizes_mb} />}
            </>
          ) : (
            <div className="text-sm text-muted-foreground">
              {sd.state === "unreadable" ? "not readable" : sd.state === "formatting" ? "formatting…" : "not present"}
            </div>
          )}
        </div>
        <div className="flex flex-wrap gap-2">
          <Button variant="outline" disabled={!canAdd} onClick={() => setCreateOpen(true)}>
            <Plus /> Create hard disk
          </Button>
          <Button disabled={!canAdd} onClick={() => setUploadOpen(true)}>
            <UploadIcon /> Upload image
          </Button>
        </div>
      </div>

      {job && (!job.finished || (job.error && jobKey !== dismissed)) && (
        <Card>
          <CardContent className="flex items-start gap-3 pt-4">
            <div className="min-w-0 flex-1">
              <JobProgress job={job} />
            </div>
            {job.finished && (
              <Button variant="ghost" size="sm" onClick={dismiss} data-testid="job-dismiss">
                Dismiss
              </Button>
            )}
          </CardContent>
        </Card>
      )}

      <Card className="min-w-0 overflow-hidden">
        <Table>
          <TableHeader>
            <TableRow className="hover:bg-transparent">
              <TableHead>Name</TableHead>
              <TableHead className="hidden sm:table-cell">Kind</TableHead>
              <TableHead className="text-right">Size</TableHead>
              <TableHead className="hidden sm:table-cell">Where</TableHead>
              <TableHead className="hidden sm:table-cell">Status</TableHead>
              <TableHead className="text-right">
                <span className="sr-only">Actions</span>
              </TableHead>
            </TableRow>
          </TableHeader>
          <TableBody>
            {images.map((im) => (
              <ImageRow key={im.id} im={im} />
            ))}
            {images.length === 0 && (
              <TableRow>
                <TableCell colSpan={6} className="py-8 text-center text-muted-foreground">
                  No images.
                </TableCell>
              </TableRow>
            )}
          </TableBody>
        </Table>
      </Card>

      <UploadImageDialog open={uploadOpen} onClose={() => setUploadOpen(false)} />
      <CreateDiskDialog open={createOpen} onClose={() => setCreateOpen(false)} />
    </>
  );
}
