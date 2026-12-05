import { useEffect, useRef, useState } from "react";
import {
  CircleAlert, CircleCheck, CornerLeftUp, Disc3, Download, Folder, FolderInput, FolderOpen, FolderPlus, HardDrive, Pencil,
  Plus, Save, Trash2, Upload as UploadIcon, X,
} from "lucide-react";
import { api, urls, type DiskImage, type FolderId, type Job } from "@/lib/api";
import { useBoard } from "@/lib/board";
import { useConfirm } from "@/lib/confirm";
import {
  AlertDialog, AlertDialogAction, AlertDialogCancel, AlertDialogContent, AlertDialogDescription,
  AlertDialogFooter, AlertDialogHeader, AlertDialogTitle,
} from "@/components/ui/alert-dialog";
import { formatSize, percent } from "@/lib/format";
import { FS_LABEL, FS_UNKNOWN, KIND_LABEL, KIND_WORD, MB, driveName, driveTag, heldIn } from "@/lib/labels";
import { asImageName, folderNameError, imageExt, imageNameError } from "@/lib/names";
import { browseHref, imagesHref } from "@/lib/route";
import { toast, toastError } from "@/lib/toast";
import { cn } from "@/lib/utils";
import { BatchError, Check, MoveDialog, forEach } from "@/components/MoveDialog";
import { NameDialog } from "@/components/NameDialog";
import { Alert } from "@/components/ui/alert";
import { Badge } from "@/components/ui/badge";
import {
  Breadcrumb, BreadcrumbItem, BreadcrumbLink, BreadcrumbList, BreadcrumbPage, BreadcrumbSeparator,
} from "@/components/ui/breadcrumb";
import { Button } from "@/components/ui/button";
import { Card, CardContent } from "@/components/ui/card";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";
import { NativeSelect } from "@/components/ui/native-select";
import { Progress } from "@/components/ui/progress";
import { RadioGroup } from "@/components/ui/radio-group";
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from "@/components/ui/table";
import { UploadImagesDialog, folderLabel } from "@/pages/ImageUpload";

const DISMISSED_JOB = "tiny386-dismissed-job";
/** New hard disks get FAT16 up to this size, FAT32 above (the board's rule). */
const FAT16_MAX_MB = 2048;
/** Up to this size the partition has the type every DOS knows; above it, one for LBA. */
const CHS_MAX_MB = 504;
const NEEDS_EXFAT = "Images of 4 GB and more need an SD card formatted exFAT";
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
        <li>
          CD images are plain .ISO files or raw dumps, one file a disc and up to the same sizes: the .BIN of a
          BIN/CUE (the .cue is not needed), a CloneCD .IMG. Audio tracks do not play.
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

// ---- Create a hard disk ------------------------------------------------------

/** folder: the folder of hard disk images the new one goes into ("hdd", "hdd/DOS"). */
function CreateDiskDialog({ open, folder, onClose }: { open: boolean; folder: FolderId; onClose: () => void }) {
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
  const exists = state.images.some((im) => im.id === `${folder}/${finalName}`);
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
      await api.createImage(folder, finalName, sizeMb, kind);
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
              : `A new image with one formatted ${partition} partition, stored on the SD card in ${folderLabel(folder)}.`}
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

// ---- Page --------------------------------------------------------------------

const TOPS = [
  { id: "floppy", label: "Floppy", icon: Save },
  { id: "hdd", label: "Hard disk", icon: HardDrive },
  { id: "cdrom", label: "CD-ROM", icon: Disc3 },
  { id: "builtin", label: "Built-in", icon: CircleCheck },
] as const;

const parentOf = (id: string) => id.slice(0, id.lastIndexOf("/"));
const lastOf = (id: string) => id.slice(id.lastIndexOf("/") + 1);
const plural = (n: number, one: string, many = one + "s") => (n === 1 ? `1 ${one}` : `${n} ${many}`);
const KIND_ICON = { floppy: Save, hd: HardDrive, cd: Disc3 } as const;

/** What is asked for with a name: a new folder, or another name for a folder or an image. */
type Naming = { what: "new" } | { what: "folder"; id: FolderId } | { what: "image"; im: DiskImage };

