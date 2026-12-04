import { useSyncExternalStore } from "react";
import { CircleAlert, CircleCheck, X } from "lucide-react";
import { cn } from "@/lib/utils";

type ToastKind = "error" | "success";
interface ToastItem {
  id: number;
  kind: ToastKind;
  text: string;
}

let items: ToastItem[] = [];
let nextId = 1;
const listeners = new Set<() => void>();
const emit = () => listeners.forEach((l) => l());

function dismiss(id: number) {
  items = items.filter((t) => t.id !== id);
  emit();
}

export function toast(kind: ToastKind, text: string) {
  // The same error twice in a row (a retry, a double click) is shown once.
  if (items.some((t) => t.kind === kind && t.text === text)) return;
  const id = nextId++;
  items = [...items.slice(-3), { id, kind, text }];
  emit();
  // An error of several lines (what failed of many things) stays until it is dismissed.
  if (kind === "error" && text.includes("\n")) return;
  setTimeout(() => dismiss(id), kind === "error" ? 10000 : 4000);
}

/** Show the text of an error (for API errors: the server's own text). */
export function toastError(e: unknown) {
  toast("error", e instanceof Error ? e.message : String(e));
}

export function Toaster() {
  const list = useSyncExternalStore(
    (l) => {
      listeners.add(l);
      return () => listeners.delete(l);
    },
    () => items,
  );
  return (
    <div
      aria-live="polite"
      className="pointer-events-none fixed inset-x-0 bottom-0 z-[100] flex flex-col items-center gap-2 p-4 sm:items-end"
    >
      {list.map((t) => (
        <div
          key={t.id}
          role={t.kind === "error" ? "alert" : "status"}
          data-toast={t.kind}
          className={cn(
            "pointer-events-auto flex w-full max-w-sm items-start gap-2.5 rounded-lg border bg-card px-3.5 py-3 text-sm shadow-lg",
            t.kind === "error" && "border-destructive",
          )}
        >
          {t.kind === "error" ? (
            <CircleAlert className="mt-0.5 size-4 shrink-0 text-destructive" />
          ) : (
            <CircleCheck className="mt-0.5 size-4 shrink-0 text-success" />
          )}
          <div className="min-w-0 flex-1 whitespace-pre-line break-words">{t.text}</div>
          <button
            type="button"
            aria-label="Dismiss"
            className="rounded-sm p-0.5 text-muted-foreground hover:bg-accent hover:text-foreground"
            onClick={() => dismiss(t.id)}
          >
            <X className="size-4" />
          </button>
        </div>
      ))}
    </div>
  );
}
