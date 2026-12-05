/*
 * On-screen disk menu, opened with Ctrl+Alt+F12 (see diskmgr.h).
 *
 * It runs on the emulator's task, so the PC stands still while it is open:
 * pc_step() is simply not called, and the time spent here is taken out of
 * the PC's clock.  It draws text with the VGA font into the emulator's own
 * 800x600 picture and pushes it with lcd_draw_lines(); the display task is
 * kept out meanwhile (overlay_vga_lock()), and the pixels under the window
 * are put back when it closes.
 *
 * Keys come from usb_input.c (or dmconsole.c) through kbd_event(): the hot
 * key and everything pressed while the menu is open are kept from the guest.
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_log.h"

#include "../../pc.h"
#include "common.h"
#include "diskmgr.h"
#include "settings.h"

void lcd_draw_lines(const void *fb, int x, int y, int w, int h);
#ifdef USE_LCD_HDMI_LT8912B
/* lcd_hdmi_lt8912b.c: the window must be on show whatever part of the
   picture a scaled view shows; and a view the user has just chosen is
   taken up here, the display task being kept out while the menu is open */
void lcd_view_hold(int x, int y, int w, int h);
int lcd_view_sync(void);
/* the drive panel beside the picture: drawn from here while the menu is
   open (an image put in a drive, the panel turned off or on) */
void lcd_panel_poll(void);
#else
#define lcd_view_hold(x, y, w, h) ((void) 0)
#define lcd_view_sync() 0
#define lcd_panel_poll() ((void) 0)
#endif
extern const uint8_t vgafont16[256 * 16];

/* Linux input key codes, as usb_input.c sends them */
enum {
	K_ESC = 1, K_MINUS = 12, K_BACKSPACE = 14, K_TAB = 15, K_ENTER = 28,
	K_LCTRL = 29, K_LSHIFT = 42, K_RSHIFT = 54, K_LALT = 56, K_SPACE = 57,
	K_F12 = 88, K_KPENTER = 96, K_RCTRL = 97, K_RALT = 100, K_HOME = 102,
	K_UP = 103, K_PGUP = 104, K_LEFT = 105, K_RIGHT = 106, K_END = 107,
	K_DOWN = 108, K_PGDN = 109,
};

#define COLS 64
#define ROWS 22
#define WIN_W (COLS * 8)
#define WIN_H (ROWS * 16)
#define WIN_X ((LCD_WIDTH - WIN_W) / 2)
#define WIN_Y ((LCD_HEIGHT - WIN_H) / 2)

/* colour pairs (RGB565 text, background) */
enum { C_TEXT, C_SEL, C_TITLE, C_DIM, C_FRAME, C_BAR, C_NCOLORS };
static const uint16_t colors[C_NCOLORS][2] = {
	[C_TEXT]  = { 0xC618, 0x0010 },   /* light grey on dark blue */
	[C_SEL]   = { 0x0000, 0x07FF },   /* black on cyan */
	[C_TITLE] = { 0xFFE0, 0x0010 },   /* yellow */
	[C_DIM]   = { 0x7BEF, 0x0010 },   /* grey */
	[C_FRAME] = { 0xFFFF, 0x0010 },   /* white */
	[C_BAR]   = { 0x07E0, 0x0010 },   /* green */
};

static uint16_t *ov_fb;         /* the emulator's picture */
static uint16_t *ov_saved;      /* what was under the window */
/* (in PSRAM: internal RAM is short, and this is only used with the PC paused) */
static uint8_t (*ov_ch)[COLS], (*ov_col)[COLS];
static QueueHandle_t ov_keys;
static int ov_ready;             /* overlay_init() got its memory */
static SemaphoreHandle_t ov_vga_mutex;
static volatile int ov_open;
static uint8_t key_down[256 / 8], key_swallowed[256 / 8];
static dm_image_t *ov_images;
static dm_folder_t *ov_folders;
static int ov_nimages, ov_nfolders;
static int ov_cut;      /* the lists are not everything on the card */
static int ov_shift;
static int ov_push_all;     /* show() sends the whole picture, not only the window */

int overlay_is_open(void)
{
	return ov_open;
}

void overlay_vga_lock(void)
{
	if (ov_vga_mutex)
		xSemaphoreTake(ov_vga_mutex, portMAX_DELAY);
}

void overlay_vga_unlock(void)
{
	if (ov_vga_mutex)
		xSemaphoreGive(ov_vga_mutex);
}

/* ---- keys ---- */

static int bit(const uint8_t *map, int k)
{
	return map[k >> 3] >> (k & 7) & 1;
}

static void setbit(uint8_t *map, int k, int v)
{
	if (v)
		map[k >> 3] |= 1 << (k & 7);
	else
		map[k >> 3] &= ~(1 << (k & 7));
}

