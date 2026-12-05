import { useState } from "react";
import { Disc, Disc3, HardDrive, Power, RotateCcw, Save } from "lucide-react";
import { api, type DiskImage, type DriveLetter, type ImageKind } from "@/lib/api";
import { RESET_WARNING, useBoard, useDriveActions } from "@/lib/board";
import { useConfirm } from "@/lib/confirm";
import { formatSize } from "@/lib/format";
import { KIND_LABEL, KIND_WORD, driveKind, driveTag, whereLabel } from "@/lib/labels";
import { toast, toastError } from "@/lib/toast";
import { cn } from "@/lib/utils";
import { Badge } from "@/components/ui/badge";
import { Button } from "@/components/ui/button";
import { Card, CardContent, CardFooter, CardHeader } from "@/components/ui/card";
import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from "@/components/ui/dialog";

const LETTERS: DriveLetter[] = ["a", "b", "c", "d", "e"];
const KIND_ICON = { floppy: Save, hd: HardDrive, cd: Disc3 } as const;
/** What a change of that kind of drive does to the PC, for the picker. */
const CHANGE_NOTE: Record<ImageKind, string> = {
  floppy: "The floppy is changed while the PC runs.",
  hd: RESET_WARNING,
  cd: "The disc is changed while the PC runs: no reset. In DOS the drive has the first free letter after the hard disks.",
};

function PickerDialog({
  letter,
  onClose,
  onPick,
}: {
  letter: DriveLetter | null;
  onClose: () => void;
  onPick: (letter: DriveLetter, image: DiskImage) => void;
}) {
  const { state } = useBoard();
  const kind = (letter && state?.drives[letter]?.kind) || (letter ? driveKind(letter) : "floppy");
  const Icon = KIND_ICON[kind];
  const choices = (state?.images ?? [])
    .filter((im) => im.kind === kind && !im.in_use && !im.busy)
    .sort((a, b) => a.name.localeCompare(b.name));

  return (
    <Dialog open={letter !== null} onOpenChange={(o) => !o && onClose()}>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>
            {kind === "cd" ? "CD image for the CD-ROM drive" : `${kind === "hd" ? "Hard disk image" : "Floppy image"} for ${letter?.toUpperCase()}:`}
          </DialogTitle>
          <DialogDescription>
            {CHANGE_NOTE[kind]} Images in another drive or busy are not listed.
          </DialogDescription>
        </DialogHeader>
        {choices.length === 0 ? (
          <p className="rounded-md border border-dashed px-3 py-6 text-center text-sm text-muted-foreground">
            No free {KIND_WORD[kind]} image.{" "}
            {kind === "cd" ? "Put .ISO or .BIN files in CDROM on the SD card, or upload them on the" : "Upload or create one on the"}{" "}
            <a href={kind === "cd" ? "#/images/cdrom" : "#/images"} className="text-primary underline">
              Images
            </a>{" "}
            page.
          </p>
        ) : (
          <ul className="-mx-1 flex max-h-[50dvh] flex-col overflow-y-auto" data-testid="picker-list">
            {choices.map((im) => (
              <li key={im.id}>
                <button
                  type="button"
                  className="flex w-full items-center gap-3 rounded-md px-2 py-2 text-left hover:bg-accent"
                  onClick={() => letter && onPick(letter, im)}
                >
                  <Icon className="size-4 shrink-0 text-muted-foreground" />
                  <span className="min-w-0 flex-1">
                    <span className="block truncate font-mono text-sm font-medium">{im.name}</span>
                    <span className="block text-xs text-muted-foreground">{whereLabel(im)}</span>
                  </span>
                  <span className="shrink-0 text-xs tabular-nums text-muted-foreground">{formatSize(im.size)}</span>
                </button>
              </li>
            ))}
          </ul>
        )}
      </DialogContent>
    </Dialog>
  );
}

