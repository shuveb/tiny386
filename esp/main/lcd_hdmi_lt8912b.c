#ifdef USE_LCD_HDMI_LT8912B
/*
 * HDMI output through the LT8912B MIPI-DSI to HDMI bridge
 * (Olimex ESP32-P4-PC).
 *
 * Bring-up sequence and timings follow the Olimex board demo
 * (https://github.com/OLIMEX/ESP32-P4-PC, SOFTWARE/ESP-IDF/p4_board_demo).
 *
 * HDMI runs at 1280x720@60Hz with an RGB888 frame buffer.  The VGA renderer
 * draws RGB565 into its own LCD_WIDTH x LCD_HEIGHT buffer; lcd_draw_lines()
 * (lcd_draw() without REDRAW_DIRECT) converts it and puts it in the middle
 * of the HDMI picture: a pixel for a pixel, or, when the user asks for it
 * (lcd_view_set(), settings.c), the part the guest's video mode fills scaled
 * up to the frame's height, or to its width where that stops it first
 * (hdmi_scale.c).  The shape is never changed to fill the frame.
 *
 * The black bar left of the picture holds the drive panel (drivepanel.c:
 * what is in each drive, and lights for reads and writes), unless the user
 * turned it off; a scaled picture that would leave it no room is moved
 * right, and made a little smaller if it then does not fit.
 *
 * Things found on the board (IDF 6.0.3):
 *  - The frame buffer has to be RGB888.  Letting the DSI bridge convert
 *    RGB565 to RGB888 (in_color_format != out_color_format) gives no
 *    picture.
 *  - The I2C bus is shared with the ES8311 and created by i2s.c with a
 *    glitch filter.  With that filter the LT8912B register writes get
 *    corrupted at 400kHz; 100kHz is reliable.
 */

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_check.h"
#include "esp_cache.h"
#include "esp_timer.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_lt8912b.h"
#include "esp_ldo_regulator.h"
#include "driver/i2c_master.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"

#include "common.h"
#include "hdmi_scale.h"
#include "settings.h"   /* lcd_view_set(), lcd_view_describe() */
#include "drivepanel.h"
#ifdef USE_DISKMGR
#include "diskmgr.h"
#endif
#include "../../pc.h"

/* HDMI mode: 1280x720@60Hz, 80MHz pixel clock (validated by Olimex) */
#define HDMI_H_RES  1280
#define HDMI_V_RES  720
#define HDMI_BPP    3   /* RGB888, stored B,G,R */
#define HDMI_FB_BYTES (HDMI_H_RES * HDMI_V_RES * HDMI_BPP)

#if LCD_WIDTH > HDMI_H_RES || LCD_HEIGHT > HDMI_V_RES
#error "lcd_hdmi_lt8912b.c: LCD_WIDTH x LCD_HEIGHT must fit in 1280x720"
#endif
#if (LCD_WIDTH * LCD_HEIGHT / 32 * 2) % 8
#error "lcd_hdmi_lt8912b.c: a slice must be a whole number of 64-bit words"
#endif
#if BPP != 16
#error "lcd_hdmi_lt8912b.c: the emulator has to render RGB565 (BPP 16)"
#endif

/* Where the emulator picture sits in the HDMI frame */
#define HDMI_X_OFF  ((HDMI_H_RES - LCD_WIDTH) / 2)
#define HDMI_Y_OFF  ((HDMI_V_RES - LCD_HEIGHT) / 2)

#define HDMI_DSI_LANE_NUM           2
#define HDMI_DSI_LANE_BITRATE_MBPS  1500
#define HDMI_DSI_PHY_LDO_CHAN       3     /* LDO_VO3 -> VDD_MIPI_DPHY */
#define HDMI_DSI_PHY_LDO_MV         2500
#define HDMI_I2C_SPEED_HZ           100000

/* Must match NN in esp_main.c: redraw() pushes the frame in NN slices. */
#define FB_SLICES 32
#define SLICE_PIXELS (LCD_WIDTH * LCD_HEIGHT / FB_SLICES)

static const char *TAG = "hdmi";
static uint8_t *hdmi_fb;
/* What each slice held when it was last converted (see slice_hash()). */
static uint64_t slice_seen[FB_SLICES];
static bool slice_seen_valid[FB_SLICES];
/* Totals for sysmon.c: calls from redraw() (slices, or lcd_draw_lines()
 * calls with REDRAW_DIRECT), slices converted (lcd_draw() only), time in the
 * draw function and in pc_vga_step() (render and draw). */
uint32_t hdmi_stat_slices, hdmi_stat_drawn, hdmi_stat_us, hdmi_stat_step_us;

#ifdef USE_DISKMGR
void overlay_vga_lock(void);
void overlay_vga_unlock(void);
#endif