int overlay_key_event(int is_down, int code)
{
	static const uint8_t mods[] = { K_LCTRL, K_RCTRL, K_LALT, K_RALT, K_LSHIFT, K_RSHIFT };
	if (code < 0 || code > 255 || !ov_keys)
		return 0;
	if (ov_open) {
		uint16_t ev = code | (is_down ? 0x8000 : 0);
		setbit(key_down, code, is_down);
		setbit(key_swallowed, code, is_down);
		xQueueSend(ov_keys, &ev, 0);
		return 1;
	}
	if (!is_down && bit(key_swallowed, code)) {
		/* the release of a key the guest never saw pressed */
		setbit(key_swallowed, code, 0);
		setbit(key_down, code, 0);
		return 1;
	}
	if (is_down && code == K_F12 &&
	    (bit(key_down, K_LCTRL) || bit(key_down, K_RCTRL)) &&
	    (bit(key_down, K_LALT) || bit(key_down, K_RALT))) {
		/* the guest saw Ctrl and Alt go down: let it see them go up */
		for (size_t i = 0; i < sizeof(mods); i++) {
			if (bit(key_down, mods[i])) {
				ps2_put_keycode(globals.kbd, 0, mods[i]);
				setbit(key_swallowed, mods[i], 1);
			}
		}
		setbit(key_swallowed, K_F12, 1);
		xQueueReset(ov_keys);
		ov_open = 1;
		diskmgr_request_overlay();
		return 1;
	}
	setbit(key_down, code, is_down);
	return 0;
}

void kbd_event(int is_down, int code)
{
	if (overlay_key_event(is_down, code))
		return;
	if (globals.kbd)
		ps2_put_keycode(globals.kbd, is_down, code);
}

/* The next key pressed, or 0 after timeout_ms.  Requests of other tasks
   (the web server) are served while waiting. */
static int getkey(int timeout_ms)
{
	static int held, repeat_at;
	int64_t end = esp_timer_get_time() + timeout_ms * 1000LL;
	for (;;) {
		uint16_t ev;
		diskmgr_serve();
		/* (a light that was on goes out, an image changed from the web
		   page shows: nothing else draws the panel while the menu is open) */
		lcd_panel_poll();
		if (xQueueReceive(ov_keys, &ev, pdMS_TO_TICKS(30)) == pdTRUE) {
			int code = ev & 0xff;
			if (code == K_LSHIFT || code == K_RSHIFT)
				ov_shift = ev >> 15;
			if (!(ev & 0x8000)) {
				if (code == held)
					held = 0;
				continue;
			}
			held = code;
			repeat_at = (int) (esp_timer_get_time() / 1000) + 400;
			return code;
		}
		int now = (int) (esp_timer_get_time() / 1000);
		if (held && now - repeat_at >= 0 &&
		    (held == K_UP || held == K_DOWN || held == K_LEFT || held == K_RIGHT ||
		     held == K_BACKSPACE || held == K_PGUP || held == K_PGDN)) {
			repeat_at = now + 60;
			return held;
		}
		if (esp_timer_get_time() >= end)
			return 0;
	}
}

/* the character a key types into a name field, or 0 */
static int key_char(int code)
{
	static const char row1[] = "1234567890", row2[] = "QWERTYUIOP",
		row3[] = "ASDFGHJKL", row4[] = "ZXCVBNM";
	if (code >= 2 && code <= 11)
		return ov_shift ? 0 : row1[code - 2];
	if (code >= 16 && code <= 25)
		return row2[code - 16];
	if (code >= 30 && code <= 38)
		return row3[code - 30];
	if (code >= 44 && code <= 50)
		return row4[code - 44];
	if (code == K_MINUS)
		return ov_shift ? '_' : '-';
	return 0;
}

/* ---- drawing ---- */

static void clear(void)
{
	memset(ov_ch, ' ', ROWS * COLS);
	memset(ov_col, C_TEXT, ROWS * COLS);
}

static void put(int row, int col, int color, const char *s)
{
	for (; *s && col < COLS; s++, col++) {
		if (row >= 0 && row < ROWS && col >= 0) {
			ov_ch[row][col] = *s;
			ov_col[row][col] = color;
		}
	}
}

static void putf(int row, int col, int color, const char *fmt, ...)
{
	char buf[COLS * 2];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	put(row, col, color, buf);
}

/* a whole line inside the frame, padded, for the selection bar */
static void line(int row, int color, const char *fmt, ...)
{
	char buf[COLS * 2];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	int n = strlen(buf);
	for (int c = 2; c < COLS - 2; c++) {
		ov_ch[row][c] = c - 2 < n ? buf[c - 2] : ' ';
		ov_col[row][c] = color;
	}
}

static void frame(const char *title, const char *keys)
{
	clear();
	for (int c = 0; c < COLS; c++) {
		ov_ch[0][c] = ov_ch[ROWS - 1][c] = 0xCD;
		ov_col[0][c] = ov_col[ROWS - 1][c] = C_FRAME;
	}
	for (int r = 0; r < ROWS; r++) {
		ov_ch[r][0] = ov_ch[r][COLS - 1] = 0xBA;
		ov_col[r][0] = ov_col[r][COLS - 1] = C_FRAME;
	}
	ov_ch[0][0] = 0xC9;
	ov_ch[0][COLS - 1] = 0xBB;
	ov_ch[ROWS - 1][0] = 0xC8;
	ov_ch[ROWS - 1][COLS - 1] = 0xBC;
	putf(0, (COLS - (int) strlen(title) - 2) / 2, C_TITLE, " %s ", title);
	putf(ROWS - 1, (COLS - (int) strlen(keys) - 2) / 2, C_FRAME, " %s ", keys);
}

