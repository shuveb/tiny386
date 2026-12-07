// End-to-end check of the packed build against the mock API, in the system's Chrome.
//   npm run build && npm run test:e2e
// SHOTS=<dir> saves screenshots there. CHROME=<path> picks another browser binary.
import { spawn } from "node:child_process";
import { createHash } from "node:crypto";
import { fileURLToPath } from "node:url";
import { linkSync, mkdirSync, mkdtempSync, rmSync, truncateSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { chromium } from "playwright-core";

const PORT = 8087;
const BASE = `http://localhost:${PORT}`;
const SHOTS = process.env.SHOTS;
if (SHOTS) mkdirSync(SHOTS, { recursive: true });

const server = spawn(process.execPath, [fileURLToPath(new URL("../mock/server.mjs", import.meta.url))], {
  env: { ...process.env, PORT: String(PORT) },
  stdio: ["ignore", "pipe", "inherit"],
});
await new Promise((resolve, reject) => {
  server.stdout.once("data", resolve);
  server.once("exit", () => reject(new Error("mock server did not start")));
});

// Files too big to hand to the browser from memory: 65 MB (goes in three parts) and
// 5 GB (a hole, no data: only its size is looked at).
const TMP = mkdtempSync(join(tmpdir(), "tiny386-e2e-"));
const PARTS_SIZE = 65 * 1024 * 1024;
const PARTS_FILE = join(TMP, "parts.img");
// Every 4 bytes hold their own place in the file, so that parts sent out of order, or
// the wrong slice of the file, give another checksum on the mock's side.
const partsData = new Uint32Array(PARTS_SIZE / 4);
for (let i = 0; i < partsData.length; i++) partsData[i] = i;
writeFileSync(PARTS_FILE, partsData);
const PARTS_SHA = createHash("sha256").update(partsData).digest("hex");
// the same bytes under a CD image's name
const PARTS_ISO = join(TMP, "bigdisc.iso");
linkSync(PARTS_FILE, PARTS_ISO);
const HUGE_FILE = join(TMP, "huge.img");
writeFileSync(HUGE_FILE, "");
truncateSync(HUGE_FILE, 5 * 1024 * 1024 * 1024);

const browser = await chromium.launch(
  process.env.CHROME ? { executablePath: process.env.CHROME } : { channel: "chrome" },
);
let failed = false;
const problems = [];
const requests = [];
const formatBodies = [];
let step = "";

async function mock(query) {
  return (await fetch(`${BASE}/mock/set?${query}`)).json();
}
function check(cond, what) {
  if (cond) console.log(`  ok  ${what}`);
  else {
    failed = true;
    console.log(`  FAIL ${what}   [${step}]`);
  }
}
async function shot(page, name) {
  if (SHOTS) await page.screenshot({ path: `${SHOTS}/${name}.png`, fullPage: true });
}

try {
  const ctx = await browser.newContext({ viewport: { width: 1100, height: 800 }, acceptDownloads: true });
  const page = await ctx.newPage();
  page.on("console", (m) => {
    if (m.type() === "error" || m.type() === "warning") problems.push(`[${step}] console ${m.type()}: ${m.text()}`);
  });
  page.on("pageerror", (e) => problems.push(`[${step}] page error: ${e.message}`));
  page.on("request", (r) => {
    requests.push(`${r.method()} ${r.url()}`);
    if (r.url().endsWith("/api/sd/format")) formatBodies.push(r.postData());
  });
  const expect = async (locator, what, timeout = 5000) => {
    try {
      await locator.first().waitFor({ state: "visible", timeout });
      check(true, what);
    } catch {
      check(false, what);
    }
  };
  const gone = async (locator, what, timeout = 5000) => {
    try {
      await locator.first().waitFor({ state: "detached", timeout });
      check(true, what);
    } catch {
      check(false, what);
    }
  };
  /** Wait until fn() is true. */
  const until = async (fn, what, timeout = 5000) => {
    const t0 = Date.now();
    while (!(await fn())) {
      if (Date.now() - t0 > timeout) return check(false, what);
      await page.waitForTimeout(100);
    }
    check(true, what);
  };
  /** A request of the test's own, not through the page: [status, JSON body]. */
  const direct = async (method, path, size) => {
    const res = await fetch(BASE + path, { method, body: size ? new Uint8Array(size) : undefined });
    return [res.status, await res.json()];
  };
  /** The page goes on seeing the state as it is now, whatever happens on the mock. */
  const freeze = async () => {
    const body = await (await fetch(`${BASE}/api/state`)).text();
    await page.route("**/api/state", (r) => r.fulfill({ status: 200, contentType: "application/json", body }));
  };
  const thaw = () => page.unroute("**/api/state");
  const row = (id) => page.getByTestId(`image-${id}`);
  const entry = (name) => page.getByTestId(`entry-${name}`);
  const dialog = () => page.getByRole("dialog");
  const alertDialog = () => page.getByRole("alertdialog");

  // ---- Drives ----------------------------------------------------------------
  step = "drives";
  console.log("Drives");
  await mock("reset=1&jobms=1500");
  await page.goto(BASE + "/");
  await expect(page.getByTestId("drive-a").getByText("freedos.img"), "A: shows freedos.img");
  await expect(page.getByTestId("drive-a").getByText("built-in"), "A: has the built-in badge");
  await expect(page.getByTestId("drive-a").getByText("1.41 MB"), "A: size is human-readable (1.41 MB)");
  await expect(page.getByTestId("drive-b").getByText("empty", { exact: true }), "B: is empty");
  await expect(page.getByTestId("drive-c").getByText("hd.img"), "C: shows hd.img");
  await expect(page.getByTestId("net").getByText("espc386 · 192.168.1.37"), "hostname and IP shown");
  check(requests.some((r) => r === `POST ${BASE}/api/time`), "POST /api/time sent on load");
  const clock = (await mock("")).clock;
  check(Math.abs(new Date(clock).getTime() - Date.now()) < 5000, `mock clock set to browser time (${clock})`);
  const zone = -new Date().getTimezoneOffset();
  const boardClock = (await (await fetch(`${BASE}/api/state`)).json()).clock;
  check(boardClock.source === "browser" && boardClock.utc_offset === zone,
    `the board has the browser's time and UTC offset (${JSON.stringify(boardClock)}, ${zone})`);
  await shot(page, "01-drives");

  await page.getByTestId("drive-b").getByRole("button", { name: "Insert…" }).click();
  await expect(dialog().getByText("DOS622.IMG"), "picker lists DOS622.IMG");
  check((await dialog().getByText("freedos.img").count()) === 0, "picker hides the image that is in A:");
  check((await dialog().getByText("GAMES.IMG").count()) === 0, "floppy picker hides hard disk images");
  await shot(page, "02-picker");
  await expect(dialog().getByText("SD floppy · BOOT"), "picker says which folder an image is in");
  await dialog().getByText("DOS622.IMG").click();
  await expect(page.getByTestId("drive-b").getByText("DOS622.IMG"), "B: now holds DOS622.IMG (no confirmation for a floppy)");
  await page.getByTestId("drive-b").getByRole("button", { name: "Eject" }).click();
  await expect(page.getByTestId("drive-b").getByText("empty", { exact: true }), "B: ejected");

  let resets = (await mock("")).resets;
  await page.getByTestId("drive-d").getByRole("button", { name: "Attach…" }).click();
  await dialog().getByText("GAMES.IMG").click();
  await expect(alertDialog().getByText("This resets the emulated PC."), "D: change asks, saying it resets the PC");
  await shot(page, "03-confirm-reset");
  await alertDialog().getByRole("button", { name: "Cancel" }).click();
  await page.waitForTimeout(300);
  check((await mock("")).resets === resets, "cancel changes nothing");
  await page.getByTestId("drive-d").getByRole("button", { name: "Attach…" }).click();
  await dialog().getByText("GAMES.IMG").click();
  await alertDialog().getByRole("button", { name: "Attach and reset" }).click();
  await expect(page.getByTestId("drive-d").getByText("GAMES.IMG"), "D: now holds GAMES.IMG");
  check((await mock("")).resets === resets + 1, "the mock PC was reset once");

  await page.getByRole("button", { name: "Reset PC" }).click();
  await alertDialog().getByRole("button", { name: "Reset PC" }).click();
  await expect(page.getByText("The PC was reset"), "Reset PC confirmed and done");
  check((await mock("")).resets === resets + 2, "reset reached the mock");

  await page.getByRole("button", { name: "Back to ini defaults" }).click();
  await expect(alertDialog().getByText("This resets the emulated PC."), "defaults asks, saying it resets the PC");
  await alertDialog().getByRole("button", { name: "Use defaults and reset" }).click();
  await expect(page.getByTestId("drive-d").getByText("empty", { exact: true }), "defaults: D: is empty again");

  // Changes made elsewhere are followed.
  await mock("paused=1");
  await expect(page.getByTestId("paused").getByText("The on-screen menu is open on the board; the PC is paused."), "paused banner follows the board");
  await shot(page, "04-paused");
  await mock("paused=0");
  await gone(page.getByTestId("paused"), "paused banner goes away");

  // Error text of the server reaches the user.
  await mock("busy=floppy/UTILS.IMG");
  await page.getByTestId("drive-b").getByRole("button", { name: "Insert…" }).click();
  await expect(dialog().getByText("DOS622.IMG"), "picker open again");
  await gone(dialog().getByText("UTILS.IMG"), "picker hides a busy image");
  await page.keyboard.press("Escape");
  const r = await page.evaluate(async () => {
    const res = await fetch("/api/drive/b", { method: "PUT", body: JSON.stringify({ image: "floppy/UTILS.IMG" }) });
    return [res.status, (await res.json()).error];
  });
  check(r[0] === 409 && /busy/.test(r[1]), `mock answers 409 for a busy image (${r[1]})`);
  await mock("idle=floppy/UTILS.IMG");

  // ---- Images ----------------------------------------------------------------
  step = "images";
  console.log("Images");
  /** The Floppy, Hard disk or Built-in list. */
  const goTop = (id) => page.getByTestId(`top-${id}`).click();
  const folderRow = (id) => page.getByTestId(`folder-${id}`);
  const queue = () => dialog().getByTestId("image-queue");
  const nameInput = (i = 0) => queue().locator("input").nth(i);
  const kindSelect = (i = 0) => queue().locator("select").nth(i);
  /** Choose files with "Upload images": the dialog opens with them. */
  const chooseImages = (files) => page.getByTestId("image-input").setInputFiles(files);
  const img = (name, size, fill = 1) => ({ name, mimeType: "application/octet-stream", buffer: Buffer.alloc(size, fill) });
  const uploadButton = () => dialog().getByRole("button", { name: /^(Upload|Try again)$/ });
  /** The dialog's own button at the bottom: Cancel while it works, else Close. */
  const closeDialog = () => dialog().getByRole("button", { name: /^(Close|Cancel)$/ }).first().click();
  const boardState = async () => (await fetch(`${BASE}/api/state`)).json();
  const hasImage = async (id) => (await boardState()).images.some((im) => im.id === id);

  await page.getByRole("link", { name: "Images", exact: true }).click();
  await expect(row("floppy/DOS622.IMG").getByText("1.41 MB"), "the page opens on the floppy images");
  await expect(page.getByTestId("top-hdd").getByText("4", { exact: true }), "the Hard disk tab counts its images, those in folders too");
  await goTop("builtin");
  check(page.url().endsWith("#/images/builtin"), "the list shown is in the URL hash");
  await expect(row("builtin/FREEDOS.IMG").getByText("in A:", { exact: true }).last(), "freedos.img has the in-use badge with the drive letter");
  check(await row("builtin/FREEDOS.IMG").getByRole("button", { name: /Delete/ }).isDisabled(), "built-in image cannot be deleted");
  check(await row("builtin/FREEDOS.IMG").getByRole("button", { name: /Download/ }).isDisabled(), "an image in a drive is not offered for download");
  check((await page.getByRole("checkbox").count()) === 0, "built-in images cannot be selected");
  check(await page.getByRole("button", { name: "New folder" }).isDisabled(), "no folders among the built-in images");
  await goTop("hdd");
  await expect(row("hdd/GAMES.IMG").getByText("504 MB"), "GAMES.IMG is 504 MB");
  await expect(folderRow("hdd/WIN").getByText("1 image"), "a folder is listed with the number of images in it");
  await expect(page.getByTestId("sd-space").getByText("free of"), "SD free/total shown");
  await expect(page.getByTestId("sd-fs").getByText("exFAT"), "the card's file system is shown (exFAT)");
  check((await page.getByTestId("sd-fs-note").count()) === 0, "no note about exFAT on an exFAT card");
  await page.getByTestId("what-fits").getByText("What fits").click();
  await expect(page.getByTestId("what-fits").getByText(/Disks of 4 GB to 32 GB get one FAT32 partition\. Needs FreeDOS, MS-DOS 7\.1 or Windows 95 OSR2 \(95B\)/), "What fits: opens and lists the limits");
  await expect(page.getByTestId("what-fits").getByText(/Disks up to 504 MB get one FAT16 partition\. Every DOS reads it/), "What fits: FAT16 up to 504 MB is read by every DOS");
  await expect(page.getByTestId("what-fits").getByText(/Disks of 1 GB and 2 GB get one FAT16 partition too\. Needs a DOS that uses LBA: FreeDOS, or MS-DOS 7 \/ Windows 95 and later/), "What fits: FAT16 of 1 GB and 2 GB needs a DOS that uses LBA");
  const maxImage = (await boardState()).sd.max_image;
  check(maxImage === 137438952960, `exFAT card: sd.max_image is 2^28 - 1 sectors (${maxImage})`);
  await shot(page, "05b-what-fits");
  await page.getByTestId("what-fits").getByText("What fits").click();
  check((await row("hdd/WORK.IMG").getByRole("link", { name: /Download/ }).count()) === 1, "an idle image has its download link");
  await shot(page, "05-images");

  // Upload: name proposal, kind from the size, progress.
  await goTop("floppy");
  await mock("slow=1");
  await chooseImages(img("my disk (v2).image", 1474560, 7));
  const proposed = await nameInput().inputValue();
  check(proposed === "MYDISK(V.IMG", `8.3 name proposed, ending in .IMG: ${proposed}`);
  check((await kindSelect().inputValue()) === "floppy", "1.44 MB file is taken for a floppy");
  await expect(dialog().getByText(/a standard floppy size up to 3\.84 MB/), "the dialog says what a floppy image is");
  await nameInput().fill("bad name.img");
  await expect(dialog().getByText(/Allowed: A-Z/), "invalid name is reported");
  check(await uploadButton().isDisabled(), "upload disabled while the name is invalid");
  await nameInput().fill("TEST.IMA");
  await expect(dialog().getByText("Image names end in .IMG"), "another extension is refused");
  check(await uploadButton().isDisabled(), "upload disabled for a name not ending in .IMG");
  await nameInput().fill("test");
  await expect(dialog().getByText("Stored as TEST.IMG"), "default extension .IMG is added");
  await uploadButton().click();
  await expect(page.getByTestId("upload-progress"), "upload progress bar shown");
  await shot(page, "06-uploading");
  await expect(row("floppy/TEST.IMG").getByText("1.41 MB"), "uploaded image is in the table with its size", 15000);
  await gone(dialog(), "upload dialog closed");
  await mock("slow=0");

  // The same name again: said in the list, and asked before sending.
  await chooseImages(img("test.img", 737280));
  await expect(dialog().getByText(/Replaces the image that is there \(1\.41 MB\)/), "existing name: the list says it is replaced");
  await uploadButton().click();
  await expect(alertDialog().getByText(/already exists/), "existing name: asks to replace");
  await alertDialog().getByRole("button", { name: "Replace" }).click();
  await expect(row("floppy/TEST.IMG").getByText("720 KB"), "replaced: the size is now 720 KB");
  check(requests.some((q) => q === `PUT ${BASE}/api/images/floppy/TEST.IMG?overwrite=1`), "the upload used ?overwrite=1");

  // 409 with code "exists" from the server, which the page could not foresee (it
  // sees an old state) -> ask -> ?overwrite=1.
  await chooseImages(img("race.img", 737280));
  await freeze();
  const made = await direct("PUT", "/api/images/floppy/RACE.IMG", 737280);
  check(made[0] === 200, "RACE.IMG put on the card behind the page's back");
  const again = await direct("PUT", "/api/images/floppy/RACE.IMG", 737280);
  check(again[0] === 409 && again[1].code === "exists", `mock answers 409 with code "exists" for a name that exists (${JSON.stringify(again[1])})`);
  const before409 = requests.length;
  await uploadButton().click();
  await expect(alertDialog().getByText(/The board says: The name is already taken/), '409 with code "exists": asks to replace, with the board\'s text');
  await alertDialog().getByRole("button", { name: "Replace" }).click();
  await gone(dialog(), "409 path: upload finished after Replace");
  check(requests.slice(before409).some((q) => q.endsWith("/api/images/floppy/RACE.IMG?overwrite=1")), "409 path used ?overwrite=1");
  await thaw();

  // A 409 without a code (here: busy, another upload is arriving) is not a question
  // of replacing: the board's text is shown.
  await mock("slow=1");
  const other = direct("PUT", "/api/images/floppy/OTHER.IMG", 1474560);
  await until(async () => (await mock("")).receiving === "floppy/OTHER.IMG", "another client's upload is arriving");
  await chooseImages(img("nocode.img", 163840));
  await uploadButton().click();
  await expect(dialog().getByTestId("upload-error").getByText("The image is busy"), "409 without a code: the board's text is shown");
  check((await alertDialog().count()) === 0, "409 without a code: no question about replacing");
  check(!requests.some((q) => q.includes("/api/images/floppy/NOCODE.IMG?overwrite=1")), "409 without a code: nothing sent with ?overwrite=1");
  await expect(dialog().getByRole("button", { name: "Try again" }), "a failed upload can be tried again");
  await closeDialog();
  await mock("slow=0");
  check((await other)[0] === 200, "the other client's upload finished");

  // Server-side 400 (not a floppy size) is shown with the server's text.
  await chooseImages(img("odd.img", 100000));
  await expect(dialog().getByText(/not a usual floppy size/), "odd size hint for a floppy");
  await uploadButton().click();
  await expect(dialog().getByText("100000 bytes is not a standard floppy size"), "400 from the server is shown");
  await closeDialog();

  // A hard disk image that is not whole sectors is refused before it is sent.
  await chooseImages(img("ragged.img", 3 * 1024 * 1024 + 7));
  await expect(dialog().getByTestId("upload-problem").getByText(/not a whole number of 512-byte sectors/), "ragged hard disk image: size problem shown");
  check(await uploadButton().isDisabled(), "upload disabled for a ragged hard disk image");
  await closeDialog();

  // The largest floppy size, 3.84 MB, is taken for a floppy.
  await chooseImages(img("big384.img", 3932160));
  check((await kindSelect().inputValue()) === "floppy", "3.84 MB file is taken for a floppy");
  check((await dialog().getByText(/not a usual floppy size/).count()) === 0, "3.84 MB is a floppy size");
  await uploadButton().click();
  await expect(row("floppy/BIG384.IMG").getByText("3.75 MB"), "the mock takes a 3.84 MB floppy image");

  // 3 MB file is taken for a hard disk; 507 when the card is full.
  // (not called .bin: that would be a CD image)
  await chooseImages(img("big.dsk", 3 * 1024 * 1024));
  check((await kindSelect().inputValue()) === "hdd", "3 MB file is taken for a hard disk");
  check((await nameInput().inputValue()) === "BIG.IMG", "the proposed name ends in .IMG (BIG.IMG)");
  await expect(queue().getByText("3 MB → Hard disk"), "a hard disk image chosen among the floppies goes to the hard disks");
  await mock("free=1000");
  await expect(dialog().getByText(/The card has only 1000 B free/), "too little room is said before sending");
  await uploadButton().click();
  await expect(dialog().getByText("Not enough space on the SD card"), "507 from the server is shown");
  await mock("free=");
  await closeDialog();

  // A file over 64 MB goes in parts of 32 MB, one progress bar over all of them.
  await goTop("hdd");
  await expect(row("hdd/GAMES.IMG"), "the hard disk images are shown");
  const partPuts = (name) => requests.filter((q) => q.startsWith(`PUT ${BASE}/api/images/hdd/${name}?offset=`));
  const dropped = () => requests.filter((q) => q === `DELETE ${BASE}/api/upload`).length;
  await chooseImages(PARTS_FILE);
  check((await kindSelect().inputValue()) === "hdd", "65 MB file is taken for a hard disk");
  await expect(dialog().getByTestId("hd-limit").getByText("hard disk images go up to 128 GB on this card"), "upload: largest hard disk image on this card (128 GB on exFAT)");
  await uploadButton().click();
  await expect(row("hdd/PARTS.IMG").getByText("65 MB"), "65 MB image uploaded in parts is in the table", 30000);
  await gone(dialog(), "upload in parts: dialog closed");
  let pp = partPuts("PARTS.IMG").map((q) => q.split("?")[1]);
  check(
    pp.join() === [0, 32, 64].map((mb) => `offset=${mb * 1024 * 1024}&total=${PARTS_SIZE}`).join(),
    `three PUTs with offset and total (${pp.join(" ")})`,
  );
  check(!requests.some((q) => q === `PUT ${BASE}/api/images/hdd/PARTS.IMG`), "no request carried the whole file");
  check(dropped() === 0, "a finished upload sends no DELETE /api/upload");
  let last = (await mock("")).last;
  check((await mock("")).upload === null, "the mock has no upload in progress left");
  check(last?.id === "hdd/PARTS.IMG" && last.size === PARTS_SIZE, `the mock got the whole image (${last?.size} bytes)`);
  check(last?.sha256 === PARTS_SHA, "the bytes of the three parts arrived in the file's order (SHA-256)");

  // Replacing in parts: overwrite=1 goes on every part.
  await chooseImages(PARTS_FILE);
  await uploadButton().click();
  await alertDialog().getByRole("button", { name: "Replace" }).click();
  await gone(dialog(), "replace in parts: finished", 30000);
  pp = partPuts("PARTS.IMG").slice(3);
  check(pp.length === 3 && pp.every((q) => q.endsWith("&overwrite=1")), "replace in parts: overwrite=1 on all three parts");

  last = (await mock("")).last;
  check(last?.sha256 === PARTS_SHA, "replace in parts: the same bytes in order");

  // Cancel during the first part: the board drops it when the connection breaks, and
  // is not sent DELETE /api/upload (no part of this upload was accepted).
  await mock("slow=1");
  await chooseImages(PARTS_FILE);
  await nameInput().fill("CANCEL");
  await uploadButton().click();
  await expect(page.getByTestId("upload-progress"), "upload in parts: progress shown");
  await until(async () => (await mock("")).receiving === "hdd/CANCEL.IMG", "the mock is receiving the first part");
  await closeDialog();
  await gone(dialog(), "cancelled in the first part: dialog closed");
  await until(async () => (await mock("")).receiving === null, "cancelled in the first part: the mock saw the connection break");
  await page.waitForTimeout(500);
  check(dropped() === 0, "cancelled in the first part: no DELETE /api/upload");
  check((await mock("")).upload === null, "cancelled in the first part: the mock has no upload in progress");
  check(partPuts("CANCEL.IMG").length === 1, "cancelled in the first part: no further part was sent");

  // Cancel during the second part: the board took the first, and is told to drop it.
  await chooseImages(PARTS_FILE);
  await nameInput().fill("CANCEL2");
  await uploadButton().click();
  await until(() => partPuts("CANCEL2.IMG").length === 2, "the second part is on its way", 60000);
  await closeDialog();
  await gone(dialog(), "cancelled in the second part: dialog closed");
  await until(() => dropped() === 1, "cancelled in the second part: DELETE /api/upload sent");
  await until(async () => (await mock("")).upload === null, "cancelled: the mock dropped the upload");
  check(partPuts("CANCEL2.IMG").length === 2, "cancelled: no further part was sent");
  check((await row("hdd/CANCEL2.IMG").count()) === 0, "cancelled: no image appeared");
  await mock("slow=0");

  // A later part fails on the board (500): the error is shown, DELETE /api/upload sent.
  await mock("partfail=2");
  await chooseImages(PARTS_FILE);
  await nameInput().fill("FAIL2");
  await uploadButton().click();
  await expect(dialog().getByText("Read or write error"), "second part fails: the board's 500 text is shown", 30000);
  await until(() => dropped() === 2, "second part fails: DELETE /api/upload sent");
  check(partPuts("FAIL2.IMG").length === 2, "second part fails: the third part was not sent");
  check((await mock("")).upload === null, "second part fails: the mock dropped the upload");
  await closeDialog();
  await mock("partfail=0");

  // The first part is refused (the name exists, which the page did not know) while
  // another client's upload in parts is in progress: that one is not ours to drop.
  await chooseImages(PARTS_FILE);
  await nameInput().fill("TAKEN");
  await freeze();
  await direct("PUT", "/api/images/hdd/TAKEN.IMG", 2064384);
  const theirs = await direct("PUT", "/api/images/hdd/THEIRS.IMG?offset=0&total=4128768", 2064384);
  check(theirs[0] === 200 && theirs[1].received === 2064384, "another client's upload in parts is in progress");
  await uploadButton().click();
  await expect(alertDialog().getByText(/The board says: The name is already taken/), 'first part refused with code "exists": asks to replace');
  check(partPuts("TAKEN.IMG").length === 1, "first part refused: one part was sent");
  check(dropped() === 2, "first part refused: no DELETE /api/upload");
  check((await mock("")).upload?.id === "hdd/THEIRS.IMG", "first part refused: the other client's upload is still in progress");
  await alertDialog().getByRole("button", { name: "Cancel" }).click();
  await closeDialog();
  await thaw();

  // The mock's rules for parts, as the board's (web.c).
  const stray = await direct("PUT", "/api/images/hdd/STRAY.IMG?offset=512&total=2064384", 512);
  check(stray[0] === 409 && !stray[1].code, `mock answers 409, without a code, for a part that continues no upload (${stray[1].error})`);
  check((await mock("")).upload?.received === 2064384, "a refused part leaves the upload in progress as it was");
  const noTotal = await direct("PUT", "/api/images/hdd/STRAY.IMG?offset=0", 2064384);
  const noOffset = await direct("PUT", "/api/images/hdd/STRAY.IMG?total=2064384", 2064384);
  check(
    noTotal[0] === 400 && noOffset[0] === 400 && noTotal[1].error === "An upload in parts needs offset and total",
    `mock answers 400 for offset without total and total without offset (${noTotal[1].error})`,
  );
  check((await mock("")).upload?.id === "hdd/THEIRS.IMG", "a part refused with 400 leaves the upload too");
  await mock("partfail=2");
  const failedPart = await direct("PUT", "/api/images/hdd/THEIRS.IMG?offset=2064384&total=4128768", 2064384);
  await mock("partfail=0");
  check(failedPart[0] === 500 && (await mock("")).upload === null, "a part that was accepted and then failed drops the upload");
  await direct("PUT", "/api/images/hdd/THEIRS.IMG?offset=0&total=4128768", 2064384);
  check((await mock("")).upload?.id === "hdd/THEIRS.IMG", "an upload in parts is in progress again");
  const whole = await direct("PUT", "/api/images/floppy/WHOLE.IMG", 163840);
  check(whole[0] === 200 && (await mock("")).upload === null, "a whole upload drops an unfinished upload in parts");

  // ---- Folders ---------------------------------------------------------------
  step = "folders";
  console.log("Folders");
  const moves = () => requests.filter((q) => q === `POST ${BASE}/api/move`).length;
  const box = (name) => page.getByRole("checkbox", { name: `Select ${name}`, exact: true });
  await folderRow("hdd/WIN").getByRole("link").click();
  await expect(row("hdd/WIN/WIN95.IMG").getByText("256 MB"), "entered the folder: its image is listed");
  check(page.url().endsWith("#/images/hdd/WIN"), "the folder is in the URL hash");
  await expect(folderRow("hdd/WIN/OLD").getByText("empty"), "a folder in the folder, empty");
  await expect(page.getByRole("navigation", { name: "Folder" }).getByText("WIN"), "breadcrumb shows the folder");

  // New folder.
  await page.getByRole("button", { name: "New folder" }).click();
  await dialog().locator("#name-field").fill("my.dir");
  await expect(dialog().getByText("Folder names have no dot"), "new folder: a dot is refused");
  await dialog().locator("#name-field").fill("old");
  await expect(dialog().getByText("OLD already exists"), "new folder: a name that is taken is refused");
  await dialog().locator("#name-field").fill("tools");
  await dialog().getByRole("button", { name: "Make folder" }).click();
  await expect(folderRow("hdd/WIN/TOOLS"), "new folder is listed");

  // Several images at once: each to the place of its kind.
  await mock("slow=1");
  await chooseImages([img("a.img", 2064384), img("b.img", 2064384, 2), img("c.img", 163840, 3)]);
  await expect(dialog().getByText("Upload 3 disk images"), "three files chosen at once");
  const kinds = await queue().locator("select").evaluateAll((els) => els.map((e) => e.value));
  check(kinds.join() === "hdd,hdd,floppy", `kinds proposed from the sizes (${kinds.join(" ")})`);
  await expect(queue().getByText("1.97 MB → Hard disk / WIN").first(), "hard disk images go into the folder shown");
  await expect(queue().getByText("160 KB → Floppy"), "the floppy image goes to the floppies");
  await nameInput(1).fill("A");
  await expect(dialog().getByText("The same name is used twice").first(), "the same name twice in the list is refused");
  await nameInput(1).fill("B");
  await shot(page, "06e-upload-many");
  await uploadButton().click();
  await expect(page.getByTestId("upload-progress"), "many: progress shown");
  await expect(row("hdd/WIN/B.IMG"), "many: the images are in the folder", 20000);
  await expect(row("hdd/WIN/A.IMG"), "many: both of them");
  await gone(dialog(), "many: dialog closed when all are in");
  await expect(page.getByText("3 images uploaded"), "many: the number uploaded is said");
  check(await hasImage("floppy/C.IMG"), "many: the floppy image is among the floppies");
  await mock("slow=0");

  // Three files, the second refused by the board: the third still goes, the dialog stays.
  await chooseImages([img("q1.img", 2064384), img("q2.img", 100000), img("q3.img", 2064384)]);
  await kindSelect(1).selectOption("floppy");
  await uploadButton().click();
  await expect(dialog().getByText("100000 bytes is not a standard floppy size"), "three files, one refused: its error is shown");
  await expect(row("hdd/WIN/Q3.IMG"), "the file after the refused one was still uploaded");
  check((await dialog().count()) === 1, "the dialog stays open with the failure");
  check(!requests.some((q) => q.includes("/Q2.IMG?overwrite=1")), "nothing was sent with ?overwrite=1");
  await closeDialog();
  for (const n of ["Q1", "Q3"]) await page.evaluate((id) => fetch(`/api/images/${id}`, { method: "DELETE" }), `hdd/WIN/${n}.IMG`);
  await gone(row("hdd/WIN/Q3.IMG"), "the two test images are deleted again");

  // An image in a folder is browsed like any other; the address survives a reload.
  await row("hdd/WIN/WIN95.IMG").getByRole("link", { name: /Browse/ }).click();
  await entry("WINDOWS").getByRole("link").click();
  await expect(entry("WIN.COM"), "browse: a folder inside an image that is in a folder");
  check(page.url().endsWith("#/browse/hdd/WIN/WIN95.IMG/WINDOWS"), `the address names image and folder (${page.url().split("#")[1]})`);
  await page.reload();
  await expect(entry("WIN.COM"), "and is read back from the address after a reload");
  await page.goto(BASE + "/#/images/hdd/WIN");
  await expect(row("hdd/WIN/WIN95.IMG"), "back in the folder of images");

  // By drag and drop.
  const imgDrop = await page.evaluateHandle(() => {
    const d = new DataTransfer();
    d.items.add(new File([new Uint8Array(2064384)], "dropped.img"));
    d.items.add(new File([new Uint8Array(2064384)], "dropped2.img"));
    return d;
  });
  await page.getByTestId("image-dropzone").dispatchEvent("dragover", { dataTransfer: imgDrop });
  await expect(page.getByText("Drop to upload"), "drop zone reacts to dragged files");
  await page.getByTestId("image-dropzone").dispatchEvent("drop", { dataTransfer: imgDrop });
  await expect(dialog().getByText("Upload 2 disk images"), "dropped files open the upload dialog");
  await closeDialog();

  // Select two, move them into a folder.
  await box("A.IMG").check();
  await box("B.IMG").check();
  await expect(page.getByTestId("selection").getByText("2 selected"), "two images selected");
  await page.getByTestId("selection").getByRole("button", { name: "Move to…" }).click();
  await expect(dialog().getByTestId("move-target").getByText("Hard disk / WIN"), "move: starts where the images are");
  check(await dialog().getByRole("button", { name: "Move here" }).isDisabled(), "move: the folder they are in is no target");
  await dialog().getByTestId("move-picker").getByRole("button", { name: "TOOLS" }).click();
  await expect(dialog().getByTestId("move-target").getByText("Hard disk / WIN / TOOLS"), "move: walked into TOOLS");
  await shot(page, "06f-move");
  const movesBefore = moves();
  await dialog().getByRole("button", { name: "Move here" }).click();
  await gone(row("hdd/WIN/A.IMG"), "moved images left the folder");
  check(moves() === movesBefore + 2, "two POST /api/move");
  await expect(folderRow("hdd/WIN/TOOLS").getByText("2 images"), "the folder now counts two images");
  check((await page.getByTestId("selection").count()) === 0, "the selection is cleared after the move");
  await folderRow("hdd/WIN/TOOLS").getByRole("link").click();
  await expect(row("hdd/WIN/TOOLS/A.IMG"), "the moved images are in TOOLS");

  // Rename an image, then its folder.
  await row("hdd/WIN/TOOLS/A.IMG").getByRole("button", { name: "Rename A.IMG" }).click();
  check((await dialog().locator("#name-field").inputValue()) === "A.IMG", "rename: starts with the name it has");
  await dialog().locator("#name-field").fill("B.IMG");
  await expect(dialog().getByText("B.IMG already exists"), "rename: a name that is taken is refused");
  await dialog().locator("#name-field").fill("first");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(row("hdd/WIN/TOOLS/FIRST.IMG"), "renamed image is listed (.IMG added)");
  await page.getByRole("navigation", { name: "Folder" }).getByRole("link", { name: "WIN" }).click();
  await folderRow("hdd/WIN/TOOLS").getByRole("button", { name: "Rename TOOLS" }).click();
  await dialog().locator("#name-field").fill("util");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(folderRow("hdd/WIN/UTIL").getByText("2 images"), "renamed folder keeps its images");
  check(await hasImage("hdd/WIN/UTIL/FIRST.IMG"), "the images' ids follow the folder");

  // An image in a folder goes into a drive; the folders above it are then held.
  const nested = await page.evaluate(async () => {
    const res = await fetch("/api/drive/d", { method: "PUT", body: JSON.stringify({ image: "hdd/WIN/UTIL/FIRST.IMG" }) });
    return res.status;
  });
  check(nested === 200, "an image in a folder can be put in a drive");
  await until(async () => await box("UTIL").isDisabled(), "a folder with an image in a drive cannot be selected");
  check(await folderRow("hdd/WIN/UTIL").getByRole("button", { name: "Delete UTIL" }).isDisabled(), "nor deleted");
  const heldMove = await page.evaluate(async () => {
    const res = await fetch("/api/move", { method: "POST", body: JSON.stringify({ from: "hdd/WIN", to: "hdd/WINDOWS" }) });
    return [res.status, (await res.json()).error];
  });
  check(heldMove[0] === 409, `mock answers 409 for moving a folder above an image in a drive (${heldMove[1]})`);
  await page.getByRole("link", { name: "Drives", exact: true }).click();
  await expect(page.getByTestId("drive-d").getByText("SD hard disk · WIN/UTIL"), "the drive card says which folder the image is in");
  await page.evaluate(() => fetch("/api/drive/d", { method: "PUT", body: JSON.stringify({ image: null }) }));
  await page.goto(BASE + "/#/images/hdd/WIN");
  await until(async () => (await box("UTIL").count()) === 1 && !(await box("UTIL").isDisabled()), "detached: the folder can be selected again");

  // The API's refusals.
  const api = (method, path, body) =>
    page.evaluate(
      async ([m, p, b]) => {
        const res = await fetch(p, { method: m, body: b ? JSON.stringify(b) : undefined });
        const j = await res.json();
        return [res.status, j.error ?? "", j.code ?? ""];
      },
      [method, path, body],
    );
  let a = await api("POST", "/api/move", { from: "hdd/WIN/WIN95.IMG", to: "floppy/WIN95.IMG" });
  check(a[0] === 400, `a hard disk image does not move to the floppies (${a[1]})`);
  a = await api("POST", "/api/move", { from: "hdd/WIN", to: "hdd/WIN/UTIL/WIN" });
  check(a[0] === 400, "a folder does not move into itself");
  a = await api("POST", "/api/move", { from: "hdd/WIN/WIN95.IMG", to: "hdd/GAMES.IMG" });
  check(a[0] === 409 && a[2] === "exists", "a move onto an image that is there: 409 with code exists");
  a = await api("POST", "/api/move", { from: "builtin/HD.IMG", to: "hdd/HD.IMG" });
  check(a[0] === 400, "built-in images do not move");
  a = await api("POST", "/api/folders", { path: "hdd/A/B" });
  check(a[0] === 404, "a folder in a folder that is not there: 404");
  a = await api("POST", "/api/folders", { path: "hdd/lower" });
  check(a[0] === 400, "a folder name in lower case: 400");
  a = await api("POST", "/api/folders", { path: "hdd/WIN/UTIL/A" });
  const deep = [a[0], (await api("POST", "/api/folders", { path: "hdd/WIN/UTIL/A/B" }))[0], (await api("POST", "/api/folders", { path: "hdd/WIN/UTIL/A/B/C" }))[0]];
  check(deep.join() === "200,200,400", `folders go four deep and no deeper (${deep.join(" ")})`);
  a = await api("POST", "/api/move", { from: "hdd/WIN/UTIL", to: "hdd/WIN/OLD/UTIL" });
  check(a[0] === 400, `a move that would put folders five deep is refused (${a[1]})`);
  a = await api("DELETE", "/api/folders/hdd/WIN");
  check(a[0] === 409, "a folder that is not empty is not deleted without recursive=1");
  a = await api("POST", "/api/images", { name: "X.IMG", size_mb: 32, kind: "empty", folder: "hdd/NOPE" });
  check(a[0] === 404, "create in a folder that is not there: 404");
  a = await api("PUT", "/api/images/hdd/NOPE/X.IMG");
  check(a[0] === 404 || a[0] === 400, "upload into a folder that is not there is refused");

  // Create a hard disk in the folder shown.
  await page.getByRole("button", { name: "Create hard disk" }).click();
  await expect(dialog().getByText(/stored on the SD card in Hard disk \/ WIN\./), "create: says the folder it goes into");
  await dialog().locator("#new-name").fill("inwin");
  await dialog().locator("#new-size").selectOption("32");
  await dialog().getByRole("button", { name: "Create", exact: true }).click();
  await expect(dialog().getByTestId("job").getByText("Created"), "create in a folder: job finished", 15000);
  await dialog().getByRole("button", { name: "Close" }).first().click();
  await expect(row("hdd/WIN/INWIN.IMG").getByText("32 MB"), "the new disk is in the folder");

  // Select everything in the folder and delete it.
  await page.getByRole("checkbox", { name: "Select all" }).check();
  await expect(page.getByTestId("selection").getByText("4 selected"), "select all: two folders and two images");
  await page.getByTestId("selection").getByRole("button", { name: "Delete" }).click();
  await expect(alertDialog().getByText("Delete 2 images and 2 folders?"), "delete selected: says what goes");
  await expect(alertDialog().getByText(/with the 2 images and 2 folders in the folders/), "delete selected: and what is in the folders");
  await shot(page, "06g-delete-many");
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await expect(page.getByTestId("no-images").getByText("This folder is empty."), "everything selected was deleted");
  check(requests.some((q) => q === `DELETE ${BASE}/api/folders/hdd/WIN/UTIL?recursive=1`), "folders deleted with ?recursive=1");
  check(!(await hasImage("hdd/WIN/UTIL/FIRST.IMG")), "the images in the deleted folders are gone");

  // A folder the page takes for empty and which is not (an image arrived since the
  // page last looked): asked for without recursive, so the board refuses and nothing goes.
  await goTop("hdd");
  await expect(folderRow("hdd/WIN").getByText("empty"), "the folder is shown as empty");
  await freeze();
  check((await direct("PUT", "/api/images/hdd/WIN/LATE.IMG", 2064384))[0] === 200, "an image arrives in it behind the page's back");
  await folderRow("hdd/WIN").getByRole("button", { name: "Delete WIN" }).click();
  await expect(alertDialog().getByText("The empty folder is deleted from the SD card."), "delete an empty folder: asks first");
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await expect(page.locator('[data-toast="error"]').getByText("The folder is not empty"), "not empty after all: the board's refusal is shown");
  check(requests.some((q) => q === `DELETE ${BASE}/api/folders/hdd/WIN`), "a folder shown as empty is deleted without ?recursive=1");
  check(await hasImage("hdd/WIN/LATE.IMG"), "the image the page did not know of is still there");
  await thaw();
  await expect(folderRow("hdd/WIN").getByText("1 image"), "the page now shows what is in the folder");

  // Several things, one of which the board refuses: what went is said, and what did not.
  await freeze();
  await mock("busy=hdd/WORK.IMG");
  await box("WORK.IMG").check();
  await box("WIN31.IMG").check();
  await page.getByTestId("selection").getByRole("button", { name: "Move to…" }).click();
  await dialog().getByTestId("move-picker").getByRole("button", { name: "WIN" }).click();
  await dialog().getByRole("button", { name: "Move here" }).click();
  await expect(dialog().getByText("WORK.IMG: The image is busy"), "move of two, one refused: the dialog stays and names it");
  await expect(page.locator('[data-toast="success"]').getByText("1 item moved to Hard disk / WIN"), "and says what was moved");
  check(await hasImage("hdd/WIN/WIN31.IMG") && await hasImage("hdd/WORK.IMG"), "one moved, the refused one is where it was");
  await dialog().getByRole("button", { name: "Close" }).first().click();
  await mock("idle=hdd/WORK.IMG");
  await thaw();
  await expect(row("hdd/WORK.IMG"), "the list is as the board has it");

  // A folder with a file in it that is no image: its images go, the folder stays, and
  // the board says why.
  await mock("foreign=hdd/WIN");
  await folderRow("hdd/WIN").getByRole("button", { name: "Delete WIN" }).click();
  await alertDialog().getByRole("button", { name: "Delete everything" }).click();
  await expect(page.locator('[data-toast="error"]').getByText(/holds files that are not images/), "a folder with other files: the board's text is shown");
  await expect(folderRow("hdd/WIN").getByText("empty"), "its images are gone, the folder is still listed");

  // A folder that is not there.
  await page.goto(BASE + "/#/images/hdd/NOPE");
  await expect(page.getByTestId("no-folder").getByText("hdd/NOPE"), "unknown folder in the hash is reported");
  await page.getByTestId("no-folder").getByRole("link", { name: "Go to the top folder" }).click();
  await expect(row("hdd/GAMES.IMG"), "and there is a way back");

  step = "images";
  // A FAT32 card: images stop at 4 GB, and the page says so before the board has to.
  const sizeOption = (mb) => dialog().locator(`#new-size option[value="${mb}"]`);
  await mock("fs=fat32");
  await expect(page.getByTestId("sd-fs").getByText("FAT32"), "FAT32 card: the file system is shown");
  await expect(page.getByTestId("sd-fs-note").getByText(/4 GB and more need an SD card formatted exFAT/), "FAT32 card: note about exFAT");
  await shot(page, "06b-fat32");
  await page.getByRole("button", { name: "Create hard disk" }).click();
  const labels = await dialog().locator("#new-size option").allTextContents();
  check(
    labels.join() === "32 MB,64 MB,128 MB,256 MB,504 MB,1 GB,2 GB,4 GB,8 GB,16 GB,32 GB",
    `sizes from the board's list (${labels.join(" ")})`,
  );
  check(!(await sizeOption(2048).isDisabled()), "FAT32 card: 2 GB can be chosen");
  check((await sizeOption(4096).isDisabled()) && (await sizeOption(32768).isDisabled()), "FAT32 card: 4 GB and up are disabled");
  await expect(dialog().getByTestId("size-hint").getByText(/need an SD card formatted exFAT \(this card is FAT32\)/), "FAT32 card: hint under the sizes");
  await shot(page, "06c-fat32-create");
  const r413 = await page.evaluate(async () => {
    const res = await fetch("/api/images", { method: "POST", body: JSON.stringify({ name: "FOUR.IMG", size_mb: 4096, kind: "empty" }) });
    return [res.status, (await res.json()).error];
  });
  check(r413[0] === 413 && /exFAT/.test(r413[1]), `mock answers 413 for 4 GB on FAT32 (${r413[1]})`);
  await dialog().getByRole("button", { name: "Cancel" }).click();
  await chooseImages(HUGE_FILE);
  await expect(dialog().getByTestId("upload-problem").getByText(/FAT32 holds files up to 4 GB/), "FAT32 card: a 5 GB file is refused, with the reason");
  await expect(dialog().getByTestId("hd-limit").getByText("hard disk images go up to 4 GB on this card"), "FAT32 card: upload says 4 GB at most");
  check(await uploadButton().isDisabled(), "FAT32 card: upload disabled for the 5 GB file");

  // The same on exFAT: the 5 GB file can go, the big sizes can be chosen.
  await mock("fs=exfat");
  await gone(dialog().getByTestId("upload-problem"), "exFAT card: the 5 GB file is accepted");
  check(!(await uploadButton().isDisabled()), "exFAT card: upload enabled for the 5 GB file");
  await closeDialog();
  await gone(page.getByTestId("sd-fs-note"), "exFAT card: the note is gone");
  await page.getByRole("button", { name: "Create hard disk" }).click();
  check(!(await sizeOption(4096).isDisabled()) && !(await sizeOption(32768).isDisabled()), "exFAT card: 4 GB and up can be chosen");
  check((await dialog().getByTestId("size-hint").count()) === 0, "exFAT card: no hint under the sizes");
  await expect(dialog().getByRole("radio", { name: /Empty FAT16/ }), "128 MB: the empty disk is FAT16");
  await expect(dialog().getByTestId("size-format").getByText(/One FAT16 partition\. Every DOS reads it.*2 GB is the most FAT16 holds\./), "128 MB: hint says FAT16, who reads it and its limit");
  await dialog().locator("#new-size").selectOption("4096");
  await expect(dialog().getByRole("radio", { name: /Empty FAT32/ }), "4 GB: the empty disk is FAT32");
  await expect(dialog().getByText("one formatted FAT32 partition"), "4 GB: the description says FAT32");
  await expect(dialog().getByTestId("size-format").getByText(/One FAT32 partition\. Needs FreeDOS, MS-DOS 7\.1 or Windows 95 OSR2 \(95B\) and later\. MS-DOS 6\.22 and older and Windows 3\.1 cannot read it\./), "4 GB: hint changes to FAT32 and what it needs");
  await shot(page, "06d-create-fat32");
  await dialog().locator("#new-size").selectOption("2048");
  await expect(dialog().getByRole("radio", { name: /Empty FAT16/ }), "2 GB: FAT16 again");
  await expect(dialog().getByTestId("size-format").getByText(/One FAT16 partition\. Needs a DOS that uses LBA: FreeDOS, or MS-DOS 7 \/ Windows 95 and later\. MS-DOS 6\.22 and older cannot read it\. 2 GB is the most FAT16 holds\./), "2 GB: FAT16 that needs a DOS that uses LBA");
  await dialog().locator("#new-size").selectOption("1024");
  await expect(dialog().getByTestId("size-format").getByText(/Needs a DOS that uses LBA/), "1 GB: the same");
  await dialog().locator("#new-size").selectOption("504");
  await expect(dialog().getByTestId("size-format").getByText(/One FAT16 partition\. Every DOS reads it \(FreeDOS, MS-DOS 3\.31 and later\), and Windows 3\.x\./), "504 MB: every DOS reads it");
  // The board wants the image and 1 MB free.
  await dialog().locator("#new-size").selectOption("64");
  await mock(`free=${64 * 1024 * 1024 + 1000}`);
  await expect(dialog().getByText(/The card has only 64 MB free/), "64 MB disk with 64 MB free: no room (1 MB more is needed)");
  await mock(`free=${65 * 1024 * 1024}`);
  await gone(dialog().getByText(/The card has only/), "64 MB disk with 65 MB free: room");
  await mock("free=");
  await dialog().getByRole("button", { name: "Cancel" }).click();

  // Create a hard disk: job progress, finish.
  const creates = () => requests.filter((q) => q === `POST ${BASE}/api/images`).length;
  const createsBefore = creates();
  await page.getByRole("button", { name: "Create hard disk" }).click();
  await dialog().locator("#new-name").fill("newhd");
  await dialog().locator("#new-size").selectOption("64");
  await dialog().getByRole("radio", { name: /Bootable FreeDOS/ }).check();
  await dialog().getByRole("button", { name: "Create", exact: true }).click();
  await expect(dialog().getByTestId("job").getByText("Creating"), "create: job progress shown");
  await shot(page, "07-creating");
  await expect(dialog().getByTestId("job").getByText("Created"), "create: job finished", 15000);
  await dialog().getByRole("button", { name: "Close" }).first().click();
  await expect(row("hdd/NEWHD.IMG").getByText("64 MB"), "created disk is in the table");
  check(creates() === createsBefore + 1, "one POST /api/images");

  // Create: existing name is refused in the form; a failing job shows its error.
  await page.getByRole("button", { name: "Create hard disk" }).click();
  await dialog().locator("#new-name").fill("NEWHD");
  await expect(dialog().getByText("NEWHD.IMG already exists"), "create: existing name reported");
  await mock("jobfail=1");
  await dialog().locator("#new-name").fill("FAIL.IMG");
  await dialog().getByRole("button", { name: "Create", exact: true }).click();
  await expect(dialog().getByTestId("job-error").getByText("SD card write error"), "create: job error shown", 15000);
  await mock("jobfail=0");
  await dialog().getByRole("button", { name: "Close" }).first().click();
  await expect(page.getByTestId("job-error"), "failed job stays visible on the Images page");

  // Delete.
  await goTop("floppy");
  await row("floppy/TEST.IMG").getByRole("button", { name: /Delete/ }).click();
  await expect(alertDialog().getByText(/cannot be undone/), "delete asks first");
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await gone(row("floppy/TEST.IMG"), "deleted image left the table");
  await goTop("hdd");
  await expect(row("hdd/GAMES.IMG"), "back among the hard disk images");

  // No SD card.
  await mock("sd=0");
  await expect(page.getByTestId("no-sd"), "no-SD notice shown");
  check(await page.getByRole("button", { name: "Upload images" }).isDisabled(), "upload disabled without a card");
  check(await page.getByRole("button", { name: "Create hard disk" }).isDisabled(), "create disabled without a card");
  await gone(row("hdd/GAMES.IMG"), "SD images are gone from the table");
  check(await page.getByRole("button", { name: "New folder" }).isDisabled(), "no new folder without a card");
  await shot(page, "08-no-sd");
  await mock("sd=1");
  await expect(row("hdd/GAMES.IMG"), "SD images are back");

  // A card that is mounted, but the board could not read which file system it has.
  await mock("fs=unknown");
  await expect(page.getByTestId("sd-fs-unknown").getByText(/could not read the SD card's file system.*Check the card and restart the board/), "file system unknown: said so, with what to do");
  check(await page.getByRole("button", { name: "Upload images" }).isDisabled(), "file system unknown: upload disabled");
  check(await page.getByRole("button", { name: "Create hard disk" }).isDisabled(), "file system unknown: create disabled");
  check((await page.getByTestId("sd-fs").count()) === 0 && (await page.getByTestId("sd-fs-note").count()) === 0, "file system unknown: no file system named, no exFAT note");
  check((await page.getByText(/Too big for the emulated drive/).count()) === 0, 'file system unknown: nothing is called "too big"');
  await expect(row("hdd/GAMES.IMG"), "file system unknown: the images are still listed");
  const fsState = (await (await fetch(`${BASE}/api/state`)).json()).sd;
  check(fsState.state === "ok" && fsState.fs === null && fsState.max_image === 0, `mock state: ok, fs null, max_image 0 (${JSON.stringify(fsState)})`);
  const r500 = await direct("PUT", "/api/images/floppy/UNKNOWN.IMG", 163840);
  check(r500[0] === 500, `mock answers 500 for an upload then (${r500[1].error})`);
  await shot(page, "08a-fs-unknown");
  await mock("fs=exfat");
  await gone(page.getByTestId("sd-fs-unknown"), "file system known again: the message is gone");
  check(!(await page.getByRole("button", { name: "Upload images" }).isDisabled()), "file system known again: upload enabled");

  // A note about a card that is mounted and usable (sd.error with state ok).
  await mock("sderror=" + encodeURIComponent("An upload that broke off left the image it was replacing as HDD/RESCUE0.IMG"));
  await expect(page.getByTestId("sd-error").getByText(/left the image it was replacing as HDD\/RESCUE0\.IMG/), "sd.error with state ok: the note is shown");
  check(!(await page.getByRole("button", { name: "Upload images" }).isDisabled()), "sd.error with state ok: upload stays enabled");
  await mock("sderror=");
  await gone(page.getByTestId("sd-error"), "the note goes when the board drops it");

  // A card that cannot be read: said so, and formatted only after a confirmation.
  await mock("unreadable=1");
  await expect(page.getByTestId("sd-unreadable"), "unreadable card: notice shown");
  check(await page.getByRole("button", { name: "Upload images" }).isDisabled(), "upload disabled with an unreadable card");
  check(await page.getByRole("button", { name: "Create hard disk" }).isDisabled(), "create disabled with an unreadable card");
  const formats = () => requests.filter((q) => q === `POST ${BASE}/api/sd/format`).length;
  await page.getByTestId("sd-format").click();
  await expect(alertDialog().getByText(/Everything on the card is erased/), "format asks first");
  check(await alertDialog().getByRole("radio", { name: /exFAT \(recommended\)/ }).isChecked(), "format: exFAT is preselected");
  check(!(await alertDialog().getByRole("radio", { name: /^FAT32/ }).isChecked()), "format: FAT32 is the other choice");
  await expect(alertDialog().getByText("Images up to 128 GB; disks made here up to 32 GB"), "format: exFAT's limits are stated");
  await expect(alertDialog().getByText(/A file stops at 4 GB: disks made here up to 2 GB/), "format: FAT32's limits are stated");
  await shot(page, "08b-format");
  await alertDialog().getByRole("button", { name: "Cancel" }).click();
  await gone(alertDialog(), "format confirmation closed");
  check(formats() === 0, "cancelled: no format request sent");
  await mock("formatfail=1");
  await page.getByTestId("sd-format").click();
  await alertDialog().getByRole("button", { name: "Erase and format" }).click();
  await expect(page.getByTestId("sd-formatting"), "formatting notice shown");
  check(formats() === 1, "confirmed: one format request sent");
  check(formatBodies[0] === '{"confirm":"erase","fs":"exfat"}', `format without choosing sends exfat (${formatBodies[0]})`);
  await expect(page.getByTestId("sd-unreadable").getByText("The SD card could not be formatted"), "failed format: the reason is shown", 15000);
  await mock("formatfail=0");
  await page.getByTestId("sd-format").click();
  await alertDialog().getByRole("radio", { name: /^FAT32/ }).check();
  await alertDialog().getByRole("button", { name: "Erase and format" }).click();
  await expect(page.getByTestId("sd-formatting"), "second format: notice shown");
  await gone(page.getByTestId("sd-formatting"), "formatting finished", 15000);
  await gone(page.getByTestId("sd-unreadable"), "formatted: the notice is gone");
  check(!(await page.getByRole("button", { name: "Upload images" }).isDisabled()), "upload enabled after the format");
  await gone(row("hdd/GAMES.IMG"), "the formatted card has no images");
  check(formatBodies[1] === '{"confirm":"erase","fs":"fat32"}', `choosing FAT32 sends fat32 (${formatBodies[1]})`);
  await expect(page.getByTestId("sd-fs").getByText("FAT32"), "the card comes back as FAT32");
  const badFs = await page.evaluate(async () => {
    const res = await fetch("/api/sd/format", { method: "POST", body: JSON.stringify({ confirm: "erase", fs: "ntfs" }) });
    return res.status;
  });
  check(badFs === 400, `mock answers 400 for another file system (${badFs})`);
  await mock("reset=1");
  await page.goto(BASE + "/#/images/hdd");

  // ---- Browse ----------------------------------------------------------------
  step = "browse";
  console.log("Browse");
  await row("hdd/WORK.IMG").getByRole("link", { name: /Browse/ }).click();
  await expect(entry("TP7"), "WORK.IMG: folder TP7 listed");
  await expect(page.getByTestId("fs-free").getByText("free of"), "free space in the image shown");
  await entry("TP7").getByRole("link").click();
  await expect(entry("TURBO.EXE").getByText("393 KB"), "entered TP7: TURBO.EXE with size");
  check(page.url().endsWith("#/browse/hdd/WORK.IMG/TP7"), "the folder is in the URL hash");
  await page.reload();
  await expect(entry("TURBO.EXE"), "a reload keeps the image and folder");
  const dl = await page.evaluate(async (href) => {
    const res = await fetch(href);
    return [res.status, (await res.arrayBuffer()).byteLength];
  }, await entry("TURBO.EXE").getByRole("link", { name: /Download/ }).getAttribute("href"));
  check(dl[0] === 200 && dl[1] === 402698, `file download link works (${dl[1]} bytes)`);
  await page.getByRole("navigation", { name: "Folder" }).getByRole("link", { name: "WORK.IMG" }).click();
  await expect(entry("SRC"), "breadcrumb goes back to the top folder");

  // New folder.
  await page.getByRole("button", { name: "New folder" }).click();
  await dialog().locator("#name-field").fill("toolongname");
  await expect(dialog().getByText("At most 8 characters before the dot"), "new folder: invalid name reported");
  await dialog().locator("#name-field").fill("newdir");
  await dialog().getByRole("button", { name: "Make folder" }).click();
  await expect(entry("NEWDIR"), "new folder is listed");
  const order = await page.locator("[data-testid^=entry-]").evaluateAll((els) => els.map((e) => e.dataset.testid));
  check(order.join() === "entry-NEWDIR,entry-SRC,entry-TP7", `entries sorted (${order.join(" ")})`);

  // Upload by button: two files, one name needs fixing.
  await mock("slow=1");
  await page.getByTestId("file-input").setInputFiles([
    { name: "hello world.txt", mimeType: "text/plain", buffer: Buffer.from("hello from the browser\r\n") },
    { name: "notes.markdown", mimeType: "text/plain", buffer: Buffer.alloc(300000, 65) },
    { name: "Hello_World.TXT", mimeType: "text/plain", buffer: Buffer.from("twin") },
  ]);
  const names = await dialog().getByTestId("upload-queue").locator("input").evaluateAll((els) => els.map((e) => e.value));
  check(names.join() === "HELLOWOR.TXT,NOTES.MAR,HELLO_WO.TXT", `8.3 names proposed: ${names.join(" ")}`);
  await dialog().getByTestId("upload-queue").locator("input").nth(2).fill("HELLOWOR.TXT");
  await expect(dialog().getByText("The same name is used twice").first(), "duplicate name in the queue reported");
  check(await dialog().getByRole("button", { name: "Upload", exact: true }).isDisabled(), "upload disabled until names are fixed");
  await dialog().getByTestId("upload-queue").locator("input").nth(2).fill("TWIN.TXT");
  await shot(page, "09-upload-queue");
  await dialog().getByRole("button", { name: "Upload", exact: true }).click();
  await expect(dialog().getByRole("progressbar"), "per-file progress shown");
  await expect(entry("NOTES.MAR").getByText("293 KB"), "uploaded files are listed", 15000);
  await expect(entry("HELLOWOR.TXT").getByText("24 B"), "small file has its real size");
  await expect(entry("TWIN.TXT"), "third file uploaded");
  await mock("slow=0");
  const puts = requests.filter((q) => q.startsWith(`PUT ${BASE}/api/file/hdd/WORK.IMG?path=`));
  check(puts.length === 3 && puts[0].endsWith("path=%2FHELLOWOR.TXT"), "three PUT /api/file requests, path URL-encoded");
  const content = await page.evaluate(async () => (await fetch("/api/file/hdd/WORK.IMG?path=%2FHELLOWOR.TXT")).text());
  check(content === "hello from the browser\r\n", "the mock got the bytes that were sent");
  const today = new Date().toISOString().slice(0, 4);
  await expect(entry("TWIN.TXT").getByRole("cell", { name: new RegExp(`^${today}-`) }), "uploaded file carries the date set by POST /api/time");

  // Select two entries and move them into a folder; rename one there; delete both.
  const renames = () => requests.filter((q) => q.startsWith(`POST ${BASE}/api/rename/hdd/WORK.IMG?`));
  const pick = (name) => page.getByRole("checkbox", { name: `Select ${name}`, exact: true });
  await pick("HELLOWOR.TXT").check();
  await pick("NOTES.MAR").check();
  await pick("SRC").check();
  await expect(page.getByTestId("selection").getByText("3 selected"), "three entries selected");
  await page.getByTestId("selection").getByRole("button", { name: "Move to…" }).click();
  await expect(dialog().getByTestId("move-target").getByText("WORK.IMG"), "move: starts in the folder shown");
  check(await dialog().getByTestId("move-picker").getByRole("button", { name: "SRC" }).isDisabled(), "move: a folder that is moved is no target");
  await dialog().getByTestId("move-picker").getByRole("button", { name: "NEWDIR" }).click();
  await dialog().getByRole("button", { name: "Move here" }).click();
  await gone(entry("NOTES.MAR"), "moved entries left the folder");
  check(renames().length === 3 && renames().some((q) => q.endsWith("path=%2FHELLOWOR.TXT&to=%2FNEWDIR%2FHELLOWOR.TXT")), "three POST /api/rename, from and to URL-encoded");
  await entry("NEWDIR").getByRole("link").click();
  await expect(entry("SRC"), "the folder moved with the files");
  await entry("HELLOWOR.TXT").getByRole("button", { name: "Rename HELLOWOR.TXT" }).click();
  await dialog().locator("#name-field").fill("NOTES.MAR");
  await expect(dialog().getByText("NOTES.MAR already exists"), "rename: a name that is taken is refused");
  await dialog().locator("#name-field").fill("hi.txt");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(entry("HI.TXT").getByText("24 B"), "renamed file is listed");
  const kept = await page.evaluate(async () => (await fetch("/api/file/hdd/WORK.IMG?path=%2FNEWDIR%2FHI.TXT")).text());
  check(kept === "hello from the browser\r\n", "a moved and renamed file keeps its content");
  const selfMove = await page.evaluate(async () => {
    const res = await fetch("/api/rename/hdd/WORK.IMG?path=%2FNEWDIR&to=%2FNEWDIR%2FSRC%2FNEWDIR", { method: "POST" });
    return res.status;
  });
  check(selfMove === 400, "mock answers 400 for a folder moved into itself");
  await page.getByRole("checkbox", { name: "Select all" }).check();
  await page.getByTestId("selection").getByRole("button", { name: "Delete" }).click();
  await expect(alertDialog().getByText("Delete 3 items?"), "delete selected: asks first");
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await expect(page.getByText("This folder is empty."), "the selected entries are deleted");
  await page.getByRole("navigation", { name: "Folder" }).getByRole("link", { name: "WORK.IMG" }).click();
  await expect(entry("TWIN.TXT"), "back in the top folder");

  // Upload by drag and drop; the existing name is replaced.
  const dt = await page.evaluateHandle(() => {
    const d = new DataTransfer();
    d.items.add(new File(["dropped content"], "twin.txt", { type: "text/plain" }));
    return d;
  });
  await page.getByTestId("dropzone").dispatchEvent("dragover", { dataTransfer: dt });
  await expect(page.getByText("Drop to upload into this folder"), "drop zone reacts to a dragged file");
  await page.getByTestId("dropzone").dispatchEvent("drop", { dataTransfer: dt });
  await expect(dialog().getByText("Replaces the file that is there"), "drop: says the existing file is replaced");
  await dialog().getByRole("button", { name: "Upload", exact: true }).click();
  await expect(entry("TWIN.TXT").getByText("15 B"), "dropped file replaced the old one");

  // Delete a file; delete a non-empty folder (409 -> recursive).
  await entry("TWIN.TXT").getByRole("button", { name: /Delete/ }).click();
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await gone(entry("TWIN.TXT"), "file deleted");
  await entry("TP7").getByRole("button", { name: /Delete/ }).click();
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await expect(alertDialog().getByText(/Folder TP7 is not empty/), "non-empty folder: the 409 text is shown, recursive delete offered");
  await shot(page, "10-recursive");
  await alertDialog().getByRole("button", { name: "Delete everything" }).click();
  await gone(entry("TP7"), "folder deleted with its content");
  check(requests.some((q) => q === `DELETE ${BASE}/api/file/hdd/WORK.IMG?path=%2FTP7&recursive=1`), "recursive delete used &recursive=1");
  await shot(page, "11-browse");

  // Attached image: notice with Detach instead of the listing.
  await page.locator("#browse-image").selectOption("builtin/FREEDOS.IMG");
  await expect(page.getByTestId("attached").getByText("This image is attached to drive A: — detach it to manage its files."), "attached image: notice instead of the listing");
  check(!requests.some((q) => q.includes("/api/fs/builtin/FREEDOS.IMG")), "no listing asked for while attached");
  await shot(page, "12-attached");
  await page.getByTestId("attached").getByRole("button", { name: "Eject" }).click();
  await expect(entry("KERNEL.SYS"), "after Eject the files are listed");
  await expect(page.getByTestId("readonly").getByText("built-in, read-only"), "read-only badge for a built-in image");
  check((await page.getByRole("button", { name: /Delete|New folder|Upload files/ }).count()) === 0, "no modifying actions on a read-only image");
  await shot(page, "13-readonly");

  // Attach elsewhere (the board's own menu): the page follows.
  await page.evaluate(() => fetch("/api/drive/a", { method: "PUT", body: JSON.stringify({ image: "builtin/FREEDOS.IMG" }) }));
  await expect(page.getByTestId("attached"), "attached elsewhere: the notice appears by polling");

  // Hard disk in C: -> Detach asks about the reset.
  await page.locator("#browse-image").selectOption("builtin/HD.IMG");
  await page.getByTestId("attached").getByRole("button", { name: "Detach" }).click();
  await expect(alertDialog().getByText("This resets the emulated PC."), "Detach of C: from Browse asks about the reset");
  await alertDialog().getByRole("button", { name: "Cancel" }).click();

  // No FAT file system -> the server's 400 text.
  await page.locator("#browse-image").selectOption("floppy/NOFS.IMG");
  await expect(page.getByTestId("fs-error").getByText("NOFS.IMG holds no FAT file system"), "400 from /api/fs is shown");

  // Unknown image in the hash.
  await page.goto(BASE + "/#/browse/hdd/NOPE.IMG");
  await expect(page.getByTestId("no-image"), "unknown image is reported");

  // Polling: every 2 s, and not while hidden.
  step = "polling";
  console.log("Polling");
  await page.goto(BASE + "/#/drives");
  await page.waitForTimeout(500);
  let n0 = requests.filter((q) => q.endsWith("/api/state")).length;
  await page.waitForTimeout(6200);
  let n = requests.filter((q) => q.endsWith("/api/state")).length - n0;
  check(n === 3, `3 state requests in 6.2 s (${n})`);
  await page.evaluate(() => {
    Object.defineProperty(document, "hidden", { configurable: true, get: () => true });
    document.dispatchEvent(new Event("visibilitychange"));
  });
  n0 = requests.filter((q) => q.endsWith("/api/state")).length;
  await page.waitForTimeout(4500);
  n = requests.filter((q) => q.endsWith("/api/state")).length - n0;
  check(n === 0, `no state requests while the tab is hidden (${n})`);
  await page.evaluate(() => {
    Object.defineProperty(document, "hidden", { configurable: true, get: () => false });
    document.dispatchEvent(new Event("visibilitychange"));
  });
  await page.waitForTimeout(300);
  n = requests.filter((q) => q.endsWith("/api/state")).length - n0;
  check(n === 1, `polling resumes at once when the tab is shown (${n})`);

  // ---- Settings ----------------------------------------------------------------
  step = "settings";
  console.log("Settings");
  await mock("reset=1");
  const card = (key) => page.getByTestId(`setting-${key}`);
  const settingOf = async (key) => (await mock("")).settings[key];
  const posts = () => requests.filter((r) => r === `POST ${BASE}/api/settings`).length;
  await page.getByRole("link", { name: "Settings", exact: true }).click();
  await expect(card("scale").getByText("Picture size"), "Settings page lists Picture size");
  await expect(card("filter").getByText("Scaling", { exact: true }), "and Scaling");
  await expect(card("gfx_fps").getByText("Graphics refresh"), "and Graphics refresh");
  await expect(card("volume").getByText("Volume", { exact: true }), "and Volume");
  check(await card("scale").getByRole("radio", { name: /Actual size/ }).isChecked(), "Actual size is chosen at the start");
  await expect(page.getByTestId("picture").getByText("720x400 shown 720x400"), "the picture's size on HDMI is shown (720x400 as it is)");
  await expect(card("scale").getByText("never pulled out of shape"), "the help says the shape is kept");
  check(await page.getByRole("button", { name: "Back to the defaults" }).isDisabled(), "Back to the defaults is off while nothing is changed");
  // the clock card: what the board's clock says and where it is from
  const zoneText = (min) => {
    if (!min) return "UTC";
    const a = Math.abs(min);
    return `UTC${min < 0 ? "-" : "+"}${Math.floor(a / 60)}${a % 60 ? `:${String(a % 60).padStart(2, "0")}` : ""}`;
  };
  await expect(page.getByTestId("clock-source").getByText("Set from this browser"), "the clock card says the time is this browser's");
  await expect(page.getByTestId("clock-zone").getByText(`(${zoneText(zone)})`, { exact: true }), `and its UTC offset (${zoneText(zone)})`);
  check(/^\d{4}-\d\d-\d\d \d\d:\d\d$/.test(await page.getByTestId("clock-time").innerText()), "and the time");
  await mock("clocksource=sntp");
  await expect(page.getByTestId("clock-source").getByText("Set from network time"), "network time is said when the board has it");
  {
    const before = (await (await fetch(`${BASE}/api/state`)).json()).clock;
    const r = await fetch(`${BASE}/api/time`, { method: "POST", body: JSON.stringify({ local: "2030-01-01T00:00:00", utc_offset: before.utc_offset + 60 }) });
    const after = (await (await fetch(`${BASE}/api/state`)).json()).clock;
    const moved = (new Date(after.local) - new Date(before.local)) / 60000;
    check(r.status === 200 && after.source === "sntp" && after.utc_offset === before.utc_offset + 60 && Math.abs(moved - 60) < 1,
      `over network time the browser's time is not taken, its offset is (moved ${moved} min)`);
    await fetch(`${BASE}/api/time`, { method: "POST", body: JSON.stringify({ utc_offset: before.utc_offset }) });
    for (const [body, why] of [[{}, "nothing"], [{ local: "soon" }, "a bad time"], [{ utc_offset: 900 }, "an offset past +14 h"], [{ utc_offset: "60" }, "an offset as a string"]]) {
      const bad = await fetch(`${BASE}/api/time`, { method: "POST", body: JSON.stringify(body) });
      check(bad.status === 400, `POST /api/time with ${why} is refused (${bad.status})`);
    }
  }
  await mock("clocksource=none");
  await expect(page.getByTestId("clock-time").getByText("not set"), "a clock never set is shown as not set");
  await mock("clocksource=browser");
  await shot(page, "30-settings");

  await card("scale").getByRole("radio", { name: /Full height, 4:3/ }).check();
  await until(async () => (await settingOf("scale")) === "4:3", "choosing Full height, 4:3 sets scale on the board, with no Save button");
  await expect(page.getByTestId("picture").getByText("720x400 shown 960x720"), "the picture is 960x720 now: the full height, 4:3");
  check((await mock("")).resets === 0, "changing the picture size does not reset the PC");
  await card("scale").getByRole("radio", { name: /square pixels/ }).check();
  await expect(card("scale").getByText("Largest, square pixels"), "the third size is called Largest, square pixels");
  await expect(card("panel").getByText("Drive panel", { exact: true }), "and Drive panel");
  check(await card("panel").getByRole("radio", { name: "On" }).isChecked(), "the drive panel is on at the start");
  await expect(page.getByTestId("picture").getByText("720x400 shown 1192x662"), "square pixels: text is as wide as the drive panel leaves, 1192x662, the same shape as 720x400");
  await card("panel").getByRole("radio", { name: "Off" }).check();
  await until(async () => (await settingOf("panel")) === "off", "choosing Off turns the drive panel off on the board");
  await expect(page.getByTestId("picture").getByText("720x400 shown 1280x711"), "without the panel text fills the width, 1280x711");
  await card("panel").getByRole("radio", { name: "On" }).check();
  await until(async () => (await settingOf("panel")) === "on", "and On turns it on again");
  await expect(page.getByTestId("picture").getByText("720x400 shown 1192x662"), "with the panel back the text is 1192x662 again");
  await mock("mode=640x480");
  await expect(page.getByTestId("picture").getByText("640x480 shown 960x720"), "a new video mode on the PC is followed (640x480 shown 960x720)");
  await card("filter").getByRole("radio", { name: "Sharp" }).check();
  await until(async () => (await settingOf("filter")) === "sharp", "choosing Sharp sets filter on the board");

  // a slider: sent once it rests, not at every step
  const before = posts();
  const volume = card("volume").getByRole("slider");
  await volume.focus();
  for (let i = 0; i < 4; i++) await page.keyboard.press("ArrowLeft");
  await expect(page.getByTestId("value-volume").getByText("60 %"), "the volume slider shows 60 % after four steps down");
  await until(async () => (await settingOf("volume")) === 60, "the board's volume is 60");
  check(posts() - before === 1, `four quick steps of the slider are one request (${posts() - before})`);
  await volume.fill("0");
  await expect(page.getByTestId("value-volume").getByText("Off"), "volume 0 is shown as Off");
  await until(async () => (await settingOf("volume")) === 0, "the board's volume is 0");
  await card("gfx_fps").getByRole("slider").fill("20");
  await expect(page.getByTestId("value-gfx_fps").getByText("20 per second"), "graphics refresh shows 20 per second");
  await until(async () => (await settingOf("gfx_fps")) === 20, "the board's graphics refresh is 20");

  // what the on-screen menu changes turns up here
  await mock("set=volume:35");
  await expect(page.getByTestId("value-volume").getByText("35 %"), "a change made on the board itself is shown within a poll");
  await mock("set=scale:4:3");
  await until(() => card("scale").getByRole("radio", { name: /Full height, 4:3/ }).isChecked(), "and so is another picture size");
  await mock("set=scale:1x");
  await until(() => card("scale").getByRole("radio", { name: /Actual size/ }).isChecked(), "and the first again");

  // a slider moved just before the page is left is still sent
  await card("volume").getByRole("slider").fill("55");
  await page.getByRole("link", { name: "Drives", exact: true }).click();
  await until(async () => (await settingOf("volume")) === 55, "a slider moved just before leaving the page is sent all the same");
  await page.getByRole("link", { name: "Settings", exact: true }).click();
  await expect(page.getByTestId("value-volume").getByText("55 %"), "and is there on coming back");

  // not stored: the board says so, and the page shows what is in force
  await mock("settingsfail=1");
  await card("scale").getByRole("radio", { name: /Full height, 4:3/ }).check();
  await expect(page.getByText("could not be stored"), "a change the board could not store is reported");
  check(await card("scale").getByRole("radio", { name: /Full height, 4:3/ }).isChecked(), "and the page shows it in force, as it is");
  await mock("settingsfail=0");
  await page.getByRole("button", { name: "Dismiss" }).first().click().catch(() => {});

  await page.getByRole("button", { name: "Back to the defaults" }).click();
  await expect(page.getByText("The settings are back to the defaults"), "Back to the defaults says it is done");
  const after = (await mock("")).settings;
  check(after.scale === "1x" && after.filter === "smooth" && after.gfx_fps === 10 && after.volume === 80,
    `the board's settings are the defaults again (${JSON.stringify(after)})`);
  await expect(page.getByTestId("value-volume").getByText("80 %"), "and the page shows them");

  // the API's refusals
  const post = async (body) => {
    const res = await fetch(`${BASE}/api/settings`, { method: "POST", body: JSON.stringify(body) });
    return [res.status, await res.json()];
  };
  check((await post({ scale: "stretch" }))[0] === 400, "an unknown picture size is refused (400): there is no stretching");
  check((await post({ volume: 101 }))[0] === 400, "volume 101 is refused (400)");
  check((await post({ volume: "80" }))[0] === 400, "a number sent as text is refused (400)");
  check((await post({ nothing: 1 }))[0] === 400, "a body with no setting in it is refused (400)");
  // (the bad one last: the good one before it must not have been taken on the way)
  const [st, both] = await post({ scale: "4:3", volume: 101 });
  check(st === 400 && (await settingOf("scale")) === "1x", "one bad value among several changes none of them");
  check(both.error === "Not a value for volume", `and the answer names the setting (${both.error})`);
  check((await post({ volume: 50.5 }))[0] === 400, "a volume that is no whole number is refused (400)");
  check((await post({ scale: "4:3", volume: true }))[0] === 400 && (await settingOf("scale")) === "1x", "a value that is neither text nor number is refused (400), and nothing beside it is taken");
  check((await post({ volume: -1 }))[0] === 400 && (await post({ gfx_fps: 31 }))[0] === 400, "numbers outside their ends are refused (400)");
  check((await post({ scale: 1 }))[0] === 400 && (await post({ scale: null }))[0] === 400, "a number or null for a choice is refused (400)");

  // ---- CD-ROM ----------------------------------------------------------------
  step = "cdrom";
  console.log("CD-ROM");
  await mock("reset=1");
  const json = async (method, path, body) => {
    const res = await fetch(BASE + path, { method, body: body === undefined ? undefined : JSON.stringify(body) });
    return [res.status, await res.json().catch(() => ({}))];
  };
  const cdDrive = () => page.getByTestId("drive-e");
  await page.goto(BASE + "/#/drives");
  await expect(cdDrive().getByText("CD-ROM", { exact: true }), "a fifth drive, called CD-ROM");
  check((await cdDrive().getByText("E:").count()) === 0, "the CD-ROM drive is not called E:");
  await expect(cdDrive().getByText("No disc in the drive"), "the CD-ROM drive is empty at the start");
  await expect(page.getByText(/floppies and CDs change live, without a reset/), "the page says a CD change needs no reset");
  let st0 = await boardState();
  check(st0.drives.e.kind === "cd" && st0.drives.a.kind === "floppy" && st0.drives.c.kind === "hd", "state: every drive has its kind");
  check(st0.images.some((im) => im.id === "cdrom/GAMES/QUAKE.ISO" && im.kind === "cd" && im.dir === "cdrom"), "state: a CD image has kind cd and dir cdrom");
  check(st0.folders.includes("cdrom/GAMES"), "state: a folder under cdrom is listed");

  // Insert: only CD images are offered, and nothing is asked (no reset).
  resets = (await mock("")).resets;
  await cdDrive().getByRole("button", { name: "Insert…" }).click();
  await expect(dialog().getByText("CD image for the CD-ROM drive"), "CD picker opens");
  await expect(dialog().getByText(/The disc is changed while the PC runs: no reset/), "CD picker says the change needs no reset");
  await expect(dialog().getByText("FD14LIVE.ISO"), "CD picker lists a CD image");
  await expect(dialog().getByText("SD CD-ROM · GAMES"), "CD picker says which folder a CD image is in");
  check((await dialog().getByText("GAMES.IMG").count()) === 0 && (await dialog().getByText("DOS622.IMG").count()) === 0, "CD picker lists no floppy or hard disk image");
  await shot(page, "30-cd-picker");
  await dialog().getByText("QUAKE.ISO").click();
  await expect(cdDrive().getByText("QUAKE.ISO"), "the CD-ROM drive now holds QUAKE.ISO");
  await expect(page.getByText("QUAKE.ISO is in the CD-ROM drive"), "insert: said in a toast");
  check((await alertDialog().count()) === 0, "a CD change asks nothing");
  check((await mock("")).resets === resets, "a CD change does not reset the PC");
  st0 = await boardState();
  check(st0.drives.e.image === "cdrom/GAMES/QUAKE.ISO" && st0.drives.e.path === "/sdcard/CDROM/GAMES/QUAKE.ISO", `state: drive e holds the image (${st0.drives.e.path})`);
  check(st0.images.find((im) => im.id === "cdrom/GAMES/QUAKE.ISO").in_use === "e", 'state: the image is in_use "e"');
  await shot(page, "31-cd-drive");

  // The floppy and hard disk pickers do not offer CD images; the API refuses the wrong kind.
  await page.getByTestId("drive-b").getByRole("button", { name: "Insert…" }).click();
  await expect(dialog().getByText("DOS622.IMG"), "floppy picker open");
  check((await dialog().getByText(".ISO").count()) === 0, "floppy picker lists no CD image");
  await page.keyboard.press("Escape");
  let rr = await json("PUT", "/api/drive/e", { image: "hdd/GAMES.IMG" });
  check(rr[0] === 400 && /not a CD image/.test(rr[1].error), `a hard disk image in the CD-ROM drive is refused (400: ${rr[1].error})`);
  rr = await json("PUT", "/api/drive/e", { image: "floppy/DOS622.IMG" });
  check(rr[0] === 400, "a floppy image in the CD-ROM drive is refused (400)");
  rr = await json("PUT", "/api/drive/c", { image: "cdrom/FD14LIVE.ISO" });
  check(rr[0] === 400, "a CD image in C: is refused (400)");
  rr = await json("PUT", "/api/drive/a", { image: "cdrom/FD14LIVE.ISO" });
  check(rr[0] === 400, "a CD image in A: is refused (400)");
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/NONE.ISO" });
  check(rr[0] === 404, "an image that is not there is refused (404)");
  check((await mock("")).resets === resets, "none of that reset the PC");

  // An image in the CD-ROM drive is held: no delete, download, move or overwrite.
  rr = await json("DELETE", "/api/images/cdrom/GAMES/QUAKE.ISO");
  check(rr[0] === 409, "a CD image in the drive cannot be deleted (409)");
  rr = await json("GET", "/api/images/cdrom/GAMES/QUAKE.ISO");
  check(rr[0] === 409, "nor downloaded (409)");
  rr = await json("POST", "/api/move", { from: "cdrom/GAMES/QUAKE.ISO", to: "cdrom/QUAKE.ISO" });
  check(rr[0] === 409, "nor moved (409)");
  rr = await json("POST", "/api/move", { from: "cdrom/GAMES", to: "cdrom/PLAY" });
  check(rr[0] === 409, "nor the folder it is in (409)");
  rr = await direct("PUT", "/api/images/cdrom/GAMES/QUAKE.ISO?overwrite=1", 40960);
  check(rr[0] === 409 && !rr[1].code, "nor overwritten (409 without a code)");
  await page.goto(BASE + "/#/images/cdrom/GAMES");
  await expect(row("cdrom/GAMES/QUAKE.ISO").getByText("in CD-ROM", { exact: true }).last(), "Images: the badge says the image is in the CD-ROM drive");
  check(await row("cdrom/GAMES/QUAKE.ISO").getByRole("button", { name: /Delete/ }).isDisabled(), "Images: it cannot be deleted there");
  check(await row("cdrom/GAMES/QUAKE.ISO").getByRole("button", { name: /Rename/ }).isDisabled(), "Images: nor renamed");
  check(await row("cdrom/GAMES/QUAKE.ISO").getByRole("button", { name: /Download/ }).isDisabled(), "Images: nor downloaded");
  check(await box("QUAKE.ISO").isDisabled(), "Images: nor selected");
  await goTop("cdrom");
  check(await folderRow("cdrom/GAMES").getByRole("button", { name: "Delete GAMES" }).isDisabled(), "Images: the folder it is in cannot be deleted");

  // Eject: live as well. Defaults empty the drive too.
  await page.goto(BASE + "/#/drives");
  await cdDrive().getByRole("button", { name: "Eject" }).click();
  await expect(cdDrive().getByText("No disc in the drive"), "eject: the CD-ROM drive is empty");
  await expect(page.getByText("CD ejected"), "eject: said in a toast");
  check((await mock("")).resets === resets && (await boardState()).drives.e.image === null, "eject: no reset, and the state has no image in e");
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/DRIVERS.ISO" });
  check(rr[0] === 200, "a disc put in through the API");
  await expect(cdDrive().getByText("DRIVERS.ISO"), "the page follows it");
  await page.getByRole("button", { name: "Back to ini defaults" }).click();
  await alertDialog().getByRole("button", { name: "Use defaults and reset" }).click();
  await expect(cdDrive().getByText("No disc in the drive"), "defaults: the CD-ROM drive is empty again");
  // A drive the ini file uses for something else cannot be changed.
  await mock("fixed=e");
  await expect(cdDrive().getByTestId("drive-fixed"), "a fixed CD-ROM drive says so and offers no change");
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/DRIVERS.ISO" });
  check(rr[0] === 400, "a fixed CD-ROM drive refuses a change (400)");
  await mock("fixed=");
  await expect(cdDrive().getByRole("button", { name: "Insert…" }), "not fixed any more: Insert is back");

  // Images: the CD-ROM list.
  await page.getByRole("link", { name: "Images", exact: true }).click();
  await expect(page.getByTestId("top-cdrom").getByText("4", { exact: true }), "the CD-ROM tab counts its images, the one in a folder too");
  await goTop("cdrom");
  check(page.url().endsWith("#/images/cdrom"), "the CD-ROM list is in the URL hash");
  await expect(row("cdrom/FD14LIVE.ISO").getByText("394 MB"), "a CD image is listed with its size");
  await expect(folderRow("cdrom/GAMES").getByText("1 image"), "a folder of CD images is listed");
  check((await row("cdrom/FD14LIVE.ISO").getByRole("link", { name: /Browse/ }).count()) === 0, "no Browse for a CD image");
  check((await row("cdrom/FD14LIVE.ISO").locator('a[href^="#/browse"]').count()) === 0, "nor is its name a link into it");
  check((await row("cdrom/FD14LIVE.ISO").getByRole("link", { name: /Download/ }).count()) === 1, "a CD image has its download link");
  check(!(await page.getByRole("button", { name: "New folder" }).isDisabled()), "folders can be made under CD-ROM");
  await shot(page, "32-cd-images");
  for (const [what, m, path] of [
    ["list", "GET", "/api/fs/cdrom/FD14LIVE.ISO?path=/"],
    ["file download", "GET", "/api/file/cdrom/FD14LIVE.ISO?path=/README.TXT"],
    ["file upload", "PUT", "/api/file/cdrom/FD14LIVE.ISO?path=/NEW.TXT"],
    ["file delete", "DELETE", "/api/file/cdrom/FD14LIVE.ISO?path=/README.TXT"],
    ["mkdir", "POST", "/api/mkdir/cdrom/FD14LIVE.ISO?path=/NEW"],
    ["rename", "POST", "/api/rename/cdrom/FD14LIVE.ISO?path=/A&to=/B"],
  ]) {
    rr = await direct(m, path, m === "PUT" ? 10 : 0);
    check(rr[0] === 400 && rr[1].error === "CD images cannot be looked into", `inside a CD image: ${what} is refused (400: ${rr[1].error})`);
  }
  // The Browse page does not offer CD images either.
  await page.getByRole("link", { name: "Browse", exact: true }).click();
  await page.locator("#browse-image").waitFor();
  const browseOptions = await page.locator("#browse-image option").allTextContents();
  check(browseOptions.some((t) => t.includes("GAMES.IMG")) && !browseOptions.some((t) => t.includes(".ISO")), "Browse: the list of images has no CD image");
  await page.goto(BASE + "/#/images/cdrom");
  await expect(row("cdrom/FD14LIVE.ISO"), "back on the CD-ROM list");

  // Upload: a .iso file is taken for a CD image, whatever its size and wherever the page is.
  const SECTOR = 2048;
  await goTop("floppy");
  await chooseImages(img("my game.iso", 1474560));
  check((await kindSelect().inputValue()) === "cdrom", "a .iso file is taken for a CD image, also at a floppy's size and among the floppies");
  check((await nameInput().inputValue()) === "MYGAME.ISO", `the proposed name ends in .ISO (${await nameInput().inputValue()})`);
  await expect(queue().getByText("1.41 MB → CD-ROM"), "it goes to the CD images");
  await expect(dialog().getByText(/CD images:\s+plain \.ISO files/), "the dialog says what a CD image is");
  // another kind chosen: the name ends as that kind's do, and back
  await kindSelect().selectOption("floppy");
  check((await nameInput().inputValue()) === "MYGAME.IMG", "kind changed to floppy: the name ends in .IMG");
  await kindSelect().selectOption("cdrom");
  check((await nameInput().inputValue()) === "MYGAME.ISO", "kind changed back to CD-ROM: the name ends in .ISO");
  await nameInput().fill("MYGAME.IMG");
  await expect(dialog().getByTestId("upload-problem").getByText("CD image names end in .ISO"), "a CD image called .IMG is refused");
  check(await uploadButton().isDisabled(), "upload disabled for a CD image not ending in .ISO");
  await nameInput().fill("mygame");
  await expect(dialog().getByText("Stored as MYGAME.ISO"), "default extension .ISO is added");
  await uploadButton().click();
  await gone(dialog(), "CD image uploaded: dialog closed");
  await expect(page.getByText("MYGAME.ISO uploaded (1.41 MB)"), "CD image uploaded: said in a toast");
  check(requests.some((q) => q === `PUT ${BASE}/api/images/cdrom/MYGAME.ISO`), "the upload went to /api/images/cdrom/MYGAME.ISO");
  st0 = await boardState();
  check(st0.images.some((im) => im.id === "cdrom/MYGAME.ISO" && im.kind === "cd" && im.size === 1474560), "the uploaded CD image is in the state, kind cd");

  // In a folder of CD images: files go into it, also one with another name; *.img stays what its size says.
  await page.goto(BASE + "/#/images/cdrom/GAMES");
  await expect(row("cdrom/GAMES/QUAKE.ISO"), "in the folder of CD images");
  await chooseImages([img("disc one.bin", 100 * SECTOR), img("boot.img", 1474560), img("two.ISO", 17 * SECTOR)]);
  const cdKinds = await queue().locator("select").evaluateAll((els) => els.map((e) => e.value));
  check(cdKinds.join() === "cdrom,floppy,cdrom", `in a CD folder: kinds proposed (${cdKinds.join(" ")})`);
  check((await nameInput(0).inputValue()) === "DISCONE.ISO" && (await nameInput(1).inputValue()) === "BOOT.IMG", "names proposed per kind");
  await expect(queue().getByText("→ CD-ROM / GAMES").first(), "CD images go into the folder shown");
  await queue().getByRole("button", { name: "Do not upload boot.img" }).click();
  await uploadButton().click();
  await expect(row("cdrom/GAMES/DISCONE.ISO"), "uploaded into the folder", 15000);
  await expect(row("cdrom/GAMES/TWO.ISO").getByText("34 KB"), "the smallest CD image (17 sectors) is taken");
  await gone(dialog(), "both in: dialog closed");

  // Bad sizes: said before sending, and refused by the board.
  await chooseImages(img("ragged.iso", 100 * SECTOR + 512));
  await expect(dialog().getByTestId("upload-problem").getByText(/not a whole number of 2048-byte sectors/), "CD image that is not whole sectors: size problem shown");
  check(await uploadButton().isDisabled(), "upload disabled for a ragged CD image");
  await closeDialog();
  await chooseImages(img("tiny.iso", 16 * SECTOR));
  await expect(dialog().getByTestId("upload-problem").getByText("Too small for a CD image (34 KB at least)."), "CD image under 17 sectors: size problem shown");
  check(await uploadButton().isDisabled(), "upload disabled for a CD image that is too small");
  await closeDialog();
  rr = await direct("PUT", "/api/images/cdrom/RAGGED.ISO", 100 * SECTOR + 512);
  check(rr[0] === 400 && rr[1].error === "Not the size of a CD image", `the board refuses a ragged CD image (400: ${rr[1].error})`);
  rr = await direct("PUT", "/api/images/cdrom/TINY.ISO", 16 * SECTOR);
  check(rr[0] === 400 && rr[1].error === "Not the size of a CD image", "and one of 16 sectors (400)");
  rr = await direct("PUT", "/api/images/cdrom/OK17.ISO", 17 * SECTOR);
  check(rr[0] === 200, "17 sectors are taken (200)");
  // Bad extensions for the top folder.
  rr = await direct("PUT", "/api/images/cdrom/WRONG.IMG", 17 * SECTOR);
  check(rr[0] === 400 && /\.ISO/.test(rr[1].error), `a .IMG name under cdrom is refused (400: ${rr[1].error})`);
  rr = await direct("PUT", "/api/images/hdd/WRONG.ISO", 2064384);
  check(rr[0] === 400 && /\.IMG/.test(rr[1].error), "a .ISO name under hdd is refused (400)");
  rr = await direct("PUT", "/api/images/floppy/WRONG.ISO", 1474560);
  check(rr[0] === 400, "a .ISO name under floppy is refused (400)");
  rr = await direct("PUT", "/api/images/cdrom/NOFOLDER/A.ISO", 17 * SECTOR);
  check(rr[0] === 404, "an upload into a folder that is not there is refused (404)");
  rr = await direct("PUT", "/api/images/cdrom/OK17.ISO", 17 * SECTOR);
  check(rr[0] === 409 && rr[1].code === "exists", 'a CD image name that exists: 409 with code "exists"');
  rr = await direct("PUT", "/api/images/cdrom/OK17.ISO?overwrite=1", 18 * SECTOR);
  check(rr[0] === 200, "and replaced with ?overwrite=1");
  rr = await json("POST", "/api/images", { name: "NEW.IMG", size_mb: 32, kind: "empty", folder: "cdrom" });
  check(rr[0] === 400, "no hard disk image is made under cdrom (400)");
  // A FAT32 card stops CD images at 4 GB, as it does hard disk images.
  await mock("fs=fat32");
  rr = await direct("PUT", `/api/images/cdrom/BIG.ISO?offset=0&total=${5 * 1024 * 1024 * 1024}`, SECTOR);
  check(rr[0] === 413, "FAT32 card: a 5 GB CD image is refused (413)");
  await mock("fs=exfat");
  // In parts, as hard disk images go.
  rr = await direct("PUT", `/api/images/cdrom/PARTS.ISO?offset=0&total=${40 * SECTOR}`, 30 * SECTOR);
  check(rr[0] === 200 && rr[1].received === 30 * SECTOR, "a CD image in parts: the first part is taken");
  rr = await direct("PUT", `/api/images/cdrom/PARTS.ISO?offset=${30 * SECTOR}&total=${40 * SECTOR}`, 10 * SECTOR);
  check(rr[0] === 200 && (await hasImage("cdrom/PARTS.ISO")), "and the last part puts the image in place");
  // The page sends a CD image over 64 MB in parts.
  const beforeCd = requests.length;
  await goTop("cdrom");
  await chooseImages(PARTS_ISO);
  check((await kindSelect().inputValue()) === "cdrom", "65 MB .iso file is taken for a CD image");
  await uploadButton().click();
  await expect(row("cdrom/BIGDISC.ISO").getByText("65 MB"), "65 MB CD image uploaded", 30000);
  const cdParts = requests.slice(beforeCd).filter((q) => q.startsWith(`PUT ${BASE}/api/images/cdrom/BIGDISC.ISO?offset=`));
  check(cdParts.length === 3, `it went in three parts (${cdParts.length})`);
  check((await mock("")).last.sha256 === PARTS_SHA, "and arrived whole (SHA-256)");

  // ---- raw dumps: BIN/CUE, CloneCD ------------------------------------------
  const RAW = 2352;
  /** A raw dump of `sectors` sectors: each begins with the sync bytes and a Mode 1 header. */
  const rawImg = (name, sectors) => {
    const buffer = Buffer.alloc(sectors * RAW, 0x55);
    for (let i = 0; i < sectors; i++) {
      Buffer.from([0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0, 0, 2, i, 1]).copy(buffer, i * RAW);
    }
    return { name, mimeType: "application/octet-stream", buffer };
  };
  const text = (name, body) => ({ name, mimeType: "text/plain", buffer: Buffer.from(body) });
  /** PUT bytes of the test's own: [status, JSON]. */
  const put = async (path, buffer) => {
    const res = await fetch(BASE + path, { method: "PUT", body: buffer });
    return [res.status, await res.json()];
  };
  const putsOf = (from) => requests.slice(from).filter((q) => q.startsWith(`PUT ${BASE}/api/images/`)).map((q) => q.slice(`PUT ${BASE}/api/images/`.length));
  st0 = await boardState();
  check(st0.images.some((im) => im.id === "cdrom/WOLF3D.BIN" && im.kind === "cd"), "state: a .BIN under cdrom is a CD image");
  await expect(row("cdrom/WOLF3D.BIN").getByText("20.2 MB"), "a .BIN is listed among the CD images");
  check((await row("cdrom/WOLF3D.BIN").getByRole("link", { name: /Browse/ }).count()) === 0, "no Browse for a .BIN either");
  rr = await direct("GET", "/api/fs/cdrom/WOLF3D.BIN?path=/", 0);
  check(rr[0] === 400 && rr[1].error === "CD images cannot be looked into", "inside a .BIN: refused as for an .ISO (400)");

  // A raw .bin alone: a CD image, called .BIN.
  let from = requests.length;
  await chooseImages(rawImg("Wolf Raw.bin", 20));
  check((await kindSelect().inputValue()) === "cdrom", "a raw .bin is taken for a CD image");
  check((await nameInput().inputValue()) === "WOLFRAW.BIN", `and proposed a name ending in .BIN (${await nameInput().inputValue()})`);
  check((await dialog().getByTestId("upload-skipped").count()) === 0 && (await dialog().getByTestId("cue-note").count()) === 0, "a .bin without a cue: nothing is said about one");
  await expect(dialog().getByText(/raw dumps \(the \.BIN of a BIN\/CUE, a CloneCD \.IMG; one file a disc, no \.cue needed\)/), "the dialog says what a raw dump is");
  await uploadButton().click();
  await expect(row("cdrom/WOLFRAW.BIN").getByText("45.9 KB"), "raw .bin uploaded");
  check(putsOf(from).join() === "cdrom/WOLFRAW.BIN", "it went to /api/images/cdrom/WOLFRAW.BIN");
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/WOLFRAW.BIN" });
  check(rr[0] === 200, "the CD-ROM drive takes the raw dump (200)");
  await json("PUT", "/api/drive/e", { image: null });

  // .bin and .cue together: the cue is read, not uploaded; audio tracks are said.
  const cueAudio = ['FILE "Game Disc.bin" BINARY', "  TRACK 01 MODE1/2352", "    INDEX 01 00:00:00",
    ...Array.from({ length: 11 }, (_, i) => `  TRACK ${String(i + 2).padStart(2, "0")} AUDIO\r\n    INDEX 01 0${i}:10:00`)].join("\r\n");
  from = requests.length;
  await chooseImages([text("Game Disc.cue", cueAudio), rawImg("Game Disc.bin", 30)]);
  await expect(dialog().getByText("Upload a disk image"), "bin + cue: one image to upload");
  check((await queue().locator("li").count()) === 1, "bin + cue: the cue is no row of the list");
  check((await nameInput().inputValue()) === "GAMEDISC.BIN" && (await kindSelect().inputValue()) === "cdrom", "bin + cue: the bin is a CD image called .BIN");
  await expect(dialog().getByTestId("upload-skipped").getByText("Not needed, not uploaded: Game Disc.cue. A disc is one image file here."), "bin + cue: says quietly that the cue is not needed");
  await expect(dialog().getByTestId("cue-note").getByText("This disc has 11 audio tracks: its data will work, its music will not play (the drive has no CD audio)."), "bin + cue: the audio tracks are said on the row");
  check((await dialog().getByTestId("upload-problem").count()) === 0 && (await dialog().getByTestId("upload-error").count()) === 0, "bin + cue: nothing is shown as failed or unsupported");
  await shot(page, "33-cd-bin-cue");
  await uploadButton().click();
  await expect(row("cdrom/GAMEDISC.BIN"), "bin + cue: the bin is uploaded");
  await gone(dialog(), "bin + cue: dialog closed");
  check(putsOf(from).join() === "cdrom/GAMEDISC.BIN", `bin + cue: only the bin was sent (${putsOf(from).join(" ")})`);
  check(!(await boardState()).images.some((im) => /CUE/.test(im.name)), "bin + cue: no cue on the card");

  // A cue of one data track: nothing to warn about. One audio track: singular.
  await chooseImages([rawImg("plain.bin", 20), text("plain.cue", 'FILE "plain.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')]);
  await expect(dialog().getByTestId("upload-skipped").getByText(/plain\.cue/), "data-only cue: set aside");
  check((await dialog().getByTestId("cue-note").count()) === 0, "data-only cue: no note about audio");
  await closeDialog();
  // (the image was renamed after the cue was written: the one called as the cue is)
  await chooseImages([rawImg("renamed.bin", 20), text("renamed.cue", 'FILE "ORIGINAL.BIN" BINARY\n  TRACK 01 MODE1/2352\n  TRACK 02 AUDIO\n')]);
  await expect(dialog().getByTestId("cue-note").getByText(/This disc has 1 audio track:/), "a cue naming another file: matched by its own name, one audio track said");
  await closeDialog();

  // CloneCD: .img + .ccd + .sub. The .img is a CD by its content, called .BIN.
  from = requests.length;
  await goTop("floppy");
  await chooseImages([rawImg("clone.img", 25), text("clone.ccd", "[CloneCD]\r\nVersion=3\r\n"), { name: "clone.sub", mimeType: "application/octet-stream", buffer: Buffer.alloc(25 * 96) }]);
  check((await queue().locator("li").count()) === 1, "CloneCD: one row, the image");
  check((await kindSelect().inputValue()) === "cdrom", "CloneCD: a .img that begins as a raw sector is taken for a CD image, also among the floppies");
  check((await nameInput().inputValue()) === "CLONE.BIN", `CloneCD: it is called .BIN (${await nameInput().inputValue()})`);
  await expect(queue().getByText("57.4 KB → CD-ROM"), "CloneCD: it goes to the CD images");
  await expect(dialog().getByTestId("upload-skipped").getByText("Not needed, not uploaded: clone.ccd, clone.sub."), "CloneCD: .ccd and .sub are set aside");
  await uploadButton().click();
  await gone(dialog(), "CloneCD: uploaded");
  check(putsOf(from).join() === "cdrom/CLONE.BIN", `CloneCD: only the image was sent, as cdrom/CLONE.BIN (${putsOf(from).join(" ")})`);
  // a .img of that size without the sync bytes stays what its size says
  await chooseImages(img("notcd.img", 1474560));
  check((await kindSelect().inputValue()) === "floppy" && (await nameInput().inputValue()) === "NOTCD.IMG", "a .img that does not begin as a raw sector is no CD image");
  await closeDialog();
  await goTop("cdrom");

  // A cue with one file per track: only the data track's file is the disc.
  const cueMulti = ['FILE "Multi (Track 1).bin" BINARY', "  TRACK 01 MODE1/2352", "    INDEX 01 00:00:00",
    'FILE "Multi (Track 2).bin" BINARY', "  TRACK 02 AUDIO", "    INDEX 00 00:00:00", "    INDEX 01 00:02:00",
    'FILE "Multi (Track 3).bin" BINARY', "  TRACK 03 AUDIO", "    INDEX 01 00:00:00"].join("\n");
  from = requests.length;
  await chooseImages([
    { name: "Multi (Track 2).bin", mimeType: "application/octet-stream", buffer: Buffer.alloc(40 * RAW, 3) },
    rawImg("Multi (Track 1).bin", 30),
    { name: "Multi (Track 3).bin", mimeType: "application/octet-stream", buffer: Buffer.alloc(50 * RAW, 4) },
    text("Multi.cue", cueMulti),
  ]);
  await expect(dialog().getByTestId("cue-note").getByText(/The cue names 3 files, one per track: only this one, the data track, is the disc\. The others are not uploaded\./), "multi-file cue: the row says only the data track is the disc");
  await expect(dialog().getByTestId("cue-note").getByText(/This disc has 2 audio tracks/), "multi-file cue: the audio tracks are said too");
  check((await queue().locator("li").count()) === 1, "multi-file cue: one row, the data track's file");
  check(await dialog().getByTestId("queued-Multi (Track 1).bin").isVisible(), "multi-file cue: it is track 1's file");
  await expect(dialog().getByTestId("upload-skipped").getByText("Not uploaded, tracks that are not the disc's data: Multi (Track 2).bin, Multi (Track 3).bin."), "multi-file cue: the other bins are left out, and said");
  check((await dialog().getByTestId("upload-problem").count()) === 0, "multi-file cue: the audio bins are not shown as bad files");
  await shot(page, "34-cd-multi-cue");
  await nameInput().fill("MULTI.BIN");
  await uploadButton().click();
  await expect(row("cdrom/MULTI.BIN"), "multi-file cue: the data track is uploaded");
  check(putsOf(from).join() === "cdrom/MULTI.BIN", `multi-file cue: nothing else was sent (${putsOf(from).join(" ")})`);
  // an audio disc: nothing of it is uploaded
  await chooseImages([text("music.cue", 'FILE "music.bin" BINARY\n  TRACK 01 AUDIO\n  TRACK 02 AUDIO\n'), { name: "music.bin", mimeType: "application/octet-stream", buffer: Buffer.alloc(20 * RAW, 9) }]);
  await expect(dialog().getByTestId("upload-skipped").getByText("music.cue: an audio disc, with no data track. The drive has no CD audio."), "audio-only cue: said");
  await expect(dialog().getByText("No files left to upload."), "audio-only cue: nothing to upload");
  check(await uploadButton().isDisabled(), "audio-only cue: upload disabled");
  await closeDialog();
  // a cue alone
  await chooseImages(text("alone.cue", cueAudio));
  await expect(dialog().getByTestId("upload-skipped").getByText(/Not needed, not uploaded: alone\.cue/), "a cue alone: set aside, nothing to upload");
  check(await uploadButton().isDisabled(), "a cue alone: upload disabled");
  await closeDialog();

  // A .bin that is no raw dump: a plain image when it is whole 2048-byte sectors, else its size is the problem.
  await chooseImages(img("plain2048.bin", 20 * SECTOR));
  check((await kindSelect().inputValue()) === "cdrom" && (await nameInput().inputValue()) === "PLAIN204.ISO", `a .bin of whole 2048-byte sectors without sync bytes is a plain image, called .ISO (${await nameInput().inputValue()})`);
  check(!(await uploadButton().isDisabled()), "and can be uploaded");
  await closeDialog();
  await chooseImages(img("nosync.bin", 20 * RAW));
  await expect(dialog().getByTestId("upload-problem").getByText(/does not start as a raw dump \(2352-byte sectors\) does/), "a .bin of a raw dump's size without the sync bytes: problem shown");
  check(await uploadButton().isDisabled(), "upload disabled for it");
  await closeDialog();
  await chooseImages(img("odd.bin", 20 * RAW + 100));
  await expect(dialog().getByTestId("upload-problem").getByText(/not a whole number of 2048-byte sectors, nor of a raw dump's 2352-byte ones/), "a .bin of neither size: problem shown");
  check(await uploadButton().isDisabled(), "upload disabled for it");
  await closeDialog();
  await chooseImages(rawImg("short.bin", 16));
  await expect(dialog().getByTestId("upload-problem").getByText("Too small for a raw CD image (39 KB at least)."), "a raw dump of 16 sectors: too small");
  await closeDialog();
  // The board's own rules.
  rr = await direct("PUT", "/api/images/cdrom/R17.BIN", 17 * RAW);
  check(rr[0] === 200, "17 sectors of 2352 bytes are taken (200)");
  rr = await direct("PUT", "/api/images/cdrom/R16.BIN", 16 * RAW);
  check(rr[0] === 400 && rr[1].error === "Not the size of a CD image", `16 sectors of 2352 bytes are refused (400: ${rr[1].error})`);
  rr = await direct("PUT", "/api/images/cdrom/RODD.BIN", 20 * RAW + 100);
  check(rr[0] === 400 && rr[1].error === "Not the size of a CD image", "a size of neither kind is refused (400)");
  rr = await direct("PUT", "/api/images/cdrom/P2048.BIN", 20 * SECTOR);
  check(rr[0] === 200, "a .BIN name with a plain image's size is taken: the name does not decide (200)");
  rr = await direct("PUT", "/api/images/cdrom/RAWSIZE.ISO", 20 * RAW);
  check(rr[0] === 200, "and an .ISO name with a raw dump's size (200)");
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/RAWSIZE.ISO" });
  check(rr[0] === 400 && /not a CD image/.test(rr[1].error), `the drive refuses a file of a raw dump's size that does not begin as one (400: ${rr[1].error})`);
  rr = await json("PUT", "/api/drive/e", { image: "cdrom/P2048.BIN" });
  check(rr[0] === 200, "the drive takes a plain image called .BIN (200)");
  await json("PUT", "/api/drive/e", { image: null });
  rr = await put("/api/images/cdrom/RAWOK.ISO", rawImg("x", 20).buffer);
  check(rr[0] === 200 && (await json("PUT", "/api/drive/e", { image: "cdrom/RAWOK.ISO" }))[0] === 200, "the drive takes a raw dump called .ISO (200)");
  await json("PUT", "/api/drive/e", { image: null });
  rr = await direct("PUT", "/api/images/hdd/WRONG.BIN", 2064384);
  check(rr[0] === 400, "a .BIN name under hdd is refused (400)");
  rr = await direct("PUT", "/api/images/cdrom/STILL.IMG", 20 * RAW);
  check(rr[0] === 400, "cdrom/X.IMG is still refused (400)");
  // Rename between .ISO and .BIN.
  rr = await json("POST", "/api/move", { from: "cdrom/R17.BIN", to: "cdrom/R17.ISO" });
  check(rr[0] === 200 && (await hasImage("cdrom/R17.ISO")), "the API renames a CD image from .BIN to .ISO");
  rr = await json("POST", "/api/move", { from: "cdrom/R17.ISO", to: "cdrom/GAMES/R17.BIN" });
  check(rr[0] === 200 && (await hasImage("cdrom/GAMES/R17.BIN")), "and moves it into a folder under the other ending");
  rr = await json("POST", "/api/move", { from: "cdrom/GAMES/R17.BIN", to: "cdrom/GAMES/R17.IMG" });
  check(rr[0] === 400, "but not to .IMG (400)");
  await row("cdrom/WOLF3D.BIN").getByRole("button", { name: "Rename WOLF3D.BIN" }).click();
  await expect(dialog().getByText(/An 8\.3 name ending in \.ISO or \.BIN/), "rename: says both endings");
  await dialog().locator("#name-field").fill("wolf");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(row("cdrom/WOLF.BIN"), "rename without an ending: a .BIN stays .BIN");
  await row("cdrom/WOLF.BIN").getByRole("button", { name: "Rename WOLF.BIN" }).click();
  await dialog().locator("#name-field").fill("WOLF.ISO");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(row("cdrom/WOLF.ISO"), "rename: .BIN to .ISO from the page");
  await row("cdrom/WOLF.ISO").getByRole("button", { name: "Rename WOLF.ISO" }).click();
  await dialog().locator("#name-field").fill("WOLF.IMG");
  await expect(dialog().getByText("CD image names end in .ISO or .BIN"), "rename: .IMG is refused, both endings named");
  await dialog().locator("#name-field").fill("WOLF3D.BIN");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(row("cdrom/WOLF3D.BIN"), "rename: .ISO to .BIN from the page");
  // A folder is deleted with the .BIN in it.
  rr = await json("DELETE", "/api/folders/cdrom/GAMES?recursive=1");
  check(rr[0] === 200 && !(await hasImage("cdrom/GAMES/R17.BIN")) && !(await hasImage("cdrom/GAMES/QUAKE.ISO")), "a folder is deleted with the .ISO and the .BIN in it");
  rr = await json("POST", "/api/folders", { path: "cdrom/GAMES" });
  check(rr[0] === 200, "(the folder is made again for what follows)");
  await put("/api/images/cdrom/GAMES/QUAKE.ISO", Buffer.alloc(17 * SECTOR));

  // Rename: the name ends in .ISO.
  await row("cdrom/DRIVERS.ISO").getByRole("button", { name: "Rename DRIVERS.ISO" }).click();
  await expect(dialog().getByText(/An 8\.3 name ending in \.ISO/), "rename: says the name ends in .ISO");
  await dialog().locator("#name-field").fill("DRV.IMG");
  await expect(dialog().getByText("CD image names end in .ISO"), "rename: .IMG is refused for a CD image");
  await dialog().locator("#name-field").fill("drv");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(row("cdrom/DRV.ISO"), "renamed: .ISO was added to the name");
  rr = await json("POST", "/api/move", { from: "cdrom/DRV.ISO", to: "cdrom/DRV.IMG" });
  check(rr[0] === 400, "the API refuses a CD image renamed to .IMG (400)");
  rr = await json("POST", "/api/move", { from: "cdrom/DRV.ISO", to: "hdd/DRV.IMG" });
  check(rr[0] === 400, "a CD image does not move to hdd (400)");
  rr = await json("POST", "/api/move", { from: "hdd/WORK.IMG", to: "cdrom/WORK.ISO" });
  check(rr[0] === 400, "nor a hard disk image to cdrom (400)");
  rr = await json("POST", "/api/move", { from: "cdrom/GAMES", to: "floppy/GAMES" });
  check(rr[0] === 400, "nor a folder of CD images to floppy (400)");

  // New folder under CD-ROM, move into it (several things at once), delete.
  await page.getByRole("button", { name: "New folder" }).click();
  await expect(dialog().getByText("CD-ROM", { exact: true }), "new folder: says it goes under CD-ROM");
  await dialog().locator("#name-field").fill("tools");
  await dialog().getByRole("button", { name: "Make folder" }).click();
  await expect(folderRow("cdrom/TOOLS").getByText("empty"), "new folder under CD-ROM is listed");
  check((await boardState()).folders.includes("cdrom/TOOLS"), "and is in the state as cdrom/TOOLS");
  await box("DRV.ISO").check();
  await box("MYGAME.ISO").check();
  await page.getByTestId("selection").getByRole("button", { name: "Move to…" }).click();
  await expect(dialog().getByTestId("move-target").getByText("CD-ROM", { exact: true }), "move: the walk starts at CD-ROM");
  await dialog().getByTestId("move-picker").getByRole("button", { name: "TOOLS" }).click();
  await dialog().getByRole("button", { name: "Move here" }).click();
  await expect(page.getByText("2 items moved to CD-ROM / TOOLS"), "two CD images moved into the folder");
  await expect(folderRow("cdrom/TOOLS").getByText("2 images"), "the folder now holds two images");
  check((await hasImage("cdrom/TOOLS/DRV.ISO")) && (await hasImage("cdrom/TOOLS/MYGAME.ISO")), "both are in the state under cdrom/TOOLS");
  await folderRow("cdrom/TOOLS").getByRole("button", { name: "Rename TOOLS" }).click();
  await dialog().locator("#name-field").fill("util");
  await dialog().getByRole("button", { name: "Rename", exact: true }).click();
  await expect(folderRow("cdrom/UTIL"), "the folder of CD images is renamed");
  await folderRow("cdrom/UTIL").getByRole("link").click();
  await expect(row("cdrom/UTIL/DRV.ISO"), "its images came with it");
  await row("cdrom/UTIL/DRV.ISO").getByRole("button", { name: /Delete/ }).click();
  await expect(alertDialog().getByText(/The CD image \(18 MB\) is deleted/), "delete: says it is a CD image");
  await alertDialog().getByRole("button", { name: "Delete" }).click();
  await gone(row("cdrom/UTIL/DRV.ISO"), "CD image deleted");
  await goTop("cdrom");
  await folderRow("cdrom/UTIL").getByRole("button", { name: "Delete UTIL" }).click();
  await expect(alertDialog().getByText(/with the 1 image in it/), "delete folder: says what is in it");
  await alertDialog().getByRole("button", { name: "Delete everything" }).click();
  await gone(folderRow("cdrom/UTIL"), "the folder of CD images is deleted with its image");
  check(!(await hasImage("cdrom/UTIL/MYGAME.ISO")), "and the image in it is gone from the state");

  // Nothing there: the hint says where CD images come from.
  for (const im of (await boardState()).images.filter((x) => x.dir === "cdrom")) await json("DELETE", `/api/images/${im.id}`);
  await json("DELETE", "/api/folders/cdrom/GAMES");
  await expect(page.getByTestId("no-images").getByText("No CD images. Put .ISO or .BIN files in CDROM on the SD card, or upload them here (a .cue is not needed)."), "empty CD-ROM list: says where CD images come from");
  await page.goto(BASE + "/#/drives");
  await cdDrive().getByRole("button", { name: "Insert…" }).click();
  await expect(dialog().getByText(/No free CD image\. Put \.ISO or \.BIN files in CDROM on the SD card/), "empty CD picker: the same hint");
  await page.keyboard.press("Escape");
  await mock("reset=1");

  // ---- Phone width and dark mode ---------------------------------------------
  step = "phone/dark";
  console.log("Phone width, dark mode");
  const phone = await browser.newContext({ viewport: { width: 375, height: 740 }, colorScheme: "dark", deviceScaleFactor: 2 });
  const p2 = await phone.newPage();
  p2.on("console", (m) => {
    if (m.type() === "error" || m.type() === "warning") problems.push(`[phone] console ${m.type()}: ${m.text()}`);
  });
  p2.on("pageerror", (e) => problems.push(`[phone] page error: ${e.message}`));
  for (const [hash, name, probe] of [
    ["#/drives", "20-phone-drives", "drive-a"],
    ["#/images/hdd", "21-phone-images", "image-hdd/GAMES.IMG"],
    ["#/images/cdrom", "21b-phone-cd-images", "image-cdrom/FD14LIVE.ISO"],
    ["#/browse/hdd/GAMES.IMG/GAMES", "22-phone-browse", "entry-KEEN"],
    ["#/settings", "24-phone-settings", "setting-scale"],
  ]) {
    await p2.goto(BASE + "/" + hash);
    await p2.getByTestId(probe).waitFor();
    const overflow = await p2.evaluate(() => document.documentElement.scrollWidth - window.innerWidth);
    check(overflow <= 0, `${hash}: no horizontal page scroll at 375 px (${overflow})`);
    await shot(p2, name);
  }
  const bg = await p2.evaluate(() => getComputedStyle(document.body).backgroundColor);
  check(bg === "rgb(19, 21, 25)", `dark colours with prefers-color-scheme: dark (${bg})`);
  await p2.getByRole("link", { name: "Images", exact: true }).click();
  await p2.getByRole("button", { name: "Create hard disk" }).click();
  await p2.getByRole("dialog").waitFor();
  await shot(p2, "23-phone-create");

  // ---- Whole run -------------------------------------------------------------
  step = "summary";
  console.log("Whole run");
  const foreign = [...new Set(requests.map((q) => q.split(" ")[1]).filter((u) => !u.startsWith(BASE + "/") && !u.startsWith("data:")))];
  check(foreign.length === 0, `no request left the board (${foreign.join(", ") || "none"})`);
  const statics = [...new Set(requests.map((q) => q.split(" ")[1]).filter((u) => !u.includes("/api/") && !u.includes("/mock/") && !u.startsWith("data:")))];
  check(statics.sort().join() === [`${BASE}/`, `${BASE}/app.css`, `${BASE}/app.js`].join(), `static files fetched: ${statics.map((u) => u.slice(BASE.length)).join(" ")}`);
  // 4xx answers (and the 500 of the failed part) provoked on purpose are logged by
  // Chrome as console errors.
  const real = problems.filter((t) => !/Failed to load resource: the server responded with a status of (400|404|409|413|500|507)/.test(t));
  check(real.length === 0, `no console errors or warnings (${problems.length - real.length} expected 4xx and 500 network lines ignored)`);
  for (const t of real) console.log("       " + t);
} catch (e) {
  failed = true;
  console.log(`  FAIL exception in step "${step}": ${e.stack ?? e}`);
} finally {
  await browser.close();
  server.kill();
  rmSync(TMP, { recursive: true, force: true });
}
console.log(failed ? "\nE2E FAILED" : "\nE2E passed");
process.exit(failed ? 1 : 0);