/*
 * 64-bit hash of a slice.  Every step is a bijection of h for a given word,
 * so a slice that differs in one word always hashes differently; other
 * changes collide with probability 2^-64.
 */
static uint64_t slice_hash(const void *p, int bytes)
{
	const uint64_t *w = p;
	uint64_t h = 0x9e3779b97f4a7c15ull;
	for (int i = 0; i < bytes / 8; i++)
		h = (h ^ w[i]) * 0xff51afd7ed558ccdull;
	return h;
}

/*
 * Used only without REDRAW_DIRECT.
 * redraw() in esp_main.c calls this once per slice with a copy of
 * SLICE_PIXELS consecutive RGB565 pixels of the emulator frame buffer and
 * y_start = LCD_WIDTH / NN * i.  Convert them to RGB888 in the HDMI frame
 * buffer, then flush the touched lines out of the cache: the frame buffer
 * is in PSRAM and scanned out by DMA.
 *
 * Most of the picture is the same from one frame to the next, so a slice
 * whose pixels hash to what they did the last time is left alone: that saves
 * the conversion, the writes to PSRAM and the cache flush.
 */
void lcd_draw(int x_start, int y_start, int x_end, int y_end, void *src)
{
	(void)x_start; (void)x_end; (void)y_end;
	if (!hdmi_fb)
		return;
	int i = y_start / (LCD_WIDTH / FB_SLICES);
	if (i < 0 || i >= FB_SLICES)
		return;

	int64_t t0 = esp_timer_get_time();
	hdmi_stat_slices++;
	uint64_t h = slice_hash(src, SLICE_PIXELS * 2);
	if (slice_seen_valid[i] && slice_seen[i] == h) {
		hdmi_stat_us += esp_timer_get_time() - t0;
		return;
	}
	hdmi_stat_drawn++;
	slice_seen[i] = h;
	slice_seen_valid[i] = true;

	const uint16_t *s = src;
	int p = SLICE_PIXELS * i;		/* first pixel of the slice */
	int n = SLICE_PIXELS;
	int y0 = p / LCD_WIDTH;
	int y1 = (p + n - 1) / LCD_WIDTH;

	while (n > 0) {
		int x = p % LCD_WIDTH;
		int y = p / LCD_WIDTH;
		int run = LCD_WIDTH - x;
		if (run > n)
			run = n;
		uint8_t *d = hdmi_fb +
			((y + HDMI_Y_OFF) * HDMI_H_RES + x + HDMI_X_OFF) * HDMI_BPP;
		for (int k = 0; k < run; k++) {
			uint32_t c = *s++;
			uint32_t r = c >> 11, g = (c >> 5) & 0x3f, b = c & 0x1f;
			d[0] = (b << 3) | (b >> 2);
			d[1] = (g << 2) | (g >> 4);
			d[2] = (r << 3) | (r >> 2);
			d += HDMI_BPP;
		}
		p += run;
		n -= run;
	}

	esp_cache_msync(hdmi_fb + (y0 + HDMI_Y_OFF) * HDMI_H_RES * HDMI_BPP,
			(y1 - y0 + 1) * HDMI_H_RES * HDMI_BPP,
			ESP_CACHE_MSYNC_FLAG_DIR_C2M |
			ESP_CACHE_MSYNC_FLAG_UNALIGNED);
	hdmi_stat_us += esp_timer_get_time() - t0;
}

/* Four pixels a step with word writes: 5% less time than a byte at a time.
 * Most of the time is the writes to the frame buffer in PSRAM either way. */
#define HDMI_CONVERT_WORDS
#if (LCD_WIDTH % 4) || ((HDMI_X_OFF * HDMI_BPP) % 4) || ((HDMI_H_RES * HDMI_BPP) % 4)
#undef HDMI_CONVERT_WORDS
#endif
/* An RGB565 pixel as B, G, R bytes from the lowest up, each widened by
 * repeating its top bits. */
static inline uint32_t rgb565_to_888(uint32_t c)
{
	uint32_t v = ((c & 0x1f) << 3) | ((c & 0x7e0) << 5) | ((c & 0xf800) << 8);
	return v | ((v >> 5) & 0x070007) | ((v >> 6) & 0x000300);
}

/*
 * The view: how the emulator's picture is put into the frame.
 *
 * HDMI_VIEW_1X shows the whole buffer, a pixel for a pixel, in the middle
 * (the code below, as it always was).  The other views show only the part
 * of the buffer the guest's video mode fills (vga.c says where that is,
 * lcd_set_picture()), scaled up by hdmi_scale.c.
 *
 * Any task may ask for another view (lcd_view_set()); it is taken up by
 * lcd_view_sync(), which only the task that draws may call: the display
 * task, or the on-screen menu while it keeps the display task out.  A new
 * view clears the frame, and the caller then has everything drawn again.
 */
