import { useCallback, useEffect, useRef, useState } from "react";
import { CircleAlert, Clock, Monitor, RotateCcw } from "lucide-react";
import { useBoard } from "@/lib/board";
import { formatTime, utcOffsetText } from "@/lib/format";
import { api, type NumberSetting, type Setting, type Settings } from "@/lib/api";
import { toast, toastError } from "@/lib/toast";
import { Alert } from "@/components/ui/alert";
import { Button } from "@/components/ui/button";
import { Card, CardContent, CardDescription, CardHeader, CardTitle } from "@/components/ui/card";
import { RadioGroup } from "@/components/ui/radio-group";

const POLL_MS = 2000;
/** A slider is sent this long after it last moved, not at every step on the way. */
const SLIDER_MS = 300;

function numberText(s: NumberSetting, value: number): string {
  if (value === 0 && s.zero) return s.zero;
  return s.unit ? `${value} ${s.unit}` : String(value);
}

function NumberControl({ setting, disabled, onChange }: { setting: NumberSetting; disabled: boolean; onChange: (value: number) => void }) {
  // What the slider shows while it is moved; null: the board's value.
  const [draft, setDraft] = useState<number | null>(null);
  const timer = useRef<ReturnType<typeof setTimeout> | null>(null);
  const shown = draft ?? setting.value;

  // The board has the value the slider was left at (or answered at all): show the board's again.
  useEffect(() => {
    if (timer.current === null) setDraft(null);
  }, [setting.value]);
  // Leaving the page while a move waits to be sent: it is sent now, not dropped.
  const waiting = useRef<(() => void) | null>(null);
  useEffect(
    () => () => {
      if (timer.current !== null) {
        clearTimeout(timer.current);
        waiting.current?.();
      }
    },
    [],
  );

  const move = (value: number) => {
    setDraft(value);
    if (timer.current !== null) clearTimeout(timer.current);
    waiting.current = () => onChange(value);
    timer.current = setTimeout(() => {
      timer.current = null;
      onChange(value);
    }, SLIDER_MS);
  };

  return (
    <div className="flex items-center gap-3">
      <input
        type="range"
        aria-label={setting.label}
        min={setting.min}
        max={setting.max}
        step={setting.step}
        value={shown}
        disabled={disabled}
        onChange={(e) => move(Number(e.target.value))}
        className="h-9 min-w-0 flex-1 accent-(--primary)"
      />
      <output className="w-28 shrink-0 text-right font-mono text-sm tabular-nums" data-testid={`value-${setting.key}`}>
        {numberText(setting, shown)}
      </output>
    </div>
  );
}

/** onChange gets the setting with its new value: a choice's is one of its choices, a number's a number. */
function SettingControl({ setting, disabled, onChange }: { setting: Setting; disabled: boolean; onChange: (next: Setting) => void }) {
  switch (setting.type) {
    case "choice":
      return (
        <RadioGroup
          name={setting.key}
          aria-label={setting.label}
          value={setting.value}
          onValueChange={(value) => onChange({ ...setting, value })}
          disabled={disabled}
          options={setting.choices.map((c) => ({
            value: c.value,
            label: c.label,
            hint: c.value === setting.default ? "The default" : undefined,
          }))}
          className="sm:flex-row sm:flex-wrap sm:[&>label]:min-w-52 sm:[&>label]:flex-1"
        />
      );
    case "number":
      return <NumberControl setting={setting} disabled={disabled} onChange={(value) => onChange({ ...setting, value })} />;
    default: {
      // a kind of setting this page was not built for: said, not shown as something else
      const unknown: never = setting;
      return <p className="text-sm text-muted-foreground">This page cannot change {(unknown as SettingLike).label}.</p>;
    }
  }
}
type SettingLike = { label: string };

function SettingCard({ setting, disabled, onChange }: { setting: Setting; disabled: boolean; onChange: (next: Setting) => void }) {
  return (
    <Card data-testid={`setting-${setting.key}`}>
      <CardHeader>
        <CardTitle>{setting.label}</CardTitle>
        <CardDescription>{setting.help}</CardDescription>
      </CardHeader>
      <CardContent>
        <SettingControl setting={setting} disabled={disabled} onChange={onChange} />
      </CardContent>
    </Card>
  );
}

const CLOCK_SOURCES = {
  none: "It has not been set since the board was switched on.",
  stored: "This is from before the board restarted; network time has not arrived yet.",
  browser: "Set from this browser. Network time has not arrived.",
  sntp: "Set from network time.",
} as const;