static void show(void)
{
	for (int r = 0; r < ROWS; r++) {
		for (int y = 0; y < 16; y++) {
			uint16_t *p = ov_fb + (WIN_Y + r * 16 + y) * LCD_WIDTH + WIN_X;
			for (int c = 0; c < COLS; c++) {
				uint8_t bits = vgafont16[ov_ch[r][c] * 16 + y];
				uint16_t fg = colors[ov_col[r][c]][0], bg = colors[ov_col[r][c]][1];
				for (int x = 0; x < 8; x++)
					*p++ = bits & (0x80 >> x) ? fg : bg;
			}
		}
	}
	/* another view (the menu's own setting, or one from the web page):
	   the frame is black, all of the picture goes out again */
	if (lcd_view_sync() || ov_push_all)
		lcd_draw_lines(ov_fb, 0, 0, LCD_WIDTH, LCD_HEIGHT);
	else
		lcd_draw_lines(ov_fb, WIN_X, WIN_Y, WIN_W, WIN_H);
	ov_push_all = 0;
	lcd_panel_poll();
}

static void fmt_size(int64_t size, char *out, size_t n)
{
	if (size >= 1024LL * 1024 * 1024)
		snprintf(out, n, "%.1f GB", size / (1024.0 * 1024 * 1024));
	else if (size >= 10 * 1024 * 1024)
		snprintf(out, n, "%d MB", (int) (size / (1024 * 1024)));
	else if (size >= 1024 * 1024)
		snprintf(out, n, "%.2f MB", size / (1024.0 * 1024));
	else
		snprintf(out, n, "%d KB", (int) (size / 1024));
}

/* "GAMES.IMG  (SD card)" for a path */
static void describe(const char *path, char *out, size_t n)
{
	char id[DM_ID_MAX];
	if (!path[0])
		snprintf(out, n, "-- empty --");
	else if (diskmgr_path_to_id(path, id) != DM_OK)
		snprintf(out, n, "%s", path);
	else if (diskmgr_is_builtin(path))
		snprintf(out, n, "%-14s built-in", strchr(id, '/') + 1);
	else
		snprintf(out, n, "%-14s SD card", strchr(id, '/') + 1);
}

/* ---- dialogs ---- */

static void message(const char *title, const char *l1, const char *l2)
{
	frame(title, "Enter OK");
	put(8, 4, C_TEXT, l1);
	if (l2)
		put(10, 4, C_TEXT, l2);
	show();
	for (;;) {
		int k = getkey(1000);
		if (k == K_ENTER || k == K_KPENTER || k == K_ESC || k == K_SPACE)
			return;
	}
}

static int confirm(const char *title, const char *l1, const char *l2)
{
	int yes = 0;
	for (;;) {
		frame(title, "Left/Right choose   Enter select   Esc cancel");
		put(7, 4, C_TEXT, l1);
		if (l2)
			put(9, 4, C_TEXT, l2);
		put(13, 20, yes ? C_TEXT : C_SEL, "  No  ");
		put(13, 36, yes ? C_SEL : C_TEXT, "  Yes  ");
		show();
		int k = getkey(1000);
		if (k == K_LEFT || k == K_RIGHT || k == K_TAB)
			yes = !yes;
		else if (k == K_ESC)
			return 0;
		else if (k == K_ENTER || k == K_KPENTER)
			return yes;
	}
}

/*
 * The image picker goes through the card's folders.  A place is "" (the
 * top: the built-in images and what lies in FLOPPY, HDD or CDROM itself) or a
 * folder's id ("hdd/DOS").  What it shows there, in pick_idx: the way out
 * (PICK_EMPTY at the top, PICK_UP in a folder), the folders (PICK_FOLDER +
 * their index), the images (their index).
 */
#define PICK_EMPTY (-1)
#define PICK_UP (-2)
#define PICK_FOLDER 10000
static int pick_idx[DM_MAX_IMAGES + DM_MAX_FOLDERS + 1];

/* the place an image or a folder is in */
static void pick_parent(const char *id, char *out /* DM_ID_MAX */)
{
	strlcpy(out, id, DM_ID_MAX);
	char *slash = strrchr(out, '/');
	if (slash)
		*slash = 0;
	if (!strchr(out, '/'))
		out[0] = 0;     /* "floppy", "hdd", "cdrom", "builtin": the top */
}

static const char *pick_name(int i)
{
	const char *id = i >= PICK_FOLDER ? ov_folders[i - PICK_FOLDER].id : ov_images[i].id;
	return strrchr(id, '/') + 1;
}

static void pick_sort(int *idx, int n)
{
	for (int i = 1; i < n; i++) {
		int v = idx[i], j = i;
		for (; j > 0 && strcasecmp(pick_name(idx[j - 1]), pick_name(v)) > 0; j--)
			idx[j] = idx[j - 1];
		idx[j] = v;
	}
}

static int pick_fill(int kind, const char *where)
{
	const char *top = kind == DM_FLOPPY ? "floppy/" : kind == DM_CD ? "cdrom/" : "hdd/";
	char parent[DM_ID_MAX];
	int n = 0, first;
	pick_idx[n++] = where[0] ? PICK_UP : PICK_EMPTY;
	first = n;
	for (int i = 0; i < ov_nfolders; i++) {
		if (strncmp(ov_folders[i].id, top, strlen(top)) != 0)
			continue;
		pick_parent(ov_folders[i].id, parent);
		if (strcmp(parent, where) == 0)
			pick_idx[n++] = PICK_FOLDER + i;
	}
	pick_sort(pick_idx + first, n - first);
	first = n;
	for (int i = 0; i < ov_nimages; i++) {
		if (ov_images[i].kind != kind)
			continue;
		pick_parent(ov_images[i].id, parent);
		if (strcmp(parent, where) == 0)
			pick_idx[n++] = i;
	}
	pick_sort(pick_idx + first, n - first);
	return n;
}

