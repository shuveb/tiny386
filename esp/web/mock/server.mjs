// Production preview: the mock API plus the packed files from ../main/www,
// served the way the firmware serves them (gzip-encoded, three URLs only).
//   node mock/server.mjs            (PORT=8086 by default)
import http from "node:http";
import { readFile } from "node:fs/promises";
import { fileURLToPath } from "node:url";
import { handle } from "./api.mjs";

const WWW = fileURLToPath(new URL("../../main/www/", import.meta.url));
const STATIC = {
  "/": ["index.html.gz", "text/html; charset=utf-8"],
  "/index.html": ["index.html.gz", "text/html; charset=utf-8"],
  "/app.js": ["app.js.gz", "application/javascript"],
  "/app.css": ["app.css.gz", "text/css"],
};

const server = http.createServer(async (req, res) => {
  if (await handle(req, res)) return;
  const path = new URL(req.url ?? "/", "http://mock").pathname;
  const entry = STATIC[path];
  if (!entry || (req.method !== "GET" && req.method !== "HEAD")) {
    res.writeHead(404, { "Content-Type": "text/plain" });
    res.end("Not found");
    return;
  }
  try {
    const body = await readFile(WWW + entry[0]);
    res.writeHead(200, {
      "Content-Type": entry[1],
      "Content-Encoding": "gzip",
      "Content-Length": body.length,
      "Cache-Control": "no-cache",
    });
    res.end(req.method === "HEAD" ? undefined : body);
  } catch {
    res.writeHead(500, { "Content-Type": "text/plain" });
    res.end(`${entry[0]} is missing in ${WWW}: run "npm run build" first`);
  }
});

const port = Number(process.env.PORT ?? 8086);
server.listen(port, () => {
  console.log(`tiny386 disk manager preview (mock API): http://localhost:${port}/`);
});
