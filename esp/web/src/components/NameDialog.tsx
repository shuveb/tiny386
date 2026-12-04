import { useEffect, useState, type ReactNode } from "react";
import { CircleAlert } from "lucide-react";
import { Alert } from "@/components/ui/alert";
import { Button } from "@/components/ui/button";
import { Dialog, DialogContent, DialogDescription, DialogFooter, DialogHeader, DialogTitle } from "@/components/ui/dialog";
import { Input } from "@/components/ui/input";
import { Label } from "@/components/ui/label";

/**
 * One name is asked for: a new folder's, or the new name of something that is renamed.
 * `validate` gets the name as it will be used (after `finish`) and answers what is wrong
 * with it; `onSubmit` does the work and throws with the board's text when it fails.
 */
export function NameDialog({
  open, title, description, initial = "", submitLabel, icon, finish = (s) => s, validate, onSubmit, onClose,
}: {
  open: boolean;
  title: string;
  description: ReactNode;
  /** the name the field starts with (a rename) */
  initial?: string;
  submitLabel: string;
  icon?: ReactNode;
  /** what the typed text becomes ("GAMES" -> "GAMES.IMG") */
  finish?: (typed: string) => string;
  validate: (name: string) => string | null;
  onSubmit: (name: string) => Promise<void>;
  onClose: () => void;
}) {
  const [typed, setTyped] = useState("");
  const [sending, setSending] = useState(false);
  const [error, setError] = useState<string | null>(null);

  useEffect(() => {
    if (open) {
      setTyped(initial);
      setError(null);
      setSending(false);
    }
  }, [open, initial]);

  const name = finish(typed);
  const unchanged = name === initial;
  const problem = typed && !unchanged ? validate(name) : null;

  const submit = async (e: React.FormEvent) => {
    e.preventDefault();
    if (!typed || problem || unchanged) return;
    setSending(true);
    setError(null);
    try {
      await onSubmit(name);
      onClose();
    } catch (e2) {
      setError((e2 as Error).message);
    } finally {
      setSending(false);
    }
  };

  return (
    <Dialog open={open} onOpenChange={(o) => !o && !sending && onClose()}>
      <DialogContent>
        <DialogHeader>
          <DialogTitle>{title}</DialogTitle>
          <DialogDescription>{description}</DialogDescription>
        </DialogHeader>
        <form onSubmit={submit} className="flex flex-col gap-4">
          <div className="flex flex-col gap-1.5">
            <Label htmlFor="name-field">Name</Label>
            <Input
              id="name-field"
              value={typed}
              autoFocus
              maxLength={12}
              spellCheck={false}
              autoComplete="off"
              aria-invalid={!!problem}
              className="font-mono"
              onChange={(e) => setTyped(e.target.value.toUpperCase())}
            />
            {problem && <p className="text-xs text-destructive">{problem}</p>}
            {!problem && typed && name !== typed && (
              <p className="text-xs text-muted-foreground">
                Stored as <span className="font-mono">{name}</span>
              </p>
            )}
          </div>
          {error && (
            <Alert variant="destructive">
              <CircleAlert />
              <div>{error}</div>
            </Alert>
          )}
          <DialogFooter>
            <Button variant="outline" onClick={onClose} disabled={sending}>
              Cancel
            </Button>
            <Button type="submit" disabled={!typed || !!problem || unchanged || sending}>
              {icon} {submitLabel}
            </Button>
          </DialogFooter>
        </form>
      </DialogContent>
    </Dialog>
  );
}