/* An image for a drive.  1: the drive was changed (a hard disk: the PC resets) */
static int pick_image(int drive)
{
	int kind = diskmgr_drive_kind(drive);
	int n, sel = 0, top = 0;
	char cur[DM_PATH_MAX], title[40], text[DM_ID_MAX + 16], size[16];
	char where[DM_ID_MAX] = "", from[DM_ID_MAX];
	const int visible = ROWS - 7;

	ov_nimages = diskmgr_list(ov_images, DM_MAX_IMAGES, ov_folders, &ov_nfolders, &ov_cut);
	diskmgr_drive_path(drive, cur);
	/* it opens where the drive's image is, on that image */
	for (int i = 0; i < ov_nimages; i++)
		if (ov_images[i].kind == kind && strcasecmp(ov_images[i].path, cur) == 0)
			pick_parent(ov_images[i].id, where);
	n = pick_fill(kind, where);
	for (int i = 0; i < n; i++)
		if (pick_idx[i] >= 0 && pick_idx[i] < PICK_FOLDER &&
		    strcasecmp(ov_images[pick_idx[i]].path, cur) == 0)
			sel = i;
	if (kind == DM_CD)
		snprintf(title, sizeof(title), "Disc for the CD-ROM drive");
	else
		snprintf(title, sizeof(title), "Image for drive %c:", 'A' + drive);
	for (;;) {
		if (sel < top)
			top = sel;
		if (sel >= top + visible)
			top = sel - visible + 1;
		frame(title, where[0] ? "Up/Down move   Enter select   Backspace folder up   Esc back"
		      : "Up/Down move   Enter select   Esc back");
		if (where[0]) {
			/* "hdd/DOS/GAMES" as DOS would write it */
			snprintf(text, sizeof(text), "SD card: %s", where);
			for (char *p = text + 9; *p; p++)
				*p = *p == '/' ? '\\' : toupper((unsigned char) *p);
			put(2, 3, C_TITLE, text);
		} else if (ov_cut) {
			put(2, 3, C_TITLE, "Too many images or folders on the card: not all are listed");
		} else {
			put(2, 3, C_TITLE, kind == DM_FLOPPY ? "Built-in images, and FLOPPY on the SD card"
			    : kind == DM_CD ? "CD images (.ISO, .BIN) in CDROM on the SD card"
			    : "Built-in images, and HDD on the SD card");
		}
		for (int r = 0; r < visible && top + r < n; r++) {
			int i = pick_idx[top + r];
			int color = top + r == sel ? C_SEL : C_TEXT;
			if (i == PICK_EMPTY) {
				line(3 + r, color, " -- empty --");
				continue;
			}
			if (i == PICK_UP) {
				line(3 + r, color, " ..             <UP>");
				continue;
			}
			if (i >= PICK_FOLDER) {
				line(3 + r, color, " %-14.14s <DIR>", pick_name(i));
				continue;
			}
			dm_image_t *im = &ov_images[i];
			fmt_size(im->size, size, sizeof(size));
			snprintf(text, sizeof(text), " %-14.14s %9s  %-8s", im->name, size,
				 im->builtin ? "built-in" : "SD card");
			if (im->in_use == 'a' + DM_CDROM)
				strlcat(text, "  in the drive", sizeof(text));
			else if (im->in_use)
				snprintf(text + strlen(text), sizeof(text) - strlen(text),
					 "  in %c:", im->in_use - 32);
			else if (im->busy)
				strlcat(text, "  busy", sizeof(text));
			if (top + r != sel && (im->busy || (im->in_use && im->in_use != 'a' + drive)))
				color = C_DIM;
			line(3 + r, color, "%s", text);
		}
		if (n == 1 && where[0])
			put(5, 4, C_DIM, "Nothing in this folder.");
		else if (n == 1)
			put(5, 4, C_DIM, kind == DM_FLOPPY ? "No floppy images. Put them in FLOPPY on the SD card"
				: kind == DM_CD ? "No CD images. Put .ISO or .BIN files in CDROM on the SD card"
				: "No hard disk images. Put them in HDD on the SD card");
		if (n > visible)
			putf(ROWS - 3, 4, C_DIM, "%d of %d", sel + 1, n);
		show();
		int k = getkey(1000);
		int enter = k == K_ENTER || k == K_KPENTER;
		if (k == K_UP && sel > 0)
			sel--;
		else if (k == K_DOWN && sel < n - 1)
			sel++;
		else if (k == K_PGUP)
			sel = sel > visible ? sel - visible : 0;
		else if (k == K_PGDN)
			sel = sel + visible < n ? sel + visible : n - 1;
		else if (k == K_HOME)
			sel = 0;
		else if (k == K_END)
			sel = n - 1;
		else if (k == K_ESC)
			return 0;
		else if (where[0] && (k == K_BACKSPACE || k == K_LEFT ||
				      (enter && pick_idx[sel] == PICK_UP))) {
			/* up, with the bar on the folder left */
			strlcpy(from, where, sizeof(from));
			pick_parent(from, where);
			n = pick_fill(kind, where);
			sel = top = 0;
			for (int i = 0; i < n; i++)
				if (pick_idx[i] >= PICK_FOLDER &&
				    strcmp(ov_folders[pick_idx[i] - PICK_FOLDER].id, from) == 0)
					sel = i;
		} else if ((enter || k == K_RIGHT) && pick_idx[sel] >= PICK_FOLDER) {
			strlcpy(where, ov_folders[pick_idx[sel] - PICK_FOLDER].id, sizeof(where));
			n = pick_fill(kind, where);
			sel = n > 1 ? 1 : 0;
			top = 0;
		} else if (enter) {
			const char *path = pick_idx[sel] < 0 ? NULL : ov_images[pick_idx[sel]].path;
			if (strcasecmp(path ? path : "", cur) == 0)
				return 0;       /* as it is */
			if (kind == DM_HD &&
			    !confirm("Change hard disk", "Changing a hard disk resets the PC.",
				     "Anything not saved in the running program is lost. Go on?"))
				continue;
			int err = diskmgr_set(drive, path);
			if (err) {
				message("Not done", diskmgr_strerror(err), NULL);
				if (err == DM_ERR_OPEN && kind == DM_FLOPPY)
					return 1;
				continue;
			}
			return 1;
		}
	}
}