static volatile int view_want = HDMI_VIEW_1X, filter_want = 1;
static hdmi_scale_t scale;
static bool scale_ready;        /* scale has its memory */
static bool scaled;             /* lcd_draw_lines() goes through scale */
/* what the frame was last laid out for (also when that could not be done
   and the picture is unscaled instead: it is not tried again and again) */
static int laid_view = HDMI_VIEW_1X, laid_smooth = 1;
static int laid_sx, laid_sy, laid_sw = LCD_WIDTH, laid_sh = LCD_HEIGHT;
/* where a scaled picture was asked to go (0 in the 1x view): compared, so
   that the drive panel turned on or off lays the picture out again */
static int laid_dx, laid_dy, laid_dw, laid_dh;
/* the drive panel is wanted (lcd_panel_set()); it is drawn by the task
   that draws (lcd_panel_poll()) */
static volatile int panel_want = 1;
static dpanel_t drive_panel;
/* the part of the buffer the video mode fills */
static int pic_x, pic_y, pic_w = LCD_WIDTH, pic_h = LCD_HEIGHT;
/* a part of the buffer that has to be on show (the menu's window), if any */
static int hold_x, hold_y, hold_w, hold_h;
static void hdmi_flush(int y, int h);
extern const uint8_t vgafont16[256 * 16];

void lcd_view_set(int view, int smooth)
{
	/* (settings.c only has the views there are: its table is checked
	   against HDMI_VIEW_N) */
	if (view >= 0 && view < HDMI_VIEW_N)
		view_want = view;
	filter_want = smooth != 0;
}

void lcd_panel_set(int on)
{
	panel_want = on != 0;
}

void lcd_view_hold(int x, int y, int w, int h)
{
	hold_x = x; hold_y = y; hold_w = w; hold_h = h;
}

/* What is shown where, as text for the console, the menu and the API:
   "640x400 shown 960x720".  While the menu is open over a picture smaller
   than its window, a scaled view shows the whole buffer, and that is said. */
void lcd_view_describe(char *out, size_t size)
{
	if (scaled)
		snprintf(out, size, "%dx%d shown %dx%d", scale.sw, scale.sh, scale.dw, scale.dh);
	else
		snprintf(out, size, "%dx%d shown %dx%d%s", pic_w, pic_h, pic_w, pic_h,
			 view_want == HDMI_VIEW_1X ? "" :
			 !scale_ready ? " (no memory for scaling)" : " (cannot be scaled)");
}

/* The whole frame black.  Flushed a few lines at a time: the cache is
   written back with interrupts off, and all of the frame in one go would
   hold up the frame interrupt (see "Blue flashes" in CLAUDE.md). */
static void hdmi_clear(void)
{
	memset(hdmi_fb, 0, HDMI_FB_BYTES);
	for (int y = 0; y < HDMI_V_RES; y += 16)
		hdmi_flush(y, HDMI_V_RES - y < 16 ? HDMI_V_RES - y : 16);
}

/* 1: the view changed and the frame is black: draw everything again */
int lcd_view_sync(void)
{
	int view = view_want, smooth = filter_want;
	int sx = pic_x, sy = pic_y, sw = pic_w, sh = pic_h;
	if (!hdmi_fb)
		return 0;
	if (!scale_ready)
		view = HDMI_VIEW_1X;
	if (hold_w > 0 && (hold_x < sx || hold_y < sy || hold_x + hold_w > sx + sw ||
			   hold_y + hold_h > sy + sh)) {
		/* the menu would not be all on show: the whole buffer then */
		sx = sy = 0;
		sw = LCD_WIDTH;
		sh = LCD_HEIGHT;
	}
	if (view == HDMI_VIEW_1X) {
		/* the whole buffer as it is, whatever the picture and the filter */
		sx = sy = 0;
		sw = LCD_WIDTH;
		sh = LCD_HEIGHT;
		smooth = laid_smooth;
	}
	/* a scaled picture leaves the drive panel its strip on the left when
	   that is on (only the square view's wide pictures have to give way) */
	int dx = 0, dy = 0, dw = 0, dh = 0;
	if (view != HDMI_VIEW_1X)
		hdmi_scale_fit_beside(view, sw, sh, HDMI_H_RES, HDMI_V_RES,
				      panel_want ? DPANEL_W : 0, &dx, &dy, &dw, &dh);
	if (view == laid_view && smooth == laid_smooth &&
	    sx == laid_sx && sy == laid_sy && sw == laid_sw && sh == laid_sh &&
	    dx == laid_dx && dy == laid_dy && dw == laid_dw && dh == laid_dh)
		return 0;
	bool was_scaled = scaled;
	scaled = false;
	if (view != HDMI_VIEW_1X) {
		scaled = hdmi_scale_setup(&scale, sx, sy, sw, sh, dx, dy, dw, dh, smooth) == 0;
		if (!scaled)
			ESP_LOGW(TAG, "a picture of %dx%d cannot be scaled to %dx%d: shown 1:1",
				 sw, sh, dw, dh);
	}
	laid_view = view;
	laid_smooth = smooth;
	laid_sx = sx; laid_sy = sy; laid_sw = sw; laid_sh = sh;
	laid_dx = dx; laid_dy = dy; laid_dw = dw; laid_dh = dh;
	if (!was_scaled && !scaled)
		return 0;       /* a pixel for a pixel before and after */
	hdmi_clear();
	dpanel_forget(&drive_panel);  /* (lcd_panel_poll() draws it again) */
	return 1;
}

