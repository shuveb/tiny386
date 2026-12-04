import * as React from "react";
import { cn } from "@/lib/utils";

interface RadioGroupProps<T extends string> {
  name: string;
  value: T;
  onValueChange: (value: T) => void;
  options: { value: T; label: React.ReactNode; hint?: React.ReactNode }[];
  disabled?: boolean;
  className?: string;
  "aria-label"?: string;
}

/** Native radio inputs with the shadcn look. */
function RadioGroup<T extends string>({
  name, value, onValueChange, options, disabled, className, ...props
}: RadioGroupProps<T>) {
  return (
    <div role="radiogroup" className={cn("flex flex-col gap-1.5", className)} {...props}>
      {options.map((o) => (
        <label
          key={o.value}
          className={cn(
            "flex cursor-pointer items-start gap-2 rounded-md border px-2.5 py-2",
            value === o.value ? "border-primary bg-accent/60" : "border-input bg-card",
            disabled && "cursor-default opacity-50",
          )}
        >
          <input
            type="radio"
            name={name}
            value={o.value}
            checked={value === o.value}
            disabled={disabled}
            onChange={() => onValueChange(o.value)}
            className="mt-0.5 size-4 accent-(--primary)"
          />
          <span className="min-w-0">
            <span className="block text-sm font-medium leading-5">{o.label}</span>
            {o.hint && <span className="block text-xs text-muted-foreground">{o.hint}</span>}
          </span>
        </label>
      ))}
    </div>
  );
}

export { RadioGroup };
