import { useEffect, useState } from "react";
import { CircleAlert, CornerLeftUp, Folder, FolderInput } from "lucide-react";
import { Alert } from "@/components/ui/alert";
import { Button } from "@/components/ui/button";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";

/**
 * Where to move things: a walk through folders, then "Move here". A place is the list of
 * folder names from the top down ([] is the top). `list` answers the folders in a place;
 * `blocked` says why a place cannot be the target or be entered (a folder that is itself
 * being moved). `onMove` moves everything and throws with what went wrong.
 */
export function MoveDialog({
  open, what, rootLabel, start, list, blocked, onMove, onClose,
}: {
  open: boolean;
  /** "3 items", "GAMES.IMG" */
  what: string;
  /** the name of the top place: "Floppy images", "WORK.IMG" */
  rootLabel: string;
  /** where the things are now: the walk starts there, and it is no target */
  start: string[];
  list: (place: string[]) => Promise<string[]>;
  blocked?: (place: string[]) => boolean;
  onMove: (target: string[]) => Promise<void>;
  onClose: () => void;
}) {
  const [place, setPlace] = useState<string[]>([]);
  const [folders, setFolders] = useState<string[] | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [moving, setMoving] = useState(false);
  /** the folders of this place could not be read: it is no target */
  const [unread, setUnread] = useState(false);

  useEffect(() => {
    if (open) {
      setPlace(start);
      setError(null);
      setMoving(false);
    }
    // (start is a new array at every render of the page: only opening counts)
  }, [open]);

  const key = place.join("/");
  useEffect(() => {
    if (!open) return;
    let stale = false;
    setFolders(null);
    setUnread(false);
    list(place).then(
      (l) => !stale && setFolders([...l].sort((a, b) => a.localeCompare(b))),
      (e: Error) => {
        if (stale) return;
        setFolders([]);
        setUnread(true);
        setError(`The folders could not be read: ${e.message}`);
      },
    );
    return () => {
      stale = true;
    };
  }, [open, key]);

  const here = key === start.join("/");
  const go = (p: string[]) => {
    setError(null);
    setPlace(p);
  };
  const move = async () => {
    setMoving(true);
    setError(null);
    try {
      await onMove(place);
      onClose();
    } catch (e) {
      setError((e as Error).message);
    } finally {
      setMoving(false);
    }
  };

  return (
    // (while it moves it stays: what fails is said here, and nothing else starts meanwhile)
    <Dialog open={open} onOpenChange={(o) => !o && !moving && onClose()}>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>Move {what}</DialogTitle>
          <DialogDescription>Choose the folder to move to.</DialogDescription>
        </DialogHeader>

        <div className="rounded-md border" data-testid="move-picker">
          <div className="flex flex-wrap items-center gap-1 border-b bg-muted px-2 py-1.5 font-mono text-sm" data-testid="move-target">
            <Folder className="size-4 shrink-0 text-primary" />
            <span className="font-semibold">{[rootLabel, ...place].join(" / ")}</span>
          </div>
          <ul className="flex max-h-[40dvh] min-h-24 flex-col overflow-y-auto p-1">
            {place.length > 0 && (
              <li>
                <button
                  type="button"
                  className="flex w-full items-center gap-2 rounded-md px-2 py-1.5 text-left font-mono text-sm text-muted-foreground hover:bg-accent"
                  onClick={() => go(place.slice(0, -1))}
                >
                  <CornerLeftUp className="size-4" /> ..
                </button>
              </li>
            )}
            {folders === null ? (
              <li className="px-2 py-1.5 text-sm text-muted-foreground">Reading…</li>
            ) : (
              folders.map((name) => {
                const no = blocked?.([...place, name]) ?? false;
                return (
                  <li key={name}>
                    <button
                      type="button"
                      disabled={no}
                      title={no ? "This folder is being moved" : undefined}
                      className="flex w-full items-center gap-2 rounded-md px-2 py-1.5 text-left font-mono text-sm hover:bg-accent disabled:opacity-45 disabled:hover:bg-transparent"
                      onClick={() => go([...place, name])}
                    >
                      <Folder className="size-4 shrink-0 text-primary" /> {name}
                    </button>
                  </li>
                );
              })
            )}
            {folders !== null && !unread && folders.length === 0 && place.length === 0 && (
              <li className="px-2 py-1.5 text-sm text-muted-foreground">No folders here yet. Make one with “New folder”.</li>
            )}
            {folders !== null && !unread && folders.length === 0 && place.length > 0 && (
              <li className="px-2 py-1.5 text-sm text-muted-foreground">No folders in here.</li>
            )}
          </ul>
        </div>
        {here && <p className="text-xs text-muted-foreground">Already in this folder: choose another one.</p>}
        {error && (
          <Alert variant="destructive">
            <CircleAlert />
            <div className="whitespace-pre-line">{error}</div>
          </Alert>
        )}

        <DialogFooter>
          <Button variant="outline" onClick={onClose} disabled={moving}>
            {error && !moving ? "Close" : "Cancel"}
          </Button>
          <Button onClick={move} disabled={here || moving || unread || folders === null}>
            <FolderInput /> Move here
          </Button>
        </DialogFooter>
      </DialogContent>
    </Dialog>
  );
}

/** Do `job` for every item, one after the other; throws with one line per failure. */
export async function forEach<T>(items: T[], label: (item: T) => string, job: (item: T) => Promise<unknown>): Promise<number> {
  const failed: string[] = [];
  let done = 0;
  for (const it of items) {
    try {
      await job(it);
      done++;
    } catch (e) {
      failed.push(`${label(it)}: ${(e as Error).message}`);
    }
  }
  if (failed.length) throw new BatchError(failed, done);
  return done;
}

export class BatchError extends Error {
  done: number;
  constructor(failed: string[], done: number) {
    super(failed.join("\n"));
    this.name = "BatchError";
    this.done = done;
  }
}

/** A checkbox of a list: a row's, or the one in the header for all rows. */
export function Check({ className, ...props }: React.ComponentProps<"input">) {
  return <input type="checkbox" className={"size-4 shrink-0 accent-primary align-middle " + (className ?? "")} {...props} />;
}