static void create_dialog(void)
{
	static const char *kinds[] = { "Empty, formatted", "Bootable, with FreeDOS" };
	char name[9] = "", file[16];
	int field = 0, size = 2, kind = 0, nsizes = 0;
	uint64_t total = 0, free_bytes = 0;
	char fs[16];
	int64_t max_image;

	if (!diskmgr_sd_present()) {
		if (diskmgr_sd_state() == DM_SD_NONE)
			message("Create hard disk image", "There is no SD card in the board.",
				"New images are made on the SD card.");
		else
			message("Create hard disk image", "The SD card cannot be read.",
				"Format it first (main menu).");
		return;
	}
	/* only the sizes the card's file system holds in one file */
	max_image = diskmgr_max_image();
	while (diskmgr_hd_sizes_mb[nsizes] &&
	       (int64_t) diskmgr_hd_sizes_mb[nsizes] * 1024 * 1024 <= max_image)
		nsizes++;
	int more = diskmgr_hd_sizes_mb[nsizes] != 0;
	if (nsizes == 0) {
		/* (the card's file system could not be read: no size is known to fit) */
		message("Create hard disk image", "The SD card's file system cannot be read.",
			"Check the card, then restart the board.");
		return;
	}
	if (size >= nsizes)
		size = nsizes - 1;
	diskmgr_sd_space(&total, &free_bytes);
	fmt_size(free_bytes, fs, sizeof(fs));
	for (;;) {
		frame("Create hard disk image", "Up/Down field   Left/Right change   Enter create   Esc back");
		line(2, field == 0 ? C_SEL : C_TEXT, " Name   %s_%*s.IMG", name, 8 - (int) strlen(name), "");
		int mb = diskmgr_hd_sizes_mb[size];
		if (mb >= 1024)
			line(4, field == 1 ? C_SEL : C_TEXT, " Size   < %d GB >", mb / 1024);
		else
			line(4, field == 1 ? C_SEL : C_TEXT, " Size   < %d MB >", mb);
		/* what is in an image of that size, and who reads it */
		if (mb > MKFAT16_MAX_MB) {
			put(5, 4, C_DIM, "FAT32 partition: needs FreeDOS, MS-DOS 7.1 or Windows 95B");
			put(6, 4, C_DIM, "and later. MS-DOS 6.22 and Windows 3.1 cannot read it.");
		} else if (mb > 504) {
			/* (past 1024 cylinders of 16 heads x 63 sectors: mkfat16.c) */
			put(5, 4, C_DIM, "FAT16 partition past 504 MB: needs FreeDOS or MS-DOS 7");
			put(6, 4, C_DIM, "(Windows 95) and later. MS-DOS 6.22 cannot read it.");
		} else {
			put(5, 4, C_DIM, "FAT16 partition: every DOS and Windows 3.x reads it,");
			put(6, 4, C_DIM, "up to 504 MB. FAT16 ends at 2 GB; bigger images get FAT32.");
		}
		line(8, field == 2 ? C_SEL : C_TEXT, " Kind   < %s >", kinds[kind]);
		line(10, field == 3 ? C_SEL : C_TEXT, " Create");
		putf(13, 4, C_DIM, "Free on the SD card: %s", fs);
		put(15, 4, C_DIM, "The image is made in HDD on the SD card. To start the PC");
		put(16, 4, C_DIM, "from a bootable one, attach it to C: and empty drive A:.");
		if (more) {
			putf(18, 4, C_DIM, "This card is %s: a file there stops at 4 GB. Images of",
			     diskmgr_fs_name(diskmgr_sd_fs()));
			put(19, 4, C_DIM, "4 GB and more need a card formatted exFAT.");
		} else {
			put(18, 4, C_DIM, "exFAT card: images up to 32 GB are made here; the drive");
			put(19, 4, C_DIM, "takes uploaded ones up to 128 GB.");
		}
		show();
		int k = getkey(1000), ch;
		if (k == K_ESC)
			return;
		if (k == K_UP)
			field = (field + 3) % 4;
		else if (k == K_DOWN || k == K_TAB)
			field = (field + 1) % 4;
		else if (field == 0 && k == K_BACKSPACE && name[0])
			name[strlen(name) - 1] = 0;
		else if (field == 0 && (ch = key_char(k)) && strlen(name) < 8) {
			size_t l = strlen(name);
			name[l] = ch;
			name[l + 1] = 0;
		} else if (field == 1 && k == K_LEFT)
			size = (size + nsizes - 1) % nsizes;
		else if (field == 1 && k == K_RIGHT)
			size = (size + 1) % nsizes;
		else if (field == 2 && (k == K_LEFT || k == K_RIGHT))
			kind = !kind;
		else if (k == K_ENTER || k == K_KPENTER) {
			if (field != 3) {
				field = 3;
				continue;
			}
			if (!name[0]) {
				field = 0;
				continue;
			}
			snprintf(file, sizeof(file), "%s.IMG", name);
			int err = diskmgr_create_hd(NULL, file, mb, kind);
			if (err) {
				message("Not done", diskmgr_strerror(err), NULL);
				continue;
			}
			break;
		}
	}
	/* progress */
	for (;;) {
		dm_job_t job;
		diskmgr_job(&job);
		if (job.finished) {
			if (job.error[0])
				message("Not done", job.error, NULL);
			else
				message("Create hard disk image", "The image is ready:", job.name);
			return;
		}
		frame("Create hard disk image", "Please wait");
		putf(7, 4, C_TEXT, "Making %s ...", job.name);
		int w = COLS - 8, done = job.total ? (int) (job.done * w / job.total) : 0;
		for (int c = 0; c < w; c++) {
			ov_ch[10][4 + c] = c < done ? 0xDB : 0xB0;
			ov_col[10][4 + c] = C_BAR;
		}
		show();
		getkey(300);
	}
}