/*
 * The drive panel (drivepanel.c) in the bar left of the picture.
 *
 * ide.c and misc.c count every read and write of a drive's image here
 * (DISK_ACTIVITY_HOOK, on the emulator's task: no more than this addition);
 * the panel's lights follow the counts.  Unit 0 to 4 are the disk
 * manager's drives A: to D: and the CD-ROM, in its order.
 */
#define DISK_UNITS 6
static volatile uint32_t disk_count[2][DISK_UNITS];
/* a unit that is none was named (+ 1): said once by lcd_panel_poll(), as
   there is no logging from the emulator's task in the middle of a transfer */
static volatile int disk_unit_bad;

void disk_activity(int unit, int write)
{
	if ((unsigned) unit < DISK_UNITS)
		disk_count[write != 0][unit]++;
	else
		disk_unit_bad = unit + 1;
}

#ifdef USE_DISKMGR
_Static_assert(DM_NDRIVES <= DISK_UNITS && DM_NDRIVES <= DPANEL_MAX_DRIVES &&
	       DM_A == 0 && DM_C == 2 && DM_CDROM == 4,
	       "the units of DISK_ACTIVITY_HOOK are the disk manager's drives");
/* (the unscaled picture's bar has to take the strip) */
_Static_assert(DPANEL_W <= HDMI_X_OFF && DPANEL_W < HDMI_H_RES, "no room for the drive panel");

static void panel_flush(int y, int h)
{
	/* (a few lines at a time: see hdmi_clear()) */
	for (; h > 0; y += 16, h -= 16)
		hdmi_flush(y, h < 16 ? h : 16);
}

#define PANEL_NAMES_MS 500      /* how often the drives' images are asked for */

/* Draws what changed of the panel.  Only for the task that draws: the
   display task after each refresh, the menu while it keeps that out (when
   it draws, and while it waits for a key). */
