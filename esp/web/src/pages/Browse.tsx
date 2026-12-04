import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import {
  CircleAlert, CircleCheck, CornerLeftUp, Download, File as FileIcon, Folder, FolderPlus, Lock, RefreshCw,
  Trash2, Upload as UploadIcon, X,
} from "lucide-react";
import { ApiError, api, joinPath, upload, urls, type FsEntry, type FsListing, type Upload } from "@/lib/api";
import { useBoard, useDriveActions } from "@/lib/board";
import { useConfirm } from "@/lib/confirm";
import { formatSize, formatTime } from "@/lib/format";
import { kindLabel } from "@/lib/labels";
import { nameError, proposeName } from "@/lib/names";
import { browseHref, navigate } from "@/lib/route";
import { toast, toastError } from "@/lib/toast";
import { cn } from "@/lib/utils";
import { Alert } from "@/components/ui/alert";
import { Badge } from "@/components/ui/badge";
import {
  Breadcrumb, BreadcrumbItem, BreadcrumbLink, BreadcrumbList, BreadcrumbPage, BreadcrumbSeparator,
} from "@/components/ui/breadcrumb";
import { Button } from "@/components/ui/button";
import { Card } from "@/components/ui/card";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";
import { NativeSelect } from "@/components/ui/native-select";
import { Progress } from "@/components/ui/progress";
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from "@/components/ui/table";

// ---- New folder --------------------------------------------------------------

function NewFolderDialog({
  open, image, path, entries, onClose, onDone,
}: {
  open: boolean;
  image: string;
  path: string;
  entries: FsEntry[];
  onClose: () => void;
  onDone: () => void;
}) {
  const [name, setName] = useState("");
  const [sending, setSending] = useState(false);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    if (open) {
      setName("");
      setError(null);
      setSending(false);
    }
  }, [open]);

  const err = name ? (nameError(name) ?? (entries.some((e) => e.name === name) ? `${name} already exists` : null)) : null;

  const submit = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!name || err) return;
    setSending(true);
    setError(null);
    try {
      await api.mkdir(image, joinPath(path, name));
      toast("success", `Folder ${name} made`);
      onDone();
      onClose();
    } catch (e2) {
      setError((e2 as Error).message);
    } finally {
      setSending(false);
    }
  };

  return (
    <Dialog open={open} onOpenChange={(o) => !o && onClose()}>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>New folder</DialogTitle>
          <DialogDescription>
            In <span className="font-mono">{path}</span>. DOS names: up to 8 characters, a dot and up to 3 more.
          </DialogDescription>
        </DialogHeader>
        <form onSubmit={submit} className="flex flex-col gap-4">
          <div className="flex flex-col gap-1.5">
            <Label htmlFor="dir-name">Name</Label>
            <Input
              id="dir-name"
              value={name}
              autoFocus
              maxLength={12}
              spellCheck={false}
              autoComplete="off"
              aria-invalid={!!err}
              className="font-mono"
              onChange={(e) => setName(e.target.value.toUpperCase())}
            />
            {err && <p className="text-xs text-destructive">{err}</p>}
          </div>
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
            <Button type="submit" disabled={!name || !!err || sending}>
              <FolderPlus /> Make folder
            </Button>
          </DialogFooter>
        </form>
      </DialogContent>
    </Dialog>
  );
}

// ---- Upload files ------------------------------------------------------------

interface QueueItem {
  key: number;
  file: File;
  name: string;
  status: "pending" | "uploading" | "done" | "error";
  progress: number;
  error: string | null;
}

let queueKey = 1;

