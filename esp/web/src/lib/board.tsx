import { createContext, useCallback, useContext, useEffect, useRef, useState, type ReactNode } from "react";
import { api, type BoardState, type DiskImage, type DriveLetter } from "@/lib/api";
import { useConfirm } from "@/lib/confirm";
import { driveKind, driveTag } from "@/lib/labels";
import { toast, toastError } from "@/lib/toast";

const POLL_MS = 2000;

interface Board {
  /** Null until the first answer. */
  state: BoardState | null;
  /** Set while the board does not answer. */
  offline: string | null;
  /** Fetch the state now (after a change); resolves when it has arrived. */
  refresh: () => Promise<void>;
}

const BoardContext = createContext<Board>({ state: null, offline: null, refresh: async () => {} });
export const useBoard = () => useContext(BoardContext);

export function BoardProvider({ children }: { children: ReactNode }) {
  const [state, setState] = useState<BoardState | null>(null);
  const [offline, setOffline] = useState<string | null>(null);
  const seq = useRef(0);
  const pending = useRef(0);
  const lastJson = useRef("");

  const refresh = useCallback(async () => {
    const mine = ++seq.current;
    pending.current++;
    try {
      const s = await api.state();
      if (mine !== seq.current) return; // a newer request is on its way
      const json = JSON.stringify(s);
      if (json !== lastJson.current) {
        lastJson.current = json;
        setState(s);
      }
      setOffline(null);
    } catch (e) {
      if (mine === seq.current) setOffline(e instanceof Error ? e.message : String(e));
    } finally {
      pending.current--;
    }
  }, []);

  // Poll every 2 s; not while the tab is hidden.
  useEffect(() => {
    let timer: ReturnType<typeof setInterval> | null = null;
    const tick = () => {
      if (pending.current === 0) void refresh();
    };
    const start = () => {
      if (timer === null) timer = setInterval(tick, POLL_MS);
    };
    const stop = () => {
      if (timer !== null) clearInterval(timer);
      timer = null;
    };
    const onVisibility = () => {
      if (document.hidden) stop();
      else {
        tick();
        start();
      }
    };
    void refresh();
    if (!document.hidden) start();
    document.addEventListener("visibilitychange", onVisibility);
    return () => {
      stop();
      document.removeEventListener("visibilitychange", onVisibility);
    };
  }, [refresh]);

  return <BoardContext.Provider value={{ state, offline, refresh }}>{children}</BoardContext.Provider>;
}

export const isHardDisk = (letter: DriveLetter) => letter === "c" || letter === "d";

export const RESET_WARNING = "This resets the emulated PC.";

/** Attach/detach with the reset confirmation for C: and D:; floppies and CDs change live. */
export function useDriveActions() {
  const { refresh } = useBoard();
  const confirm = useConfirm();

  const setDrive = useCallback(
    async (letter: DriveLetter, image: DiskImage | null): Promise<boolean> => {
      const cd = driveKind(letter) === "cd";
      const L = cd ? "the CD-ROM drive" : driveTag(letter);
      const hd = isHardDisk(letter);
      if (hd) {
        const ok = await confirm({
          title: image ? `Attach ${image.name} to ${L}?` : `Detach the image from ${L}?`,
          description: RESET_WARNING,
          confirmText: image ? "Attach and reset" : "Detach and reset",
          destructive: true,
        });
        if (!ok) return false;
      }
      try {
        await api.setDrive(letter, image ? image.id : null);
        toast(
          "success",
          image ? `${image.name} is in ${L}` : hd ? `${L} detached` : cd ? "CD ejected" : `${L} ejected`,
        );
        return true;
      } catch (e) {
        toastError(e);
        return false;
      } finally {
        await refresh();
      }
    },
    [confirm, refresh],
  );

  return { setDrive };
}