function DriveCard({ letter, onChoose }: { letter: DriveLetter; onChoose: () => void }) {
  const { state } = useBoard();
  const { setDrive } = useDriveActions();
  const [working, setWorking] = useState(false);
  if (!state) return null;

  const drive = state.drives[letter];
  const kind = drive.kind ?? driveKind(letter);
  const hd = kind === "hd";
  const cd = kind === "cd";
  const image = drive.image ? state.images.find((im) => im.id === drive.image) : undefined;
  const loaded = drive.image !== null || drive.path !== null;
  const name = image?.name ?? drive.image ?? drive.path;

  const remove = async () => {
    setWorking(true);
    await setDrive(letter, null);
    setWorking(false);
  };

  return (
    <Card data-testid={`drive-${letter}`} className="flex flex-col">
      <CardHeader className="flex-row items-center gap-3">
        <div className="flex size-11 items-center justify-center rounded-md border bg-muted font-mono text-xl font-bold">
          {cd ? "CD" : driveTag(letter)}
        </div>
        <div className="min-w-0 flex-1">
          <div className="flex items-center gap-1.5 text-xs uppercase tracking-wide text-muted-foreground">
            {hd ? <HardDrive className="size-3.5" /> : cd ? <Disc3 className="size-3.5" /> : <Disc className="size-3.5" />}
            {KIND_LABEL[kind]}
          </div>
        </div>
        <span
          title={loaded ? "Image attached" : "Empty"}
          className={cn("size-2.5 rounded-full border", loaded ? "border-success bg-success" : "border-input bg-transparent")}
        />
      </CardHeader>
      <CardContent className="flex-1">
        {loaded ? (
          <>
            <div className="truncate font-mono text-[15px] font-semibold" title={name ?? ""} data-testid="drive-image">
              {name}
            </div>
            <div className="mt-1 flex flex-wrap items-center gap-1.5 text-xs text-muted-foreground">
              {image ? (
                <>
                  <span className="tabular-nums">{formatSize(image.size)}</span>
                  {image.builtin ? <Badge variant="secondary">built-in</Badge> : <span>· {whereLabel(image)}</span>}
                </>
              ) : (
                <span>{drive.image ? "Not in the image list" : "A file set in tiny386.ini, outside the image folders"}</span>
              )}
            </div>
          </>
        ) : (
          <>
            <div className="font-mono text-[15px] text-muted-foreground" data-testid="drive-image">
              empty
            </div>
            <div className="mt-1 text-xs text-muted-foreground">{hd ? "No disk attached" : cd ? "No disc in the drive" : "No floppy in the drive"}</div>
          </>
        )}
      </CardContent>
      <CardFooter>
        {drive.fixed ? (
          <span className="text-xs text-muted-foreground" data-testid="drive-fixed">
            Set in tiny386.ini; it cannot be changed here.
          </span>
        ) : (
          <>
            <Button variant="outline" size="sm" onClick={onChoose} disabled={working}>
              {loaded ? "Change…" : hd ? "Attach…" : "Insert…"}
            </Button>
            {loaded && (
              <Button variant="ghost" size="sm" onClick={remove} disabled={working}>
                {hd ? "Detach" : "Eject"}
              </Button>
            )}
          </>
        )}
      </CardFooter>
    </Card>
  );
}

export default function DrivesPage() {
  const { state, refresh } = useBoard();
  const { setDrive } = useDriveActions();
  const confirm = useConfirm();
  const [picking, setPicking] = useState<DriveLetter | null>(null);
  const [working, setWorking] = useState(false);
  if (!state) return null;

  const choose = (letter: DriveLetter) => {
    setPicking(letter);
    void refresh(); // the list should not be up to 2 s old
  };
  const pick = (letter: DriveLetter, image: DiskImage) => {
    setPicking(null);
    void setDrive(letter, image);
  };

  const act = async (what: "reset" | "defaults") => {
    const ok = await confirm(
      what === "reset"
        ? {
            title: "Reset the PC?",
            description: "The emulated PC restarts at once, as if its reset button was pressed. Unsaved work in it is lost.",
            confirmText: "Reset PC",
            destructive: true,
          }
        : {
            title: "Back to ini defaults?",
            description: "The drive choices made here are forgotten: all drives go back to what tiny386.ini says. " + RESET_WARNING,
            confirmText: "Use defaults and reset",
            destructive: true,
          },
    );
    if (!ok) return;
    setWorking(true);
    try {
      await (what === "reset" ? api.reset() : api.defaults());
      toast("success", what === "reset" ? "The PC was reset" : "Drives are back to the ini defaults; the PC was reset");
    } catch (e) {
      toastError(e);
    } finally {
      await refresh();
      setWorking(false);
    }
  };

  return (
    <>
      <div className="grid grid-cols-1 gap-3 sm:grid-cols-2 lg:grid-cols-5">
        {LETTERS.filter((l) => state.drives[l]).map((l) => (
          <DriveCard key={l} letter={l} onChoose={() => choose(l)} />
        ))}
      </div>

      <Card>
        <CardContent className="flex flex-wrap items-center gap-x-6 gap-y-3 pt-4">
          <div className="min-w-0 flex-1 basis-60 text-sm">
            <div className="font-medium">Emulated PC</div>
            <div className="text-muted-foreground">
              Board <span className="font-mono text-foreground">{state.net.hostname}</span> at{" "}
              <span className="font-mono text-foreground">{state.net.ip}</span>
              {" · "}
              {state.paused ? "paused" : "running"}. Changing C: or D: resets the PC; floppies and CDs change live, without a reset.
            </div>
          </div>
          <div className="flex flex-wrap gap-2">
            <Button variant="outline" onClick={() => act("defaults")} disabled={working}>
              <RotateCcw /> Back to ini defaults
            </Button>
            <Button variant="destructive" onClick={() => act("reset")} disabled={working}>
              <Power /> Reset PC
            </Button>
          </div>
        </CardContent>
      </Card>

      <PickerDialog letter={picking} onClose={() => setPicking(null)} onPick={pick} />
    </>
  );
}