static void format_dialog(void)
{
	static const char *const names[] = { "exFAT (recommended)", "FAT32" };
	int fat32 = 0;
	for (;;) {
		frame("Format SD card", "Left/Right change   Enter go on   Esc back");
		line(4, C_SEL, " File system   < %s >", names[fat32]);
		if (fat32) {
			put(7, 4, C_TEXT, "FAT32: for devices that read nothing else. A file stops");
			put(8, 4, C_TEXT, "at 4 GB there: hard disk images made here can be 2 GB at");
			put(9, 4, C_TEXT, "most, uploaded ones just under 4 GB.");
		} else {
			put(7, 4, C_TEXT, "exFAT: no limit on a file. Hard disk images up to 32 GB");
			put(8, 4, C_TEXT, "are made here, and the drive takes uploaded ones up to");
			put(9, 4, C_TEXT, "128 GB. Read by Windows, macOS and Linux.");
		}
		put(12, 4, C_DIM, "Everything on the card is erased.");
		show();
		int k = getkey(1000);
		if (k == K_ESC)
			return;
		if (k == K_LEFT || k == K_RIGHT || k == K_TAB)
			fat32 = !fat32;
		else if (k == K_ENTER || k == K_KPENTER)
			break;
	}
	if (!confirm("Format SD card", fat32 ? "Format the SD card as FAT32? Everything on it is erased." :
		     "Format the SD card as exFAT? Everything on it is erased.",
		     "This cannot be undone."))
		return;
	int err = diskmgr_sd_format(fat32 ? DM_FS_FAT32 : DM_FS_EXFAT);
	if (err) {
		message("Not done", diskmgr_strerror(err), NULL);
		return;
	}
	while (diskmgr_sd_state() == DM_SD_FORMATTING) {
		frame("Format SD card", "Please wait");
		put(8, 4, C_TEXT, "Formatting the SD card ...");
		put(10, 4, C_DIM, "Do not take the card out.");
		show();
		getkey(300);
	}
	if (diskmgr_sd_state() == DM_SD_OK && diskmgr_sd_error()[0])
		message("Format SD card", "The SD card is formatted, but:", diskmgr_sd_error());
	else if (diskmgr_sd_state() == DM_SD_OK)
		message("Format SD card", "The SD card is ready.", NULL);
	else
		message("Not done", diskmgr_sd_error(), "Try another card, or format it on a computer.");
}

/* The settings: each is in force as soon as it is changed, so that the
   picture's size can be judged behind the menu; they are stored on the way
   out. */
/* (the help lies between the rule under the list and the "Now:" line) */
_Static_assert(7 + SET_COUNT + SET_HELP_LINES <= ROWS - 3, "no room for the settings' help");

/* what settings_set(), settings_save() or settings_defaults() said, if it
   was not SET_OK */
static void settings_error(int err)
{
	if (err == SET_ERR_NOTSAVED)
		message("Settings", "Changed, but it could not be stored:",
			"it is gone at the next start.");
	else if (err)
		message("Settings", settings_strerror(err), NULL);
}