function UploadFilesDialog({
  files, image, path, listing, onClose, onChanged,
}: {
  /** The dialog is open while this is not null. */
  files: File[] | null;
  image: string;
  path: string;
  listing: FsListing;
  onClose: () => void;
  onChanged: () => void;
}) {
  const [items, setItems] = useState<QueueItem[]>([]);
  const [running, setRunning] = useState(false);
  const current = useRef<Upload | null>(null);
  const stop = useRef(false);

  useEffect(() => {
    if (files) {
      setItems(
        files.map((file) => ({
          key: queueKey++, file, name: proposeName(file.name), status: "pending", progress: 0, error: null,
        })),
      );
      setRunning(false);
    }
  }, [files]);

  const patch = (key: number, p: Partial<QueueItem>) =>
    setItems((list) => list.map((it) => (it.key === key ? { ...it, ...p } : it)));

  const todo = items.filter((it) => it.status !== "done");
  const problems = new Map<number, string>();
  const notes = new Map<number, string>();
  for (const it of todo) {
    const e = nameError(it.name);
    const clash = listing.entries.find((x) => x.name === it.name);
    if (e) problems.set(it.key, e);
    else if (items.some((o) => o.key !== it.key && o.name === it.name)) problems.set(it.key, "The same name is used twice");
    else if (clash?.dir) problems.set(it.key, "A folder has this name");
    else if (clash) notes.set(it.key, "Replaces the file that is there");
  }
  const totalSize = todo.reduce((n, it) => n + it.file.size, 0);
  const noRoom = totalSize > listing.free;
  const allDone = items.length > 0 && todo.length === 0;

  const start = async () => {
    setRunning(true);
    stop.current = false;
    let failed = 0;
    let sent = 0;
    for (const it of todo) {
      if (stop.current) break;
      patch(it.key, { status: "uploading", progress: 0, error: null });
      const up = upload(urls.file(image, joinPath(path, it.name)), it.file, (f) => patch(it.key, { progress: f }));
      current.current = up;
      try {
        await up.promise;
        patch(it.key, { status: "done", progress: 1 });
        sent++;
      } catch (e) {
        const err = e as ApiError;
        if (err.cancelled) {
          patch(it.key, { status: "pending", progress: 0 });
          break;
        }
        failed++;
        patch(it.key, { status: "error", error: err.message });
      }
    }
    current.current = null;
    setRunning(false);
    if (sent) onChanged();
    if (!failed && !stop.current) {
      toast("success", sent === 1 ? "1 file uploaded" : `${sent} files uploaded`);
      onClose();
    }
  };

  const close = () => {
    stop.current = true;
    current.current?.cancel();
    onClose();
  };

  return (
    <Dialog open={files !== null} onOpenChange={(o) => !o && close()}>
      <DialogContent className="max-w-lg" onInteractOutside={(e) => running && e.preventDefault()}>
        <DialogHeader>
          <DialogTitle>
            Upload {items.length === 1 ? "1 file" : `${items.length} files`} to <span className="font-mono">{path}</span>
          </DialogTitle>
          <DialogDescription>
            Files get DOS 8.3 names in upper case. Change a proposed name if you like; a file with the same name is
            replaced.
          </DialogDescription>
        </DialogHeader>

        <ul className="flex flex-col gap-3" data-testid="upload-queue">
          {items.map((it) => {
            const problem = problems.get(it.key);
            const editable = !running && it.status !== "done";
            return (
              <li key={it.key} className="flex flex-col gap-1">
                <div className="flex items-center gap-2">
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
                  <div className="min-w-0 flex-1 text-xs text-muted-foreground">
                    <div className="truncate" title={it.file.name}>
                      {it.file.name}
                    </div>
                    <div className="tabular-nums">{formatSize(it.file.size)}</div>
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
                {it.status === "uploading" && <Progress value={it.progress * 100} className="h-1.5" />}
                {it.status === "error" && <p className="text-xs text-destructive">{it.error}</p>}
                {it.status !== "done" && problem && <p className="text-xs text-destructive">{problem}</p>}
                {it.status === "pending" && !problem && notes.has(it.key) && (
                  <p className="text-xs text-muted-foreground">{notes.get(it.key)}</p>
                )}
              </li>
            );
          })}
          {items.length === 0 && <li className="text-sm text-muted-foreground">No files left to upload.</li>}
        </ul>

        {noRoom && !allDone && (
          <p className="text-xs text-destructive">
            {formatSize(totalSize)} to upload, but the image has only {formatSize(listing.free)} free.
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

// ---- Page --------------------------------------------------------------------

/** Files (not folders) of a drop. */
function droppedFiles(dt: DataTransfer): File[] {
  const out: File[] = [];
  const items = dt.items ? Array.from(dt.items) : [];
  if (items.length) {
    for (const item of items) {
      if (item.kind !== "file") continue;
      const entry = typeof item.webkitGetAsEntry === "function" ? item.webkitGetAsEntry() : null;
      if (entry && entry.isDirectory) continue;
      const f = item.getAsFile();
      if (f) out.push(f);
    }
    return out;
  }
  return Array.from(dt.files);
}

export default function BrowsePage({ image: imageId, path }: { image: string | null; path: string }) {
  const { state, refresh } = useBoard();
  const { setDrive } = useDriveActions();
  const confirm = useConfirm();

  const image = state?.images.find((im) => im.id === imageId) ?? null;
  const inUse = image?.in_use ?? null;

  const [listing, setListing] = useState<FsListing | null>(null);
  const [error, setError] = useState<ApiError | null>(null);
  const [loading, setLoading] = useState(false);
  const [reloadKey, setReloadKey] = useState(0);
  const [mkdirOpen, setMkdirOpen] = useState(false);
  const [queue, setQueue] = useState<File[] | null>(null);
  const [dragging, setDragging] = useState(false);
  const fileInput = useRef<HTMLInputElement>(null);

  const reload = useCallback(() => setReloadKey((k) => k + 1), []);
  const known = image !== null;

  useEffect(() => {
    if (!imageId || !known || inUse) {
      setListing(null);
      setError(null);
      return;
    }
    let stale = false;
    setLoading(true);
    api.list(imageId, path).then(
      (l) => {
        if (stale) return;
        setListing(l);
        setError(null);
        setLoading(false);
      },
      (e: ApiError) => {
        if (stale) return;
        setListing(null);
        setError(e);
        setLoading(false);
        if (e.status === 409) void refresh(); // attached elsewhere a moment ago
      },
    );
    return () => {
      stale = true;
    };
  }, [imageId, known, inUse, path, reloadKey, refresh]);

  const entries = useMemo(
    () =>
      [...(listing?.entries ?? [])].sort(
        (a, b) => Number(b.dir) - Number(a.dir) || a.name.localeCompare(b.name),
      ),
    [listing],
  );

  if (!state) return null;

  const readonly = listing?.readonly ?? image?.builtin ?? false;
  const canModify = !!listing && !readonly;
  const parts = path.split("/").filter(Boolean);
  const parentPath = "/" + parts.slice(0, -1).join("/");

  const del = async (e: FsEntry) => {
    if (!imageId) return;
    const p = joinPath(path, e.name);
    const ok = await confirm({
      title: `Delete ${e.name}?`,
      description: e.dir
        ? `The folder ${p} is deleted from ${image?.name}.`
        : `The file ${p} (${formatSize(e.size)}) is deleted from ${image?.name}. This cannot be undone.`,
      confirmText: "Delete",
      destructive: true,
    });
    if (!ok) return;
    try {
      try {
        await api.deleteFile(imageId, p);
      } catch (err) {
        if (!(e.dir && err instanceof ApiError && err.status === 409)) throw err;
        const all = await confirm({
          title: `Delete ${e.name} and everything in it?`,
          description: `The board says: ${err.message}.\nDelete the folder with all files and folders inside? This cannot be undone.`,
          confirmText: "Delete everything",
          destructive: true,
        });
        if (!all) return;
        await api.deleteFile(imageId, p, true);
      }
      toast("success", `${e.name} deleted`);
    } catch (err) {
      toastError(err);
    } finally {
      reload();
      void refresh();
    }
  };

  const addFiles = (files: File[]) => {
    if (files.length) setQueue(files);
  };

  const onDrop = (e: React.DragEvent) => {
    setDragging(false);
    if (!canModify || !e.dataTransfer.types.includes("Files")) return;
    e.preventDefault();
    const files = droppedFiles(e.dataTransfer);
    if (files.length === 0) toast("error", "Folders cannot be dropped; drop files");
    addFiles(files);
  };

  const floppies = state.images.filter((im) => im.kind === "floppy");
  const disks = state.images.filter((im) => im.kind === "hd");
  const option = (im: (typeof state.images)[number]) => (
    <option key={im.id} value={im.id}>
      {im.name}
      {im.builtin ? " (built-in)" : ""}
      {im.in_use ? ` — in ${im.in_use.toUpperCase()}:` : ""}
    </option>
  );

  return (
    <>
      <div className="flex flex-wrap items-center gap-x-3 gap-y-2">
        <Label htmlFor="browse-image" className="shrink-0">
          Image
        </Label>
        <NativeSelect
          id="browse-image"
          className="w-full max-w-xs"
          value={image ? image.id : ""}
          onChange={(e) => navigate(browseHref(e.target.value || null))}
        >
          <option value="">Choose an image…</option>
          {floppies.length > 0 && <optgroup label="Floppy">{floppies.map(option)}</optgroup>}
          {disks.length > 0 && <optgroup label="Hard disk">{disks.map(option)}</optgroup>}
        </NativeSelect>
        {image && (
          <div className="flex flex-wrap items-center gap-1.5 text-xs text-muted-foreground">
            <span>
              {kindLabel(image)}, {formatSize(image.size)}
            </span>
            {readonly && (
              <Badge variant="secondary" data-testid="readonly">
                <Lock /> built-in, read-only
              </Badge>
            )}
          </div>
        )}
      </div>

      {!imageId ? (
        <p className="rounded-lg border border-dashed px-4 py-10 text-center text-muted-foreground">
          Choose an image above to see the files in it.
        </p>
      ) : !image ? (
        <Alert variant="destructive" data-testid="no-image">
          <CircleAlert />
          <div>
            There is no image <span className="font-mono">{imageId}</span>
            {state.sd.present ? "." : state.sd.state === "none" ? " (no SD card is present)." : " (the SD card cannot be read)."}
          </div>
        </Alert>
      ) : inUse ? (
        <Alert variant="warning" data-testid="attached" className="items-center">
          <Lock />
          <div className="min-w-0 flex-1">
            This image is attached to drive {inUse.toUpperCase()}: — detach it to manage its files.
          </div>
          {!state.drives[inUse].fixed && (
            <Button variant="outline" size="sm" className="text-foreground" onClick={() => void setDrive(inUse, null)}>
              {inUse === "a" || inUse === "b" ? "Eject" : "Detach"}
            </Button>
          )}
        </Alert>
      ) : (
        <>
          <div className="flex flex-wrap items-center gap-x-4 gap-y-2">
            <Breadcrumb className="min-w-0 flex-1 basis-48">
              <BreadcrumbList>
                {[image.name, ...parts].map((label, i, all) => {
                  const last = i === all.length - 1;
                  return (
                    <BreadcrumbItem key={i}>
                      {i > 0 && <BreadcrumbSeparator />}
                      {last ? (
                        <BreadcrumbPage>{label}</BreadcrumbPage>
                      ) : (
                        <BreadcrumbLink href={browseHref(image.id, "/" + parts.slice(0, i).join("/"))}>{label}</BreadcrumbLink>
                      )}
                    </BreadcrumbItem>
                  );
                })}
              </BreadcrumbList>
            </Breadcrumb>
            <div className="flex flex-wrap items-center gap-2">
              {listing && (
                <span className="text-xs text-muted-foreground" data-testid="fs-free">
                  <span className="font-medium tabular-nums text-foreground">{formatSize(listing.free)}</span> free of{" "}
                  <span className="tabular-nums">{formatSize(listing.total)}</span>
                </span>
              )}
              <Button variant="ghost" size="icon" onClick={reload} title="Read the folder again" aria-label="Refresh">
                <RefreshCw className={cn(loading && "opacity-40")} />
              </Button>
              {canModify && (
                <>
                  <Button variant="outline" size="sm" onClick={() => setMkdirOpen(true)}>
                    <FolderPlus /> New folder
                  </Button>
                  <Button size="sm" onClick={() => fileInput.current?.click()}>
                    <UploadIcon /> Upload files
                  </Button>
                  <input
                    ref={fileInput}
                    type="file"
                    multiple
                    hidden
                    data-testid="file-input"
                    onChange={(e) => {
                      addFiles(Array.from(e.target.files ?? []));
                      e.target.value = "";
                    }}
                  />
                </>
              )}
            </div>
          </div>

          {error ? (
            <Alert variant="destructive" data-testid="fs-error">
              <CircleAlert />
              <div className="min-w-0 flex-1">{error.message}</div>
              {path !== "/" && (
                <Button variant="outline" size="sm" asChild>
                  <a href={browseHref(image.id)}>Go to the top folder</a>
                </Button>
              )}
            </Alert>
          ) : !listing ? (
            <p className="py-10 text-center text-muted-foreground">Reading the folder…</p>
          ) : (
            <Card
              data-testid="dropzone"
              className={cn("relative min-w-0", dragging && "outline-2 outline-dashed outline-primary")}
              onDragEnter={(e) => {
                if (canModify && e.dataTransfer.types.includes("Files")) setDragging(true);
              }}
              onDragOver={(e) => {
                if (canModify && e.dataTransfer.types.includes("Files")) {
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
                    <TableHead>Name</TableHead>
                    <TableHead className="text-right">Size</TableHead>
                    <TableHead className="hidden sm:table-cell">Changed</TableHead>
                    <TableHead>
                      <span className="sr-only">Actions</span>
                    </TableHead>
                  </TableRow>
                </TableHeader>
                <TableBody>
                  {path !== "/" && (
                    <TableRow>
                      <TableCell colSpan={4}>
                        <a href={browseHref(image.id, parentPath)} className="flex items-center gap-2 font-mono text-muted-foreground hover:text-foreground">
                          <CornerLeftUp className="size-4" /> ..
                        </a>
                      </TableCell>
                    </TableRow>
                  )}
                  {entries.map((e) => {
                    const p = joinPath(path, e.name);
                    return (
                      <TableRow key={e.name} data-testid={`entry-${e.name}`}>
                        <TableCell>
                          {e.dir ? (
                            <a href={browseHref(image.id, p)} className="flex items-center gap-2 font-mono font-medium hover:underline">
                              <Folder className="size-4 shrink-0 text-primary" /> {e.name}
                            </a>
                          ) : (
                            <span className="flex items-center gap-2 font-mono">
                              <FileIcon className="size-4 shrink-0 text-muted-foreground" /> {e.name}
                            </span>
                          )}
                          <div className="pl-6 text-xs text-muted-foreground sm:hidden">{formatTime(e.mtime)}</div>
                        </TableCell>
                        <TableCell className="whitespace-nowrap text-right tabular-nums text-muted-foreground">
                          {e.dir ? "" : formatSize(e.size)}
                        </TableCell>
                        <TableCell className="hidden whitespace-nowrap tabular-nums text-muted-foreground sm:table-cell">
                          {formatTime(e.mtime)}
                        </TableCell>
                        <TableCell>
                          <div className="flex justify-end gap-0.5">
                            {!e.dir && (
                              <Button variant="ghost" size="icon" asChild title="Download">
                                <a href={urls.file(image.id, p)} download={e.name} aria-label={`Download ${e.name}`}>
                                  <Download />
                                </a>
                              </Button>
                            )}
                            {canModify && (
                              <Button
                                variant="ghost"
                                size="icon"
                                title="Delete"
                                aria-label={`Delete ${e.name}`}
                                className="hover:text-destructive"
                                onClick={() => void del(e)}
                              >
                                <Trash2 />
                              </Button>
                            )}
                          </div>
                        </TableCell>
                      </TableRow>
                    );
                  })}
                  {listing?.truncated && (
                    <TableRow className="hover:bg-transparent" data-testid="fs-truncated">
                      <TableCell colSpan={4} className="py-3 text-center text-xs text-warning-foreground">
                        This folder has more entries than the board lists at once; the rest is not shown.
                      </TableCell>
                    </TableRow>
                  )}
                  {entries.length === 0 && (
                    <TableRow className="hover:bg-transparent">
                      <TableCell colSpan={4} className="py-8 text-center text-muted-foreground">
                        This folder is empty.
                      </TableCell>
                    </TableRow>
                  )}
                </TableBody>
              </Table>
              {canModify && (
                <div className="border-t px-3 py-2 text-center text-xs text-muted-foreground">
                  {dragging ? "Drop to upload into this folder" : "Drop files here to upload them into this folder"}
                </div>
              )}
            </Card>
          )}

          {listing && canModify && (
            <>
              <NewFolderDialog
                open={mkdirOpen}
                image={image.id}
                path={path}
                entries={listing.entries}
                onClose={() => setMkdirOpen(false)}
                onDone={reload}
              />
              <UploadFilesDialog
                files={queue}
                image={image.id}
                path={path}
                listing={listing}
                onClose={() => setQueue(null)}
                onChanged={() => {
                  reload();
                  void refresh();
                }}
              />
            </>
          )}
        </>
      )}
    </>
  );
}