/** The board's clock: shown, not changed here (the page sets it by loading). */
function ClockCard() {
  const { state } = useBoard();
  const clock = state?.clock;
  if (!clock) return null;
  return (
    <Card data-testid="clock">
      <CardContent className="flex flex-wrap items-center gap-x-6 gap-y-3 pt-4">
        <Clock aria-hidden className="size-5 shrink-0 text-muted-foreground" />
        <div className="min-w-0 flex-1 basis-60 text-sm">
          <div className="font-medium">
            The PC's clock:{" "}
            <span className="font-mono" data-testid="clock-time">
              {clock.source === "none" ? "not set" : formatTime(clock.local)}
            </span>{" "}
            <span className="font-normal text-muted-foreground" data-testid="clock-zone">
              ({utcOffsetText(clock.utc_offset)})
            </span>
          </div>
          <div className="text-muted-foreground" data-testid="clock-source">
            {CLOCK_SOURCES[clock.source] ?? ""} The time zone is this browser's, taken when the page loads. DOS and
            Windows read the clock when they start.
          </div>
        </div>
      </CardContent>
    </Card>
  );
}

export default function SettingsPage() {
  const [data, setData] = useState<Settings | null>(null);
  const [error, setError] = useState<string | null>(null);
  const [working, setWorking] = useState(false);
  /** Only the answer to the newest request is shown; changes on their way keep the poll out. */
  const seq = useRef(0);
  const changing = useRef(0);

  const load = useCallback(async () => {
    if (changing.current) return;
    const mine = ++seq.current;
    try {
      const s = await api.settings();
      if (mine !== seq.current) return;
      setData(s);
      setError(null);
    } catch (e) {
      if (mine === seq.current) setError(e instanceof Error ? e.message : String(e));
    }
  }, []);

  // The on-screen menu changes the same settings: follow it.
  useEffect(() => {
    void load();
    const timer = setInterval(() => {
      if (!document.hidden) void load();
    }, POLL_MS);
    return () => clearInterval(timer);
  }, [load]);

  /** Send a change (or ask for the defaults) and show what the board then says. */
  const send = async (ask: () => Promise<Settings>, done?: string) => {
    const mine = ++seq.current;
    changing.current++;
    try {
      const s = await ask();
      if (mine === seq.current) setData(s);
      if (done) toast("success", done);
    } catch (e) {
      toastError(e);
    } finally {
      changing.current--;
      // What is in force, whatever became of the request (a failed one leaves the
      // value shown above untrue), and of the others that were on their way with it.
      if (changing.current === 0) void load();
    }
  };

  const change = (was: Setting, next: Setting) => {
    if (next.value === was.value) return;
    // shown at once: the answer follows within the second
    setData((d) => d && { ...d, settings: d.settings.map((s) => (s.key === next.key ? next : s)) });
    void send(() => api.setSettings({ [next.key]: next.value }));
  };

  const defaults = async () => {
    setWorking(true);
    await send(() => api.settingsDefaults(), "The settings are back to the defaults");
    setWorking(false);
  };

  if (!data) {
    return <p className="py-10 text-center text-muted-foreground">{error ?? "Asking the board…"}</p>;
  }
  const changed = data.settings.some((s) => s.value !== s.default);

  return (
    <>
      <Card>
        <CardContent className="flex flex-wrap items-center gap-x-6 gap-y-3 pt-4">
          <Monitor aria-hidden className="size-5 shrink-0 text-muted-foreground" />
          <div className="min-w-0 flex-1 basis-60 text-sm">
            <div className="font-medium">A change is in force at once</div>
            <div className="text-muted-foreground">
              The PC keeps running and nothing is reset.{" "}
              {data.picture && (
                <>
                  Now: the PC's picture is{" "}
                  <span className="font-mono text-foreground" data-testid="picture">
                    {data.picture}
                  </span>{" "}
                  on HDMI.
                </>
              )}
            </div>
          </div>
          <Button variant="outline" onClick={defaults} disabled={working || !changed}>
            <RotateCcw /> Back to the defaults
          </Button>
        </CardContent>
      </Card>

      {error && (
        <Alert variant="destructive" data-testid="settings-error">
          <CircleAlert />
          <div>
            <b>{error}.</b> What is shown may not be what is in force.
          </div>
        </Alert>
      )}

      {data.settings.map((s) => (
        <SettingCard key={s.key} setting={s} disabled={working} onChange={(next) => change(s, next)} />
      ))}

      <ClockCard />
    </>
  );
}