static void settings_dialog(void)
{
	enum { I_DEFAULTS = SET_COUNT, I_BACK, I_N };
	int sel = 0;
	char text[48], view[64];
	for (;;) {
		frame("Settings", "Up/Down move   Left/Right change   Esc back");
		for (int i = 0; i < SET_COUNT; i++) {
			settings_value_name(i, settings_get(i), text, sizeof(text));
			line(2 + i, sel == i ? C_SEL : C_TEXT, " %-18s < %s >", settings_info(i)->label, text);
		}
		line(3 + SET_COUNT, sel == I_DEFAULTS ? C_SEL : C_TEXT, " Back to the defaults");
		line(4 + SET_COUNT, sel == I_BACK ? C_SEL : C_TEXT, " Back");
		for (int c = 1; c < COLS - 1; c++) {
			ov_ch[6 + SET_COUNT][c] = 0xC4;
			ov_col[6 + SET_COUNT][c] = C_FRAME;
		}
		if (sel < SET_COUNT) {
			/* the help, a line at a time */
			const char *p = settings_info(sel)->help;
			for (int row = 7 + SET_COUNT; *p && row < ROWS - 3; row++) {
				int n = (int) strcspn(p, "\n");
				putf(row, 3, C_DIM, "%.*s", n, p);
				p += n + (p[n] == '\n');
			}
		} else if (sel == I_DEFAULTS) {
			put(7 + SET_COUNT, 3, C_DIM, "Every setting as it was when the board was new.");
		}
#ifdef USE_LCD_HDMI_LT8912B
		/* (the view just chosen is taken up first, so that the line
		   says what is on show) */
		if (lcd_view_sync())
			ov_push_all = 1;
		lcd_view_describe(view, sizeof(view));
		putf(ROWS - 3, 3, C_DIM, "Now: %s on HDMI.", view);
#else
		(void) view;
#endif
		show();
		int k = getkey(1000);
		if (k == K_UP)
			sel = (sel + I_N - 1) % I_N;
		else if (k == K_DOWN || k == K_TAB)
			sel = (sel + 1) % I_N;
		else if (k == K_HOME)
			sel = 0;
		else if (k == K_END)
			sel = I_N - 1;
		else if ((k == K_LEFT || k == K_RIGHT) && sel < SET_COUNT)
			settings_error(settings_set(sel, settings_next(sel, k == K_RIGHT ? 1 : -1)));
		else if ((k == K_ENTER || k == K_KPENTER || k == K_SPACE) && sel < SET_COUNT)
			settings_error(settings_set(sel, settings_next(sel, 1)));
		else if ((k == K_ENTER || k == K_KPENTER) && sel == I_DEFAULTS)
			settings_error(settings_defaults());
		else if (k == K_ESC || k == K_F12 || ((k == K_ENTER || k == K_KPENTER) && sel == I_BACK))
			break;
	}
	settings_error(settings_save());
}

/* 1: leave the menu */
static int main_menu(PC *pc)
{
	enum { I_A, I_B, I_C, I_D, I_CD, I_CREATE, I_FORMAT, I_SETTINGS, I_RESET, I_DEFAULTS, I_RESUME, I_N };
	_Static_assert((int) I_CD == (int) DM_CDROM && (int) I_CREATE == (int) DM_NDRIVES, "the drives come first");
	int rows[I_N] = { 2, 3, 4, 5, 6 };
	static int sel;
	char path[DM_PATH_MAX], text[COLS], ip[16], a[16], b[16];
	uint64_t total, free_bytes;

	for (;;) {
		/* "Format SD card" is there only for a card that cannot be read */
		int sd_state = diskmgr_sd_state();
		int can_format = sd_state == DM_SD_UNREADABLE;
		for (int i = I_CREATE, row = 8; i < I_N; i++)
			rows[i] = i == I_FORMAT && !can_format ? -1 : row++;
		if (rows[sel] < 0)
			sel = I_CREATE;
		frame("ESPC386", "Up/Down move   Enter select   Esc resume");
		for (int d = 0; d < DM_NDRIVES; d++) {
			diskmgr_drive_path(d, path);
			describe(path, text, sizeof(text));
			/* (the CD-ROM drive has no letter of its own: DOS gives it
			   the first one after the hard disks) */
			line(rows[d], sel == d ? C_SEL : C_TEXT, " %-3s %s%s",
			     d == DM_CDROM ? "CD:" : diskmgr_drive_label(d), text,
			     diskmgr_drive_fixed(d) ? "  (tiny386.ini)" : "");
		}
		line(rows[I_CREATE], sel == I_CREATE ? C_SEL : C_TEXT, " Create hard disk image...");
		if (can_format)
			line(rows[I_FORMAT], sel == I_FORMAT ? C_SEL : C_TEXT, " Format SD card...");
		line(rows[I_SETTINGS], sel == I_SETTINGS ? C_SEL : C_TEXT, " Settings (picture size, sound)...");
		line(rows[I_RESET], sel == I_RESET ? C_SEL : C_TEXT, " Reset PC");
		line(rows[I_DEFAULTS], sel == I_DEFAULTS ? C_SEL : C_TEXT, " Back to the drives in tiny386.ini");
		line(rows[I_RESUME], sel == I_RESUME ? C_SEL : C_TEXT, " Resume");
		for (int c = 1; c < COLS - 1; c++) {
			ov_ch[14][c] = 0xC4;
			ov_col[14][c] = C_FRAME;
		}
#ifdef USE_ETH
		eth_get_ip(ip);
		if (eth_failed())
			put(16, 3, C_DIM, "Web:     the network did not start (see the serial log)");
		else if (ip[0] && web_running())
			putf(16, 3, C_TEXT, "Web:     http://%s.local   or   http://%s", eth_hostname(), ip);
		else if (ip[0])
			putf(16, 3, C_DIM, "Web:     off (web = 0 in tiny386.ini, or it did not start)");
		else
			putf(16, 3, C_DIM, "Web:     %s", eth_link_up() ? "waiting for an address"
			     : "no network cable");
#else
		(void) ip;
#endif
		if (diskmgr_sd_present() && diskmgr_sd_error()[0]) {
			put(17, 3, C_TEXT, "SD card: its FLOPPY, HDD and CDROM folders could not be made");
		} else if (diskmgr_sd_present() && diskmgr_sd_space(&total, &free_bytes) == 0) {
			fmt_size(free_bytes, a, sizeof(a));
			fmt_size(total, b, sizeof(b));
			putf(17, 3, C_TEXT, "SD card: %s free of %s, %s", a, b,
			     diskmgr_fs_name(diskmgr_sd_fs()));
		} else if (diskmgr_sd_present()) {
			put(17, 3, C_TEXT, "SD card: its free space could not be read");
		} else if (sd_state == DM_SD_NONE) {
			put(17, 3, C_DIM, "SD card: none (only the built-in images)");
		} else {
			put(17, 3, C_TEXT, "SD card: cannot be read (it needs FAT32 or exFAT)");
		}
		put(19, 3, C_DIM, "The PC is paused while this menu is open. Floppies and CDs");
		put(20, 3, C_DIM, "change at once; changing a hard disk resets the PC.");
		show();

		int k = getkey(1000);
		if (k == K_UP)
			do
				sel = (sel + I_N - 1) % I_N;
			while (rows[sel] < 0);
		else if (k == K_DOWN)
			do
				sel = (sel + 1) % I_N;
			while (rows[sel] < 0);
		else if (k == K_ESC || k == K_F12)
			return 1;
		else if (k == K_ENTER || k == K_KPENTER) {
			if (sel <= I_CD) {
				if (diskmgr_drive_fixed(sel))
					message("Drive", diskmgr_strerror(DM_ERR_FIXED), NULL);
				else if (pick_image(sel) && diskmgr_drive_kind(sel) == DM_HD)
					return 1;       /* the PC is resetting */
			} else if (sel == I_CREATE) {
				create_dialog();
			} else if (sel == I_FORMAT) {
				format_dialog();
			} else if (sel == I_SETTINGS) {
				settings_dialog();
			} else if (sel == I_RESET) {
				if (confirm("Reset PC", "Reset the emulated PC now?",
					    "Anything not saved in the running program is lost.")) {
					int err = diskmgr_reset();
					if (err)
						message("Not done", diskmgr_strerror(err), NULL);
					return 1;
				}
			} else if (sel == I_DEFAULTS) {
				if (confirm("Back to tiny386.ini",
					    "Forget the drive choices made here and use the ones",
					    "in tiny386.ini again? This resets the PC.")) {
					int err = diskmgr_defaults();
					if (err)
						message("Back to tiny386.ini", "Done, except:",
							diskmgr_strerror(err));
					return 1;
				}
			} else {
				return 1;
			}
		}
	}
}