void lcd_panel_poll(void)
{
	static dpanel_state_t st;
	static dpanel_led_t led[2][DM_NDRIVES];
	static uint8_t unit[DM_NDRIVES];        /* st.d[i] is this drive */
	static uint32_t names_at;
	static bool names_valid, warned_unit, warned_fit;
	static int no_room;
	if (!hdmi_fb)
		return;
	if (disk_unit_bad && !warned_unit) {
		warned_unit = true;
		ESP_LOGW(TAG, "drive panel: disk activity of unit %d, which is none: not shown",
			 disk_unit_bad - 1);
	}
	uint32_t now = (uint32_t) (esp_timer_get_time() / 1000);
	/* the bar left of the picture, and the strip in its middle */
	int bar = scaled ? scale.dx : HDMI_X_OFF;
	if (!panel_want || bar < DPANEL_W) {
		/* (lcd_view_sync() leaves the strip its room; for one call the
		   bar may still be the one from before the panel was turned on) */
		if (panel_want && ++no_room == 3)
			ESP_LOGW(TAG, "drive panel: the bar beside the picture is %d columns, under %d: not shown",
				 bar, DPANEL_W);
		dpanel_update(&drive_panel, 0, NULL, panel_flush);
		names_valid = false;
		return;
	}
	no_room = 0;
	if (!names_valid) {
		/* shown again: what the drives did meanwhile is not news */
		for (int k = 0; k < 2; k++) {
			for (int i = 0; i < DM_NDRIVES; i++) {
				led[k][i].seen = disk_count[k][i];
				led[k][i].lit = 0;
			}
		}
	}
	if (!names_valid || now - names_at >= PANEL_NAMES_MS) {
		/* Floppy and CD drives are always there, a hard disk only
		   with an image.  A drive the ini file fixed is drawn as what
		   it is: a CD drive as C: or D: (cda, cdb) as a CD, a hard
		   disk in the CD-ROM drive's place (hdc) as a hard disk, "HD".
		   A fourth IDE drive (hdd) is not the disk manager's and is
		   not shown.  (The lock this takes is the emulator's for as
		   long as it opens an image, no longer.) */
		char path[DM_PATH_MAX];
		st.n = 0;
		for (int i = 0; i < DM_NDRIVES; i++) {
			int kind = diskmgr_drive_media(i);
			diskmgr_drive_path(i, path);
			if (kind == DM_HD && !path[0])
				continue;
			dpanel_drive_t *d = &st.d[st.n];
			memset(d, 0, sizeof(*d));
			d->kind = kind == DM_FLOPPY ? DPANEL_FLOPPY : kind == DM_CD ? DPANEL_CD : DPANEL_HD;
			d->loaded = path[0] != 0;
			if (i == DM_CDROM)
				strcpy(d->label, kind == DM_CD ? "CD" : "HD");
			else
				strlcpy(d->label, diskmgr_drive_label(i), sizeof(d->label));
			dpanel_name(path, d->name);
			unit[st.n++] = (uint8_t) i;
		}
		names_at = now;
		names_valid = true;
	}
	/* (every drive's lights are followed, also a hard disk's that is not
	   shown now: it does not light up for old news when it is) */
	uint8_t lit[2][DM_NDRIVES];
	for (int k = 0; k < 2; k++)
		for (int i = 0; i < DM_NDRIVES; i++)
			lit[k][i] = (uint8_t) dpanel_led(&led[k][i], disk_count[k][i], now);
	for (int i = 0; i < st.n; i++) {
		st.d[i].rd = lit[0][unit[i]];
		st.d[i].wr = lit[1][unit[i]];
	}
	int x = ((bar - DPANEL_W) / 2) & ~3;
	if (dpanel_update(&drive_panel, x, &st, panel_flush) < 0 && !warned_fit) {
		warned_fit = true;
		ESP_LOGW(TAG, "drive panel: %d drives at column %d do not fit in the frame: not shown",
			 st.n, x);
	}
}
#else
void lcd_panel_poll(void)
{
}
#endif

/* vga.c (VGA_PICTURE_HOOK), on the display task: the video mode's picture
   is this part of the buffer.  vga.c draws all of it after a change. */
void lcd_set_picture(int x, int y, int w, int h)
{
	if (x < 0 || y < 0 || w < 1 || h < 1 || x + w > LCD_WIDTH || y + h > LCD_HEIGHT) {
		/* (vga.c keeps its picture inside the buffer: not expected) */
		static bool warned;
		if (!warned) {
			warned = true;
			ESP_LOGW(TAG, "picture %dx%d at %d,%d is not in the buffer: all of it is shown",
				 w, h, x, y);
		}
		x = y = 0;
		w = LCD_WIDTH;
		h = LCD_HEIGHT;
	}
	if (x == pic_x && y == pic_y && w == pic_w && h == pic_h)
		return;
	pic_x = x; pic_y = y; pic_w = w; pic_h = h;
	lcd_view_sync();
}

/*
 * redraw() calls this instead of lcd_draw() when REDRAW_DIRECT is defined:
 * convert columns x .. x + w - 1 (widened to whole groups of four pixels) of
 * lines y .. y + h - 1 of the emulator's picture (fb, RGB565,
 * LCD_WIDTH x LCD_HEIGHT) and flush them.  The caller only names lines
 * that were drawn on, so nothing is compared here.
 * In a scaled view (see above) the part of the frame they reach is drawn.
 */
