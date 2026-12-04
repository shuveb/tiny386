// Last build step: check dist/ and gzip it into ../main/www/.
//  - dist/ must hold exactly index.html, app.js and app.css
//  - no file may make the browser load anything from another host
//  - the gzipped total must stay under 1 MB
import { readFileSync, readdirSync, statSync, writeFileSync, mkdirSync, rmSync } from "node:fs";
import { fileURLToPath } from "node:url";
import { gzipSync, constants } from "node:zlib";

const DIST = fileURLToPath(new URL("../dist/", import.meta.url));
const OUT = fileURLToPath(new URL("../../main/www/", import.meta.url));
const FILES = ["index.html", "app.js", "app.css"];
const MAX_TOTAL = 1024 * 1024;

// Absolute URLs that may appear as plain strings (never loaded by the browser).
// Keep this narrow: each entry is a test of the URL (and the text before it) and says why it is there.
const WHITELIST = [
  [(url) => url.startsWith("http://www.w3.org/"), "XML namespace URI (SVG, MathML, XLink, XML) in React DOM and inline SVG"],
  [(url) => url.startsWith("https://react.dev/errors/"), "link in React's minified error message"],
  [(url, before) => url === "https://tailwindcss.com" && /MIT License \| $/.test(before), "Tailwind's licence comment"],
];

// What comes right before a URL when the browser would load it.
const LOADING = [
  [/(?:\b|-)(?:src|href|srcset|action|formaction|poster|data|manifest|ping|background)\s*=\s*["'`]?\s*$/i, "attribute"],
  [/url\(\s*["']?\s*$/i, "url()"],
  [/@import\s+["']?\s*$/i, "@import"],
  [/\b(?:fetch|import|importScripts|sendBeacon|Request|Worker|SharedWorker|EventSource|WebSocket|URL|open|register|addModule|assign|replace)\s*\(\s*["'`]\s*$/, "call"],
  [/\.open\(\s*["'`][A-Za-z]+["'`]\s*,\s*["'`]\s*$/, "XMLHttpRequest.open"],
  [/\b(?:from|import)\s*["'`]\s*$/, "import"],
  [/\b(?:src|href|location)\s*=\s*["'`]\s*$/, "assignment"],
  [/\bcontent\s*=\s*["']\s*\d*\s*;\s*url\s*=\s*$/i, "meta refresh"],
];

const errors = [];
const allowed = new Map(); // "file: url" -> {why, count}

function checkUrls(file, text) {
  // Percent-encoded text in data: URIs (the inline favicon) is checked decoded.
  const variants = [text.replace(/%3A/gi, ":").replace(/%2F/gi, "/")];
  for (const t of variants) {
    for (const m of t.matchAll(/(?:https?|wss?|ftp):\/\/[^\s"'`<>)\\]*/gi)) {
      const url = m[0];
      const before = t.slice(Math.max(0, m.index - 80), m.index);
      const context = (before.slice(-50) + url).replace(/\s+/g, " ");
      const load = LOADING.find(([re]) => re.test(before));
      if (load) {
        errors.push(`${file}: external URL loaded by ${load[1]}: …${context}`);
        continue;
      }
      const white = WHITELIST.find(([test]) => test(url, before));
      if (!white) {
        errors.push(`${file}: external URL not in the whitelist: …${context}`);
        continue;
      }
      const k = `${file}: ${url}`;
      const e = allowed.get(k) ?? { why: white[1], count: 0 };
      e.count++;
      allowed.set(k, e);
    }
    // Protocol-relative URLs: //host/...
    for (const m of t.matchAll(/(?:(?:src|href|action)\s*=\s*["']?|url\(\s*["']?|@import\s+["']?)\/\/[^\s"'<>)]*/gi))
      errors.push(`${file}: protocol-relative URL: ${m[0]}`);
  }
}

function checkHtml(text) {
  const refs = [...text.matchAll(/\b(?:src|href)\s*=\s*["']([^"']*)["']/gi)].map((m) => m[1]);
  for (const ref of refs) {
    if (ref === "/app.js" || ref === "/app.css" || ref.startsWith("data:")) continue;
    errors.push(`index.html: refers to "${ref}"; only /app.js, /app.css and data: URIs are served`);
  }
  if (!refs.includes("/app.js")) errors.push("index.html: /app.js is not referenced");
  if (!refs.includes("/app.css")) errors.push("index.html: /app.css is not referenced");
}

let present;
try {
  present = readdirSync(DIST, { recursive: true }).filter((p) => statSync(DIST + p).isFile());
} catch {
  console.error(`pack: ${DIST} not found; run vite build first`);
  process.exit(1);
}
for (const f of present) if (!FILES.includes(f)) errors.push(`dist/${f}: unexpected output file (only ${FILES.join(", ")} are served)`);
for (const f of FILES) if (!present.includes(f)) errors.push(`dist/${f}: missing`);

const packed = [];
if (errors.length === 0) {
  for (const f of FILES) {
    const raw = readFileSync(DIST + f);
    const text = raw.toString("utf8");
    checkUrls(f, text);
    if (/sourceMappingURL/.test(text)) errors.push(`${f}: has a source map reference`);
    if (f === "index.html") checkHtml(text);
    packed.push([f, raw, gzipSync(raw, { level: constants.Z_BEST_COMPRESSION })]);
  }
}

if (allowed.size) {
  console.log("pack: whitelisted URL strings (not loaded by the browser):");
  for (const [k, e] of allowed) console.log(`  ${k}  x${e.count}  [${e.why}]`);
} else {
  console.log("pack: no absolute URLs in the output");
}

const total = packed.reduce((n, [, , gz]) => n + gz.length, 0);
if (packed.length) {
  console.log("pack: sizes");
  for (const [f, raw, gz] of packed)
    console.log(`  ${(f + ".gz").padEnd(14)} ${String(gz.length).padStart(8)} bytes  (${raw.length} raw)`);
  console.log(`  ${"total".padEnd(14)} ${String(total).padStart(8)} bytes  (${(total / 1024).toFixed(1)} KB, limit ${MAX_TOTAL / 1024} KB)`);
  if (total > MAX_TOTAL) errors.push(`gzipped total ${total} bytes is over the ${MAX_TOTAL} byte limit`);
}

if (errors.length) {
  console.error("pack: FAILED");
  for (const e of errors) console.error("  " + e);
  process.exit(1);
}

mkdirSync(OUT, { recursive: true });
for (const f of readdirSync(OUT)) if (f.endsWith(".gz")) rmSync(OUT + f);
for (const [f, , gz] of packed) writeFileSync(`${OUT}${f}.gz`, gz);
console.log(`pack: wrote ${packed.length} files to ${OUT}`);