void overlay_run(void *opaque)
{
	PC *pc = opaque;
	int64_t t0 = esp_timer_get_time();

	if (!ov_ready) {
		ov_open = 0;
		return;
	}
	overlay_vga_lock();     /* the display task is between two refreshes now */
	lcd_view_hold(WIN_X, WIN_Y, WIN_W, WIN_H);
	for (int y = 0; y < WIN_H; y++)
		memcpy(ov_saved + y * WIN_W, ov_fb + (WIN_Y + y) * LCD_WIDTH + WIN_X, WIN_W * 2);
	ov_shift = 0;
	main_menu(pc);
	for (int y = 0; y < WIN_H; y++)
		memcpy(ov_fb + (WIN_Y + y) * LCD_WIDTH + WIN_X, ov_saved + y * WIN_W, WIN_W * 2);
	lcd_draw_lines(ov_fb, WIN_X, WIN_Y, WIN_W, WIN_H);
	lcd_view_hold(0, 0, 0, 0);
	pc->full_update = 2;    /* one whole redraw, whatever the renderer remembers */
	ov_open = 0;
	overlay_vga_unlock();
	emu_clock_skip((uint32_t) (esp_timer_get_time() - t0));
}

void overlay_init(void *fb)
{
	ov_fb = fb;
	ov_saved = heap_caps_malloc(WIN_W * WIN_H * 2, MALLOC_CAP_SPIRAM);
	ov_images = heap_caps_malloc(sizeof(dm_image_t) * DM_MAX_IMAGES, MALLOC_CAP_SPIRAM);
	ov_folders = heap_caps_malloc(sizeof(dm_folder_t) * DM_MAX_FOLDERS, MALLOC_CAP_SPIRAM);
	ov_ch = heap_caps_malloc(ROWS * COLS, MALLOC_CAP_SPIRAM);
	ov_col = heap_caps_malloc(ROWS * COLS, MALLOC_CAP_SPIRAM);
	ov_vga_mutex = xSemaphoreCreateMutex();
	ov_keys = xQueueCreate(32, sizeof(uint16_t));
	ov_ready = ov_fb && ov_saved && ov_images && ov_folders && ov_ch && ov_col && ov_vga_mutex && ov_keys;
	if (!ov_ready)
		ESP_LOGE("overlay", "no memory: Ctrl+Alt+F12 does nothing");
}
#endif /* USE_DISKMGR */