uint32_t hdmi_stat_lines, hdmi_stat_sync_us, hdmi_stat_pixels;
void lcd_draw_lines(const void *fb, int x, int y, int w, int h)
{
	if (!hdmi_fb)
		return;
	if (y < 0) {
		h += y;
		y = 0;
	}
	if (h > LCD_HEIGHT - y)
		h = LCD_HEIGHT - y;
	if (scaled) {
		int ox, oy, ow, oh;
		if (h <= 0 || !hdmi_scale_span(&scale, x, y, w, h, &ox, &oy, &ow, &oh))
			return;
		int64_t t0 = esp_timer_get_time();
		hdmi_stat_slices++;
		hdmi_stat_lines += oh;
		hdmi_stat_pixels += ow * oh;
		hdmi_scale_draw(&scale, fb, LCD_WIDTH, hdmi_fb, ox, oy, ow, oh);
		int64_t t1 = esp_timer_get_time();
		hdmi_flush(oy, oh);
		int64_t t2 = esp_timer_get_time();
		hdmi_stat_sync_us += t2 - t1;
		hdmi_stat_us += t2 - t0;
		return;
	}
	/* whole groups of four pixels, for the word loop */
	w += x & 3;
	x &= ~3;
	w = (w + 3) & ~3;
	if (x < 0) {
		w += x;
		x = 0;
	}
	if (w > LCD_WIDTH - x)
		w = LCD_WIDTH - x;
	if (h <= 0 || w <= 0)
		return;

	int64_t t0 = esp_timer_get_time();
	hdmi_stat_slices++;
	hdmi_stat_lines += h;
	hdmi_stat_pixels += w * h;
	for (int l = y; l < y + h; l++) {
		const uint16_t *s = (const uint16_t *) fb + l * LCD_WIDTH + x;
		uint8_t *d = hdmi_fb +
			((l + HDMI_Y_OFF) * HDMI_H_RES + HDMI_X_OFF + x) * HDMI_BPP;
#ifdef HDMI_CONVERT_WORDS
		/* four pixels, 12 bytes, as three words: a row of the picture
		   starts on a word in both buffers */
		uint32_t *dw = (uint32_t *) d;
		for (int k = 0; k < w / 4; k++) {
			uint32_t v0 = rgb565_to_888(s[0]);
			uint32_t v1 = rgb565_to_888(s[1]);
			uint32_t v2 = rgb565_to_888(s[2]);
			uint32_t v3 = rgb565_to_888(s[3]);
			dw[0] = v0 | (v1 << 24);
			dw[1] = (v1 >> 8) | (v2 << 16);
			dw[2] = (v2 >> 16) | (v3 << 8);
			s += 4;
			dw += 3;
		}
#else
		for (int k = 0; k < w; k++) {
			uint32_t c = *s++;
			uint32_t r = c >> 11, g = (c >> 5) & 0x3f, b = c & 0x1f;
			d[0] = (b << 3) | (b >> 2);
			d[1] = (g << 2) | (g >> 4);
			d[2] = (r << 3) | (r >> 2);
			d += HDMI_BPP;
		}
#endif
	}
	int64_t t1 = esp_timer_get_time();
	hdmi_flush(y + HDMI_Y_OFF, h);
	int64_t t2 = esp_timer_get_time();
	hdmi_stat_sync_us += t2 - t1;
	hdmi_stat_us += t2 - t0;
}

/* lines y .. y + h - 1 of the frame out of the cache, to where the DMA
   reads them */
static void hdmi_flush(int y, int h)
{
	esp_err_t err = esp_cache_msync(
			hdmi_fb + y * HDMI_H_RES * HDMI_BPP,
			h * HDMI_H_RES * HDMI_BPP,
			ESP_CACHE_MSYNC_FLAG_DIR_C2M |
			ESP_CACHE_MSYNC_FLAG_UNALIGNED);
	if (err != ESP_OK) {
		/* the picture on the monitor is then stale: say so once */
		static bool warned;
		if (!warned) {
			warned = true;
			ESP_LOGE(TAG, "frame buffer flush failed: %s (y %d, h %d)",
				 esp_err_to_name(err), y, h);
		}
	}
}

/*
 * For sysmon.c.  The DPI driver restarts the read-out of the frame buffer
 * from its DMA interrupt, once a frame.  When that interrupt is held off for
 * a few milliseconds the read-out starts late, two frames go out broken and
 * a capture card or monitor shows a blue flash of the whole screen.  What
 * holds it off: a long critical section on this core, or on the other one
 * with a lock this core's interrupts wait for (the kernel's, the heap's);
 * and, the interrupt not being in IRAM, a flash write or erase.  So the time
 * between two of these interrupts is watched: 16.7 ms when all is well.
 * Gaps over HDMI_LATE_US count as late: half a millisecond more than a frame,
 * about what the vertical blanking (21 lines, 0.47 ms) can take.  They are
 * within 0.1 ms of a frame otherwise.  A shorter delay is not seen here.
 *
 * hdmi_stat_frames: frames sent.  hdmi_stat_gap_min/max: shortest and longest
 * time between two, in us (sysmon.c resets them).  hdmi_late_at/gap: a ring
 * of the late ones (time in ms since start, gap in us), hdmi_late_n counts
 * them.
 */
#define HDMI_LATE_US 17200
uint32_t hdmi_stat_frames, hdmi_stat_gap_max, hdmi_stat_gap_min = ~0u;
volatile uint32_t hdmi_late_at[8], hdmi_late_gap[8], hdmi_late_n;

