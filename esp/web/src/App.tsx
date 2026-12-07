import { useEffect } from "react";
import { PauseCircle, Unplug } from "lucide-react";
import { api } from "@/lib/api";
import { BoardProvider, useBoard } from "@/lib/board";
import { ConfirmProvider } from "@/lib/confirm";
import { localIso } from "@/lib/format";
import { parseHash, useHash } from "@/lib/route";
import { Toaster, toastError } from "@/lib/toast";
import { cn } from "@/lib/utils";
import { Alert } from "@/components/ui/alert";
import DrivesPage from "@/pages/Drives";
import ImagesPage from "@/pages/Images";
import BrowsePage from "@/pages/Browse";
import SettingsPage from "@/pages/Settings";

const TABS = [
  { page: "drives", href: "#/drives", label: "Drives" },
  { page: "images", href: "#/images", label: "Images" },
  { page: "browse", href: "#/browse", label: "Browse" },
  { page: "settings", href: "#/settings", label: "Settings" },
] as const;

let timeSent = false;

function Shell() {
  const { state, offline } = useBoard();
  const route = parseHash(useHash());

  // The board has no battery clock: give it the browser's time and time zone, once per
  // page load. (It keeps network time when it has that, and takes only the zone.)
  useEffect(() => {
    if (timeSent) return;
    timeSent = true;
    const now = new Date();
    api.setTime(localIso(now), -now.getTimezoneOffset()).catch(toastError);
  }, []);

  // A file dropped beside a drop zone must not replace the page.
  useEffect(() => {
    const stop = (e: DragEvent) => {
      if (e.dataTransfer?.types.includes("Files")) e.preventDefault();
    };
    window.addEventListener("dragover", stop);
    window.addEventListener("drop", stop);
    return () => {
      window.removeEventListener("dragover", stop);
      window.removeEventListener("drop", stop);
    };
  }, []);

  return (
    <div className="flex min-h-dvh flex-col">
      <header className="border-b bg-card">
        <div className="mx-auto flex max-w-5xl flex-wrap items-center gap-x-6 gap-y-1 px-4 pt-3">
          <div className="font-mono text-[15px] font-semibold tracking-tight">
            <span className="text-primary">ESPC386</span>
            <span className="text-muted-foreground"> disk manager</span>
          </div>
          <div className="ml-auto flex items-center gap-2 font-mono text-xs text-muted-foreground" data-testid="net">
            <span
              aria-hidden
              className={cn("size-2 rounded-full", offline ? "bg-destructive" : state ? "bg-success" : "bg-muted-foreground")}
            />
            {state ? (
              <span>
                {state.net.hostname} <span className="opacity-60">·</span> {state.net.ip}
              </span>
            ) : (
              <span>{offline ? "offline" : "connecting"}</span>
            )}
          </div>
          <nav className="-mb-px flex w-full gap-1" aria-label="Pages">
            {TABS.map((t) => (
              <a
                key={t.page}
                href={t.href}
                aria-current={route.page === t.page ? "page" : undefined}
                className={cn(
                  "border-b-2 px-3 py-2 text-sm font-medium",
                  route.page === t.page
                    ? "border-primary text-foreground"
                    : "border-transparent text-muted-foreground hover:text-foreground",
                )}
              >
                {t.label}
              </a>
            ))}
          </nav>
        </div>
      </header>

      <main className="mx-auto flex w-full max-w-5xl flex-1 flex-col gap-4 px-4 py-4">
        {offline && (
          <Alert variant="destructive" data-testid="offline">
            <Unplug />
            <div>
              <b>{offline}.</b> {state ? "What is shown may be out of date; trying again every 2 seconds." : "Trying again every 2 seconds."}
            </div>
          </Alert>
        )}
        {state?.paused && (
          <Alert variant="warning" data-testid="paused">
            <PauseCircle />
            <div>The on-screen menu is open on the board; the PC is paused.</div>
          </Alert>
        )}
        {!state ? (
          !offline && <p className="py-10 text-center text-muted-foreground">Asking the board…</p>
        ) : route.page === "drives" ? (
          <DrivesPage />
        ) : route.page === "images" ? (
          <ImagesPage folder={route.folder} />
        ) : route.page === "settings" ? (
          <SettingsPage />
        ) : (
          <BrowsePage image={route.image} path={route.path} />
        )}
      </main>
    </div>
  );
}

export default function App() {
  return (
    <ConfirmProvider>
      <BoardProvider>
        <Shell />
      </BoardProvider>
      <Toaster />
    </ConfirmProvider>
  );
}