export default function ImagesPage({ folder: asked }: { folder: string | null }) {
  const { state, refresh } = useBoard();
  const confirm = useConfirm();
  const [queue, setQueue] = useState<File[] | null>(null);
  const [createOpen, setCreateOpen] = useState(false);
  const [naming, setNaming] = useState<Naming | null>(null);
  const [moveOpen, setMoveOpen] = useState(false);
  const [picked, setPicked] = useState<Set<string>>(new Set());
  const [working, setWorking] = useState(false);
  const [dragging, setDragging] = useState(false);
  const fileInput = useRef<HTMLInputElement>(null);
  // The board shows a failed job until the next one starts; here it can be put away.
  const [dismissed, setDismissed] = useState(() => sessionStorage.getItem(DISMISSED_JOB));
  const latest = useRef(state);
  latest.current = state;

  const folder = asked ?? (state && !state.sd.present ? "builtin" : "floppy");
  useEffect(() => setPicked(new Set()), [folder]);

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

  const [top, ...sub] = folder.split("/");
  const builtin = top === "builtin";
  const known = TOPS.some((t) => t.id === folder) || state.folders.includes(folder);
  const onCard = !builtin && sd.present;
  const folders = known ? state.folders.filter((f) => parentOf(f) === folder).sort((a, b) => a.localeCompare(b)) : [];
  const images = known
    ? state.images.filter((im) => im.folder === folder).sort((a, b) => a.name.localeCompare(b.name))
    : [];
  const inside = (f: FolderId) => state.images.filter((im) => im.id.startsWith(f + "/"));
  const taken = (name: string) =>
    folders.some((f) => lastOf(f) === name) || images.some((im) => im.name.toUpperCase() === name);

  /** Why a row cannot be picked, moved, renamed or deleted; null when it can. */
  const lockedImage = (im: DiskImage) =>
    im.builtin
      ? "Built-in images cannot be changed"
      : im.in_use
        ? `${heldIn(im.in_use)} first`
        : im.busy
          ? "Busy"
          : null;
  const lockedFolder = (f: FolderId) => {
    const held = inside(f).find((im) => im.in_use || im.busy);
    return held ? (held.in_use ? `${held.name} in it is in ${driveName(held.in_use)}` : `${held.name} in it is busy`) : null;
  };
  const pickable = [...folders.filter((f) => !lockedFolder(f)), ...images.filter((im) => !lockedImage(im)).map((im) => im.id)];
  const chosen = pickable.filter((id) => picked.has(id));
  const chosenFolders = chosen.filter((id) => state.folders.includes(id));
  const toggle = (id: string, on: boolean) =>
    setPicked((old) => {
      const next = new Set(old);
      if (on) next.add(id);
      else next.delete(id);
      return next;
    });

  /** Run a change, then show the board as it is now. */
  const change = async (job: () => Promise<void>) => {
    setWorking(true);
    try {
      await job();
    } catch (e) {
      toastError(e);
    } finally {
      await refresh();
      setWorking(false);
    }
  };

  const deleteImage = async (im: DiskImage) => {
    const ok = await confirm({
      title: `Delete ${im.name}?`,
      description: `The ${KIND_WORD[im.kind]} image (${formatSize(im.size)}) is deleted from the SD card with everything in it. This cannot be undone.`,
      confirmText: "Delete",
      destructive: true,
    });
    if (!ok) return;
    await change(async () => {
      await api.deleteImage(im.id);
      toast("success", `${im.name} deleted`);
    });
  };

  /** "the 3 images and 1 folder in it", or null for an empty folder */
  const contentOf = (ids: FolderId[]) => {
    const n = ids.reduce((sum, f) => sum + inside(f).length, 0);
    const d = ids.reduce((sum, f) => sum + state.folders.filter((x) => x.startsWith(f + "/")).length, 0);
    return [n ? plural(n, "image") : "", d ? plural(d, "folder") : ""].filter(Boolean).join(" and ") || null;
  };

  const deleteFolder = async (f: FolderId) => {
    const content = contentOf([f]);
    const ok = await confirm({
      title: `Delete the folder ${lastOf(f)}?`,
      description: content
        ? `The folder is deleted from the SD card with the ${content} in it. This cannot be undone.`
        : "The empty folder is deleted from the SD card.",
      confirmText: content ? "Delete everything" : "Delete",
      destructive: true,
    });
    if (!ok) return;
    await change(async () => {
      // With what is in it only when that was said: if more is in it than the page knew,
      // the board refuses (409) and nothing unseen is deleted.
      await api.deleteFolder(f, content !== null);
      toast("success", `Folder ${lastOf(f)} deleted`);
    });
  };

  const deleteChosen = async () => {
    const nImages = chosen.length - chosenFolders.length;
    const what = [nImages ? plural(nImages, "image") : "", chosenFolders.length ? plural(chosenFolders.length, "folder") : ""]
      .filter(Boolean)
      .join(" and ");
    const content = contentOf(chosenFolders);
    const ok = await confirm({
      title: `Delete ${what}?`,
      description:
        `${chosen.map(lastOf).join(", ")}: deleted from the SD card` +
        (content ? `, with the ${content} in the ${chosenFolders.length === 1 ? "folder" : "folders"}` : "") +
        ". This cannot be undone.",
      confirmText: "Delete",
      destructive: true,
    });
    if (!ok) return;
    await change(async () => {
      try {
        const done = await forEach(chosen, lastOf, (id) =>
          chosenFolders.includes(id) ? api.deleteFolder(id, contentOf([id]) !== null) : api.deleteImage(id),
        );
        toast("success", `${plural(done, "item")} deleted`);
        setPicked(new Set());
      } catch (e) {
        if (e instanceof BatchError && e.done) toast("success", `${plural(e.done, "item")} deleted`);
        throw e;
      }
    });
  };

  const moveChosen = async (place: string[]) => {
    const to = [top, ...place].join("/");
    setWorking(true);
    try {
      const done = await forEach(chosen, lastOf, (id) => api.move(id, `${to}/${lastOf(id)}`));
      toast("success", `${plural(done, "item")} moved to ${folderLabel(to)}`);
      setPicked(new Set());
    } catch (e) {
      // what could be moved is moved: the dialog stays, with the rest
      if (e instanceof BatchError && e.done) toast("success", `${plural(e.done, "item")} moved to ${folderLabel(to)}`);
      throw e;
    } finally {
      setWorking(false);
      await refresh();
    }
  };

  const addFiles = (files: File[]) => {
    if (files.length) setQueue(files);
  };
  const dropOk = (e: React.DragEvent) => canAdd && e.dataTransfer.types.includes("Files");
  const onDrop = (e: React.DragEvent) => {
    setDragging(false);
    if (!dropOk(e)) return;
    e.preventDefault();
    addFiles(Array.from(e.dataTransfer.files));
  };

  const deep = sub.length >= state.folder_depth;
  const noFolder = !onCard || !known
    ? "Folders are made on the SD card, under Floppy, Hard disk or CD-ROM"
    : deep
      ? `Folders go ${state.folder_depth} deep at most`
      : null;
  const colSpan = onCard ? 5 : 4;
  /** how the name of the image being renamed must end */
  const renameExt = imageExt(naming?.what === "image" ? naming.im.id : "");
  const allPicked = pickable.length > 0 && chosen.length === pickable.length;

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
          <Button variant="outline" disabled={!!noFolder} title={noFolder ?? undefined} onClick={() => setNaming({ what: "new" })}>
            <FolderPlus /> New folder
          </Button>
          <Button variant="outline" disabled={!canAdd} onClick={() => setCreateOpen(true)}>
            <Plus /> Create hard disk
          </Button>
          <Button disabled={!canAdd} onClick={() => fileInput.current?.click()}>
            <UploadIcon /> Upload images
          </Button>
          <input
            ref={fileInput}
            type="file"
            multiple
            hidden
            data-testid="image-input"
            onChange={(e) => {
              addFiles(Array.from(e.target.files ?? []));
              e.target.value = "";
            }}
          />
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

      <div className="flex flex-wrap items-center gap-x-4 gap-y-2">
        <div className="flex flex-wrap gap-1" role="tablist" aria-label="Kind of image">
          {TOPS.map((t) => {
            const n = state.images.filter((im) => im.dir === t.id).length;
            return (
              <a
                key={t.id}
                role="tab"
                aria-selected={top === t.id}
                href={imagesHref(t.id)}
                data-testid={`top-${t.id}`}
                className={cn(
                  "flex items-center gap-1.5 rounded-md border px-2.5 py-1 text-sm font-medium",
                  top === t.id ? "border-primary bg-primary text-primary-foreground" : "border-input bg-card hover:bg-accent",
                )}
              >
                <t.icon className="size-4" /> {t.label}
                <span className="tabular-nums opacity-70">{n}</span>
              </a>
            );
          })}
        </div>
        {sub.length > 0 && (
          <Breadcrumb className="min-w-0 flex-1 basis-48">
            <BreadcrumbList>
              {[folderLabel(top), ...sub].map((label, i, all) => (
                <BreadcrumbItem key={i}>
                  {i > 0 && <BreadcrumbSeparator />}
                  {i === all.length - 1 ? (
                    <BreadcrumbPage>{label}</BreadcrumbPage>
                  ) : (
                    <BreadcrumbLink href={imagesHref([top, ...sub.slice(0, i)].join("/"))}>{label}</BreadcrumbLink>
                  )}
                </BreadcrumbItem>
              ))}
            </BreadcrumbList>
          </Breadcrumb>
        )}
      </div>

      {chosen.length > 0 && (
        <div className="flex flex-wrap items-center gap-2 rounded-md border border-primary bg-card px-3 py-1.5 text-sm" data-testid="selection">
          <span className="font-medium">{chosen.length} selected</span>
          <span className="flex-1" />
          <Button variant="outline" size="sm" disabled={working} onClick={() => setMoveOpen(true)}>
            <FolderInput /> Move to…
          </Button>
          <Button variant="outline" size="sm" disabled={working} className="hover:text-destructive" onClick={() => void deleteChosen()}>
            <Trash2 /> Delete
          </Button>
          <Button variant="ghost" size="icon" aria-label="Clear the selection" title="Clear the selection" onClick={() => setPicked(new Set())}>
            <X />
          </Button>
        </div>
      )}

      {state.truncated && (
        <Alert variant="destructive" data-testid="truncated">
          <CircleAlert />
          <div>
            Not everything on the SD card is listed: it holds more than 160 images or 64 folders, or a folder could not be
            read. A folder shown as empty may hold images.
          </div>
        </Alert>
      )}

      {!known ? (
        <Alert variant="destructive" data-testid="no-folder">
          <CircleAlert />
          <div className="min-w-0 flex-1">
            There is no folder <span className="font-mono">{folder}</span>
            {sd.present || builtin ? "." : " (no SD card can be read)."}
          </div>
          <Button variant="outline" size="sm" asChild>
            <a href={imagesHref(TOPS.some((t) => t.id === top) ? top : "floppy")}>Go to the top folder</a>
          </Button>
        </Alert>
      ) : (
        <Card
          data-testid="image-dropzone"
          className={cn("min-w-0 overflow-hidden", dragging && "outline-2 outline-dashed outline-primary")}
          onDragEnter={(e) => dropOk(e) && setDragging(true)}
          onDragOver={(e) => {
            if (dropOk(e)) {
              e.preventDefault();
              e.dataTransfer.dropEffect = "copy";
              setDragging(true);
            }
          }}
          onDragLeave={(e) => {
            if (!e.currentTarget.contains(e.relatedTarget as Node | null)) setDragging(false);
          }}
          onDrop={onDrop}
        >
          <Table>
            <TableHeader>
              <TableRow className="hover:bg-transparent">
                {onCard && (
                  <TableHead className="w-8 pr-0">
                    <Check
                      aria-label="Select all"
                      checked={allPicked}
                      disabled={pickable.length === 0}
                      onChange={(e) => setPicked(new Set(e.target.checked ? pickable : []))}
                    />
                  </TableHead>
                )}
                <TableHead>Name</TableHead>
                <TableHead className="text-right">Size</TableHead>
                <TableHead className="hidden sm:table-cell">Status</TableHead>
                <TableHead className="text-right">
                  <span className="sr-only">Actions</span>
                </TableHead>
              </TableRow>
            </TableHeader>
            <TableBody>
              {sub.length > 0 && (
                <TableRow>
                  <TableCell colSpan={colSpan}>
                    <a href={imagesHref(parentOf(folder))} className="flex items-center gap-2 font-mono text-muted-foreground hover:text-foreground">
                      <CornerLeftUp className="size-4" /> ..
                    </a>
                  </TableCell>
                </TableRow>
              )}
              {folders.map((f) => {
                const name = lastOf(f);
                const locked = lockedFolder(f);
                const n = inside(f).length;
                return (
                  <TableRow key={f} data-testid={`folder-${f}`}>
                    <TableCell className="w-8 pr-0">
                      <Check
                        aria-label={`Select ${name}`}
                        checked={picked.has(f) && !locked}
                        disabled={!!locked}
                        title={locked ?? undefined}
                        onChange={(e) => toggle(f, e.target.checked)}
                      />
                    </TableCell>
                    <TableCell>
                      <a href={imagesHref(f)} className="flex items-center gap-2 font-mono font-medium hover:underline">
                        <Folder className="size-4 shrink-0 text-primary" /> {name}
                      </a>
                    </TableCell>
                    <TableCell className="whitespace-nowrap text-right tabular-nums text-muted-foreground">
                      {n ? plural(n, "image") : "empty"}
                    </TableCell>
                    <TableCell className="hidden sm:table-cell" />
                    <TableCell>
                      <div className="flex justify-end gap-0.5">
                        <Button
                          variant="ghost"
                          size="icon"
                          title={locked ?? "Rename"}
                          aria-label={`Rename ${name}`}
                          disabled={!!locked || working}
                          onClick={() => setNaming({ what: "folder", id: f })}
                        >
                          <Pencil />
                        </Button>
                        <Button
                          variant="ghost"
                          size="icon"
                          title={locked ?? "Delete"}
                          aria-label={`Delete ${name}`}
                          disabled={!!locked || working}
                          className="hover:text-destructive"
                          onClick={() => void deleteFolder(f)}
                        >
                          <Trash2 />
                        </Button>
                      </div>
                    </TableCell>
                  </TableRow>
                );
              })}
              {images.map((im) => {
                const locked = lockedImage(im);
                const KindIcon = KIND_ICON[im.kind];
                // A CD image cannot be looked into: its name is no link, and it has no Browse.
                const browsable = im.kind !== "cd";
                const noDownload = im.in_use
                  ? `${heldIn(im.in_use)} to download it`
                  : im.busy
                    ? "Busy"
                    : null;
                const badges = (
                  <>
                    {im.in_use && <Badge>in {driveTag(im.in_use)}</Badge>}
                    {im.busy && <Badge variant="warning">busy</Badge>}
                  </>
                );
                return (
                  <TableRow key={im.id} data-testid={`image-${im.id}`}>
                    {onCard && (
                      <TableCell className="w-8 pr-0">
                        <Check
                          aria-label={`Select ${im.name}`}
                          checked={picked.has(im.id) && !locked}
                          disabled={!!locked}
                          title={locked ?? undefined}
                          onChange={(e) => toggle(im.id, e.target.checked)}
                        />
                      </TableCell>
                    )}
                    <TableCell>
                      {browsable ? (
                        <a href={browseHref(im.id)} className="flex items-center gap-2 font-mono font-medium hover:underline">
                          <KindIcon className="size-4 shrink-0 text-muted-foreground" />
                          {im.name}
                        </a>
                      ) : (
                        <span className="flex items-center gap-2 font-mono font-medium">
                          <KindIcon className="size-4 shrink-0 text-muted-foreground" />
                          {im.name}
                        </span>
                      )}
                      <div className="flex flex-wrap items-center gap-1 pl-6 text-xs text-muted-foreground sm:hidden">
                        {builtin && <span>{KIND_LABEL[im.kind]}</span>}
                        {badges}
                      </div>
                    </TableCell>
                    <TableCell className="whitespace-nowrap text-right tabular-nums">{formatSize(im.size)}</TableCell>
                    <TableCell className="hidden sm:table-cell">
                      <div className="flex flex-wrap items-center gap-1">
                        {builtin && <span className="text-muted-foreground">{KIND_LABEL[im.kind]}</span>}
                        {badges}
                      </div>
                    </TableCell>
                    <TableCell>
                      <div className="flex justify-end gap-0.5">
                        {browsable && (
                          <Button variant="ghost" size="icon" asChild title="Browse files">
                            <a href={browseHref(im.id)} aria-label={`Browse ${im.name}`}>
                              <FolderOpen />
                            </a>
                          </Button>
                        )}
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
                        {!builtin && (
                          <Button
                            variant="ghost"
                            size="icon"
                            title={locked ?? "Rename"}
                            aria-label={`Rename ${im.name}`}
                            disabled={!!locked || working}
                            onClick={() => setNaming({ what: "image", im })}
                          >
                            <Pencil />
                          </Button>
                        )}
                        <Button
                          variant="ghost"
                          size="icon"
                          title={locked ?? "Delete"}
                          aria-label={`Delete ${im.name}`}
                          disabled={!!locked || working}
                          onClick={() => void deleteImage(im)}
                          className="hover:text-destructive"
                        >
                          <Trash2 />
                        </Button>
                      </div>
                    </TableCell>
                  </TableRow>
                );
              })}
              {images.length === 0 && folders.length === 0 && (
                <TableRow className="hover:bg-transparent">
                  <TableCell colSpan={colSpan} className="py-8 text-center text-muted-foreground" data-testid="no-images">
                    {!(builtin || sd.present)
                      ? "No SD card: nothing here."
                      : top === "cdrom"
                        ? `${sub.length ? "This folder is empty." : "No CD images."} Put .ISO or .BIN files in CDROM on the SD card, or upload them here (a .cue is not needed).`
                        : sub.length
                          ? "This folder is empty."
                          : "No images."}
                  </TableCell>
                </TableRow>
              )}
            </TableBody>
          </Table>
          {canAdd && (
            <div className="border-t px-3 py-2 text-center text-xs text-muted-foreground">
              {dragging
                ? "Drop to upload"
                : builtin
                  ? "Drop image files here to upload them to the SD card"
                  : "Drop image files here to upload them into this folder"}
            </div>
          )}
        </Card>
      )}

      <UploadImagesDialog files={queue} folder={known ? folder : "floppy"} onClose={() => setQueue(null)} />
      <CreateDiskDialog open={createOpen} folder={known && top === "hdd" ? folder : "hdd"} onClose={() => setCreateOpen(false)} />
      <NameDialog
        open={naming?.what === "new"}
        title="New folder"
        description={
          <>
            In <span className="font-mono">{folderLabel(folder)}</span>. Up to 8 characters: letters, digits and a few signs, no dot.
          </>
        }
        submitLabel="Make folder"
        icon={<FolderPlus />}
        validate={(name) => folderNameError(name) ?? (taken(name) ? `${name} already exists` : null)}
        onSubmit={async (name) => {
          try {
            await api.makeFolder(`${folder}/${name}`);
            toast("success", `Folder ${name} made`);
          } finally {
            await refresh();
          }
        }}
        onClose={() => setNaming(null)}
      />
      <NameDialog
        open={naming?.what === "folder" || naming?.what === "image"}
        title={`Rename ${naming?.what === "folder" ? `the folder ${lastOf(naming.id)}` : naming?.what === "image" ? naming.im.name : ""}`}
        description={
          naming?.what === "folder"
            ? "Up to 8 characters, no dot. The images in it stay in it."
            : `An 8.3 name ending in ${renameExt === ".IMG" ? ".IMG" : ".ISO or .BIN"}. The content of the image does not change.`
        }
        initial={naming?.what === "folder" ? lastOf(naming.id) : naming?.what === "image" ? naming.im.name.toUpperCase() : ""}
        submitLabel="Rename"
        icon={<Pencil />}
        finish={naming?.what === "image" ? (typed) => asImageName(typed, renameExt) : undefined}
        validate={(name) =>
          (naming?.what === "image" ? imageNameError(name, renameExt) : folderNameError(name)) ??
          (taken(name) ? `${name} already exists` : null)
        }
        onSubmit={async (name) => {
          if (naming?.what !== "folder" && naming?.what !== "image") return;
          const from = naming.what === "folder" ? naming.id : naming.im.id;
          try {
            // (beside where it is, which is not the folder shown if the page went Back meanwhile)
            await api.move(from, `${from.slice(0, from.lastIndexOf("/"))}/${name}`);
            toast("success", `${lastOf(from)} is now ${name}`);
          } finally {
            await refresh();
          }
        }}
        onClose={() => setNaming(null)}
      />
      <MoveDialog
        open={moveOpen}
        what={chosen.length === 1 ? lastOf(chosen[0]) : plural(chosen.length, "item")}
        rootLabel={folderLabel(top)}
        start={sub}
        list={async (place) => {
          const at = [top, ...place].join("/");
          return (latest.current?.folders ?? []).filter((f) => parentOf(f) === at).map(lastOf);
        }}
        blocked={(place) => chosenFolders.includes([top, ...place].join("/"))}
        onMove={moveChosen}
        onClose={() => setMoveOpen(false)}
      />
    </>
  );
}