static IRAM_ATTR bool hdmi_frame_done(esp_lcd_panel_handle_t panel,
				      esp_lcd_dpi_panel_event_data_t *edata, void *ctx)
{
	static int64_t last;
	int64_t now = esp_timer_get_time();
	if (last) {
		uint32_t gap = (uint32_t) (now - last);
		if (gap > hdmi_stat_gap_max)
			hdmi_stat_gap_max = gap;
		if (gap < hdmi_stat_gap_min)
			hdmi_stat_gap_min = gap;
		if (gap > HDMI_LATE_US) {
			hdmi_late_at[hdmi_late_n & 7] = (uint32_t) (now / 1000);
			hdmi_late_gap[hdmi_late_n & 7] = gap;
			hdmi_late_n++;
		}
	}
	last = now;
	hdmi_stat_frames++;
	return false;
}

static void hdmi_watch_start(esp_lcd_panel_handle_t panel)
{
	/* this sets all the panel's callbacks: add any other one here */
	const esp_lcd_dpi_panel_event_callbacks_t cbs = {
		.on_frame_buf_complete = hdmi_frame_done,
	};
	if (esp_lcd_dpi_panel_register_event_callbacks(panel, &cbs, NULL) != ESP_OK)
		ESP_LOGW(TAG, "no frame callback: frames are not counted");
}

static esp_err_t hdmi_get_i2c_bus(i2c_master_bus_handle_t *bus)
{
	/* i2s.c already created the bus for the ES8311 on the same pins. */
	if (i2c_master_get_bus_handle(HDMI_I2C_NUM, bus) == ESP_OK && *bus)
		return ESP_OK;

	i2c_master_bus_config_t cfg = {
		.i2c_port = HDMI_I2C_NUM,
		.sda_io_num = HDMI_I2C_SDA,
		.scl_io_num = HDMI_I2C_SCL,
		.clk_source = I2C_CLK_SRC_DEFAULT,
		.flags.enable_internal_pullup = true,
	};
	return i2c_new_master_bus(&cfg, bus);
}

static esp_err_t hdmi_init(esp_lcd_panel_handle_t *ret_panel)
{
	/* MIPI DPHY power */
	static esp_ldo_channel_handle_t phy_pwr_chan;
	esp_ldo_channel_config_t ldo_cfg = {
		.chan_id = HDMI_DSI_PHY_LDO_CHAN,
		.voltage_mv = HDMI_DSI_PHY_LDO_MV,
	};
	ESP_RETURN_ON_ERROR(esp_ldo_acquire_channel(&ldo_cfg, &phy_pwr_chan),
			    TAG, "DSI PHY power");

	esp_lcd_dsi_bus_handle_t dsi_bus;
	esp_lcd_dsi_bus_config_t bus_config = {
		.bus_id = 0,
		.num_data_lanes = HDMI_DSI_LANE_NUM,
		.phy_clk_src = 0,	/* driver default */
		.lane_bit_rate_mbps = HDMI_DSI_LANE_BITRATE_MBPS,
	};
	ESP_RETURN_ON_ERROR(esp_lcd_new_dsi_bus(&bus_config, &dsi_bus),
			    TAG, "new DSI bus");

	/* LT8912B control: three I2C slave addresses */
	i2c_master_bus_handle_t i2c_bus = NULL;
	ESP_RETURN_ON_ERROR(hdmi_get_i2c_bus(&i2c_bus), TAG, "I2C bus");

	esp_lcd_panel_lt8912b_io_t io_all = { 0 };
	esp_lcd_panel_io_i2c_config_t io_main =
		LT8912B_IO_CFG(HDMI_I2C_SPEED_HZ, LT8912B_IO_I2C_MAIN_ADDRESS);
	esp_lcd_panel_io_i2c_config_t io_cec =
		LT8912B_IO_CFG(HDMI_I2C_SPEED_HZ, LT8912B_IO_I2C_CEC_ADDRESS);
	esp_lcd_panel_io_i2c_config_t io_avi =
		LT8912B_IO_CFG(HDMI_I2C_SPEED_HZ, LT8912B_IO_I2C_AVI_ADDRESS);
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &io_main, &io_all.main),
			    TAG, "IO main");
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &io_cec, &io_all.cec_dsi),
			    TAG, "IO cec");
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_i2c(i2c_bus, &io_avi, &io_all.avi),
			    TAG, "IO avi");

	/* The DPI side and the LT8912B side are built from the same numbers;
	 * the bridge needs equal totals. */
	esp_lcd_dpi_panel_config_t dpi_config = {
		.dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_PLL_F160M,
		.dpi_clock_freq_mhz = 80,
		.virtual_channel = 0,
		.in_color_format = LCD_COLOR_FMT_RGB888,
		.num_fbs = 1,
		.video_timing = {
			.h_size = HDMI_H_RES,
			.v_size = HDMI_V_RES,
			.hsync_back_porch = LT8912B_1280X720_HBP,
			.hsync_pulse_width = LT8912B_1280X720_HSW,
			.hsync_front_porch = LT8912B_1280X720_HFP,
			.vsync_back_porch = 13,
			.vsync_pulse_width = 5,
			.vsync_front_porch = 3,
		},
		.flags.disable_lp = true,
	};

	lt8912b_vendor_config_t vendor_config = {
		.video_timing = ESP_LCD_LT8912B_VIDEO_TIMING_1280x720_60Hz(),
		.mipi_config = {
			.dsi_bus = dsi_bus,
			.dpi_config = &dpi_config,
			.lane_num = HDMI_DSI_LANE_NUM,
		},
	};
	const esp_lcd_panel_dev_config_t panel_config = {
		.bits_per_pixel = 24,
		.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
		.reset_gpio_num = -1,	/* software reset */
		.vendor_config = &vendor_config,
	};

	esp_lcd_panel_handle_t panel = NULL;
	ESP_RETURN_ON_ERROR(esp_lcd_new_panel_lt8912b(&io_all, &panel_config, &panel),
			    TAG, "new LT8912B panel");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), TAG, "panel reset");
	ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), TAG, "panel init");

	*ret_panel = panel;
	return ESP_OK;
}

