import * as React from "react";
import { cn } from "@/lib/utils";

interface ProgressProps extends React.ComponentProps<"div"> {
  /** 0..100 */
  value: number;
  tone?: "primary" | "destructive" | "success";
}

function Progress({ className, value, tone = "primary", ...props }: ProgressProps) {
  const v = Math.max(0, Math.min(100, value || 0));
  return (
    <div
      role="progressbar"
      aria-valuemin={0}
      aria-valuemax={100}
      aria-valuenow={Math.round(v)}
      className={cn("h-2.5 w-full overflow-hidden rounded-sm border bg-muted", className)}
      {...props}
    >
      <div
        className={cn(
          "h-full",
          tone === "destructive" ? "bg-destructive" : tone === "success" ? "bg-success" : "bg-primary",
        )}
        style={{ width: `${v}%` }}
      />
    </div>
  );
}

export { Progress };