void vga_task(void *arg)
{
	int core_id = esp_cpu_get_core_id();
	fprintf(stderr, "vga runs on core %d\n", core_id);

	ESP_LOGI(TAG, "Init HDMI %dx%d@60Hz, picture %dx%d",
		 HDMI_H_RES, HDMI_V_RES, LCD_WIDTH, LCD_HEIGHT);

	/* Many short I2C transfers: do not let them wait for the tick. */
	vTaskPrioritySet(NULL, 5);
	esp_lcd_panel_handle_t panel = NULL;
	ESP_ERROR_CHECK(hdmi_init(&panel));
	/*
	 * Above the idle task: IDF builds FreeRTOS with configIDLE_SHOULD_YIELD
	 * 0, so a task of priority 0 takes turns with the idle task, a tick
	 * each, and a refresh took twice as long as the work in it.  The
	 * audio task was created with priority 0 as well; put it above this
	 * one, which waits busily between slices (usleep() in redraw()),
	 * and above the web server and the disk manager's jobs: it needs a
	 * millisecond in six, and must get it within the 30 ms the I2S
	 * driver's buffers hold.
	 */
#ifndef AUDIO_TASK_PRIO
#define AUDIO_TASK_PRIO 10
#endif
	vTaskPrioritySet(NULL, 1);
	TaskHandle_t audio = xTaskGetHandle("i2s_task");
	if (audio)
		vTaskPrioritySet(audio, AUDIO_TASK_PRIO);

	void *fb = NULL;
	ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(panel, 1, &fb));
	ESP_LOGI(TAG, "HDMI FB @ %p (%d bytes)", fb, HDMI_FB_BYTES);

	/* for the scaled views; without it the picture stays unscaled */
	void *mem = heap_caps_malloc(hdmi_scale_mem(HDMI_H_RES, HDMI_V_RES), MALLOC_CAP_SPIRAM);
	if (mem) {
		hdmi_scale_init(&scale, mem, HDMI_H_RES, HDMI_V_RES);
		scale_ready = true;
	} else {
		ESP_LOGE(TAG, "no memory for scaling: the picture stays 1:1");
	}

	hdmi_watch_start(panel);
	dpanel_init(&drive_panel, fb, HDMI_H_RES, HDMI_V_RES, vgafont16);
	hdmi_fb = fb;
	hdmi_clear();
	globals.panel = panel;
	/* globals.panel_fb stays NULL: the emulator renders RGB565 into its
	 * own buffer and lcd_draw_lines() (or lcd_draw()) converts. */

	/* Signal i386_task that the panel is ready */
	xEventGroupSetBits(global_event_group, BIT1);
	xEventGroupWaitBits(global_event_group,
			    BIT0,
			    pdFALSE,
			    pdFALSE,
			    portMAX_DELAY);

	while (1) {
#ifdef USE_DISKMGR
		/* not while the disk menu draws on the picture */
		overlay_vga_lock();
#endif
		/* another view asked for: the frame is cleared, so all of the
		   picture is drawn again, whatever the renderer remembers */
		if (lcd_view_sync())
			((PC *) globals.pc)->full_update = 2;
		int64_t t0 = esp_timer_get_time();
		pc_vga_step(globals.pc);
		hdmi_stat_step_us += esp_timer_get_time() - t0;
		lcd_panel_poll();
#ifdef USE_DISKMGR
		overlay_vga_unlock();
#endif
		vTaskDelay(10 / portTICK_PERIOD_MS);
	}
}
#endif /* USE_LCD_HDMI_LT8912B */
