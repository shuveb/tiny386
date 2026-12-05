/*
 * The drive panel on HDMI: see drivepanel.h.
 *
 * From the top: the mark (MARK_H lines), then a card for each drive, PITCH
 * lines apart, the whole in the middle of the frame's height.  Everything
 * starts at the strip's column 4.  A card, from its own top left:
 *
 *   x 4..59, y 0..47    the drawing
 *   x 68.., y 0..15     the drive's letter
 *   x 68..79, 86..97    the lights, y 24..29, a small R and W under them
 *   x 4.., y 52..67     the image's name
 */
#include <string.h>
#include "drivepanel.h"

#define MARK_H 56       /* the mark and the space under it */
#define CARD_H 68
#define PITCH 92
#define LED_Y 24        /* a light's first line in its card */
#define LED_H DPANEL_LED_LINES
#define LED_W 12
#define LED_RD_X 68
#define LED_WR_X 86

/* colours, 0xRRGGBB: all dim, on the bar's black.  The drawings' big
   surfaces stay under about 0x60, their small details and the text under
   0x90 (the CD's shine is the brightest); only a light that is on is
   brighter. */
#define COL_LABEL    0x8c8c8c   /* the drive's letter */
#define COL_NAME     0x787878
#define COL_DIM      0x4a4a4a
#define COL_EMPTY    0x3c3c3c   /* "empty" */
#define COL_GHOST    0x2c2c2c   /* an empty drive's drawing: outlines */
#define COL_TINY     0x3e3e3e   /* R, W */
#define COL_MARK     0x606060
#define COL_MARK2    0x7d5f1e   /* "386" */
#define COL_RULE     0x2a2a2a
#define COL_RULE2    0x5a4516
#define COL_RD_ON    0x2cc050
#define COL_RD_OFF   0x0d2612
#define COL_WR_ON    0xd0452f
#define COL_WR_OFF   0x2c100c
#define COL_LED_RIM  0x202020

void dpanel_init(dpanel_t *p, uint8_t *frame, int frame_w, int frame_h, const uint8_t *font)
{
	memset(p, 0, sizeof(*p));
	p->frame = frame;
	p->frame_w = frame_w;
	p->frame_h = frame_h;
	p->font = font;
}

void dpanel_forget(dpanel_t *p)
{
	p->drawn = 0;
}

void dpanel_extent(const dpanel_t *p, int n, int *y, int *h)
{
	*h = MARK_H + (n > 0 ? (n - 1) * PITCH + CARD_H : 0);
	*y = (p->frame_h - *h) / 2;
}

/* ---- drawing: everything is cut to the strip ---- */

static void rect(dpanel_t *p, int x, int y, int w, int h, uint32_t c)
{
	int x1 = x + w, y1 = y + h;
	if (x < p->x)
		x = p->x;
	if (x1 > p->x + DPANEL_W)
		x1 = p->x + DPANEL_W;
	if (y < 0)
		y = 0;
	if (y1 > p->frame_h)
		y1 = p->frame_h;
	for (; y < y1; y++) {
		uint8_t *d = p->frame + ((size_t) y * p->frame_w + x) * 3;
		for (int i = x; i < x1; i++) {
			*d++ = (uint8_t) c;
			*d++ = (uint8_t) (c >> 8);
			*d++ = (uint8_t) (c >> 16);
		}
	}
}

/* a disc around the middle of pixel cx, cy */
static void disc(dpanel_t *p, int cx, int cy, int r, uint32_t c)
{
	for (int dy = -r; dy <= r; dy++) {
		int dx = r;
		while (dx > 0 && dx * dx + dy * dy > r * r + r / 2)
			dx--;
		rect(p, cx - dx, cy + dy, 2 * dx + 1, 1, c);
	}
}

/* a thick line: discs along it */
static void stroke(dpanel_t *p, int x0, int y0, int x1, int y1, int r, uint32_t c)
{
	int dx = x1 - x0, dy = y1 - y0;
	int n = (dx < 0 ? -dx : dx) > (dy < 0 ? -dy : dy) ? (dx < 0 ? -dx : dx) : (dy < 0 ? -dy : dy);
	for (int i = 0; i <= n; i++)
		disc(p, x0 + (n ? dx * i / n : 0), y0 + (n ? dy * i / n : 0), r, c);
}

/* text in the 8x16 font, each dot k x k pixels; only the dots are drawn */
static void text(dpanel_t *p, int x, int y, const char *s, int k, uint32_t c)
{
	for (; *s; s++, x += 8 * k) {
		const uint8_t *g = p->font + (uint8_t) *s * 16;
		for (int r = 0; r < 16; r++)
			for (int b = 0; b < 8; b++)
				if (g[r] & (0x80 >> b))
					rect(p, x + b * k, y + r * k, k, k, c);
	}
}

/* the edge of a rectangle, a pixel wide */
static void frame(dpanel_t *p, int x, int y, int w, int h, uint32_t c)
{
	rect(p, x, y, w, 1, c);
	rect(p, x, y + h - 1, w, 1, c);
	rect(p, x, y, 1, h, c);
	rect(p, x + w - 1, y, 1, h, c);
}

/* the edge of a disc (what is inside becomes black) */
static void ring(dpanel_t *p, int cx, int cy, int r, uint32_t c)
{
	disc(p, cx, cy, r, c);
	disc(p, cx, cy, r - 1, 0);
}

/* R and W for the lights, 5x7 */
static void tiny(dpanel_t *p, int x, int y, int w_letter, uint32_t c)
{
	static const uint8_t glyph[2][7] = {
		{ 0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11 },   /* R */
		{ 0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11 },   /* W */
	};
	for (int r = 0; r < 7; r++)
		for (int b = 0; b < 5; b++)
			if (glyph[w_letter][r] & (0x10 >> b))
				rect(p, x + b, y + r, 1, 1, c);
}

/* ---- the drawings, each in a box of 56x48 at x, y, from its left edge ---- */

/* a floppy's outline, filled: a rectangle with the top right corner cut */
static void floppy_shape(dpanel_t *p, int x, int y, int w, int h, uint32_t c)
{
	for (int i = 0; i < 5; i++)
		rect(p, x, y + i, w - (5 - i), 1, c);
	rect(p, x, y + 5, w, h - 5, c);
}

static void draw_floppy(dpanel_t *p, int x, int y, int on)
{
	if (!on) {
		floppy_shape(p, x, y + 2, 40, 44, COL_GHOST);
		floppy_shape(p, x + 1, y + 3, 38, 42, 0);
		frame(p, x + 8, y + 2, 22, 15, COL_GHOST);
		return;
	}
	const uint32_t body = 0x2b3a58, metal = 0x5a5f66, label = 0x5a5850, ink = 0x3a3833;
	floppy_shape(p, x, y + 2, 40, 44, body);
	/* the shutter and its window */
	rect(p, x + 8, y + 2, 22, 15, metal);
	rect(p, x + 22, y + 4, 5, 11, body);
	/* the label */
	rect(p, x + 4, y + 24, 32, 22, label);
	for (int i = 0; i < 3; i++)
		rect(p, x + 7, y + 29 + i * 5, 26, 1, ink);
}

static void draw_hd(dpanel_t *p, int x, int y, int on)
{
	if (!on) {
		frame(p, x, y + 6, 52, 36, COL_GHOST);
		ring(p, x + 20, y + 24, 15, COL_GHOST);
		disc(p, x + 20, y + 24, 1, COL_GHOST);
		return;
	}
	const uint32_t rim = 0x4a4f57, body = 0x25282d, platter = 0x555a61, track = 0x464b52;
	const uint32_t spindle = 0x3a3e44, arm = 0x75683f;
	/* the case, its corners taken off, and its screws */
	rect(p, x + 1, y + 5, 50, 38, rim);
	rect(p, x, y + 6, 52, 36, rim);
	rect(p, x + 2, y + 7, 48, 34, body);
	rect(p, x + 46, y + 9, 2, 2, rim);
	rect(p, x + 46, y + 37, 2, 2, rim);
	rect(p, x + 30, y + 37, 2, 2, rim);
	disc(p, x + 20, y + 24, 16, platter);
	disc(p, x + 20, y + 24, 11, track);
	disc(p, x + 20, y + 24, 10, platter);
	disc(p, x + 20, y + 24, 4, spindle);
	disc(p, x + 20, y + 24, 1, 0);
	/* the arm, from its pivot to the head over the platter */
	stroke(p, x + 42, y + 31, x + 30, y + 27, 1, arm);
	rect(p, x + 27, y + 25, 4, 3, arm);
	disc(p, x + 42, y + 31, 3, arm);
	disc(p, x + 42, y + 31, 1, body);
}

static void draw_cd(dpanel_t *p, int x, int y, int on)
{
	int cx = x + 21, cy = y + 24;
	if (!on) {
		ring(p, cx, cy, 21, COL_GHOST);
		ring(p, cx, cy, 7, COL_GHOST);
		return;
	}
	const uint32_t face = 0x50565d, edge = 0x444950, shine = 0x7a828b;
	const uint32_t hub = 0x2c3036, hubring = 0x454a51;
	disc(p, cx, cy, 21, face);
	disc(p, cx, cy, 20, edge);
	disc(p, cx, cy, 19, face);
	/* the light on it: two bands across the middle, a tint beside each */
	stroke(p, cx + 7, cy - 7, cx + 12, cy - 12, 2, shine);
	stroke(p, cx + 10, cy - 5, cx + 15, cy - 9, 1, 0x5c7d76);
	stroke(p, cx - 7, cy + 7, cx - 12, cy + 12, 2, shine);
	stroke(p, cx - 10, cy + 5, cx - 15, cy + 9, 1, 0x7d6d58);
	disc(p, cx, cy, 8, hub);
	disc(p, cx, cy, 6, hubring);
	disc(p, cx, cy, 5, hub);
	disc(p, cx, cy, 3, 0);
}

/* a light: a small bar, as on a drive's front */
static void draw_led(dpanel_t *p, int x, int y, uint32_t c)
{
	frame(p, x, y, LED_W, LED_H, COL_LED_RIM);
	rect(p, x + 1, y + 1, LED_W - 2, LED_H - 2, c);
}

static void draw_leds(dpanel_t *p, int y, const dpanel_drive_t *d)
{
	draw_led(p, p->x + LED_RD_X, y + LED_Y, d->rd ? COL_RD_ON : COL_RD_OFF);
	/* (nothing is written to a CD: one light) */
	if (d->kind != DPANEL_CD)
		draw_led(p, p->x + LED_WR_X, y + LED_Y, d->wr ? COL_WR_ON : COL_WR_OFF);
}

static void draw_card(dpanel_t *p, int y, const dpanel_drive_t *d)
{
	int x = p->x;
	rect(p, x, y, DPANEL_W, CARD_H, 0);
	if (d->kind == DPANEL_FLOPPY)
		draw_floppy(p, x + 4, y, d->loaded);
	else if (d->kind == DPANEL_HD)
		draw_hd(p, x + 4, y, d->loaded);
	else
		draw_cd(p, x + 4, y, d->loaded);
	text(p, x + 68, y, d->label, 1, d->loaded ? COL_LABEL : COL_DIM);
	draw_leds(p, y, d);
	tiny(p, x + LED_RD_X + 3, y + LED_Y + LED_H + 3, 0, COL_TINY);
	if (d->kind != DPANEL_CD)
		tiny(p, x + LED_WR_X + 3, y + LED_Y + LED_H + 3, 1, COL_TINY);
	text(p, x + 4, y + 52, d->loaded ? d->name : "empty", 1, d->loaded ? COL_NAME : COL_EMPTY);
}

static void draw_mark(dpanel_t *p, int y)
{
	/* "ESPC386", twice the font's size: 112 pixels */
	text(p, p->x + 4, y, "ESPC", 2, COL_MARK);
	text(p, p->x + 4 + 4 * 16, y, "386", 2, COL_MARK2);
	rect(p, p->x + 4, y + 36, DPANEL_W - 8, 1, COL_RULE);
	rect(p, p->x + 4, y + 36, 16, 1, COL_RULE2);
}

int dpanel_update(dpanel_t *p, int x, const dpanel_state_t *want, dpanel_flush_fn *flush)
{
	int calls = 0, refused = 0, y, h;
	if (want && (x < 0 || x + DPANEL_W > p->frame_w || want->n < 0 ||
		     want->n > DPANEL_MAX_DRIVES))
		refused = 1;
	if (want && !refused) {
		dpanel_extent(p, want->n, &y, &h);
		if (y < 0)
			refused = 1;
	}
	if (refused)
		want = NULL;
	if (p->drawn && (!want || x != p->x || want->n != p->shown.n)) {
		/* gone, or somewhere else: its old place black */
		dpanel_extent(p, p->shown.n, &y, &h);
		rect(p, p->x, y, DPANEL_W, h, 0);
		flush(y, h);
		calls++;
		p->drawn = 0;
	}
	if (!want)
		return refused ? -1 : calls;
	dpanel_extent(p, want->n, &y, &h);
	if (!p->drawn) {
		p->x = x;
		rect(p, x, y, DPANEL_W, h, 0);
		draw_mark(p, y);
		for (int i = 0; i < want->n; i++)
			draw_card(p, y + MARK_H + i * PITCH, &want->d[i]);
		flush(y, h);
		p->shown = *want;
		p->drawn = 1;
		return calls + 1;
	}
	for (int i = 0; i < want->n; i++) {
		const dpanel_drive_t *w = &want->d[i];
		dpanel_drive_t *s = &p->shown.d[i];
		int cy = y + MARK_H + i * PITCH;
		if (w->kind != s->kind || w->loaded != s->loaded ||
		    strcmp(w->label, s->label) != 0 || strcmp(w->name, s->name) != 0) {
			draw_card(p, cy, w);
			flush(cy, CARD_H);
			calls++;
		} else if (w->rd != s->rd || w->wr != s->wr) {
			draw_leds(p, cy, w);
			flush(cy + LED_Y, LED_H);
			calls++;
		}
		*s = *w;
	}
	return calls;
}

void dpanel_name(const char *path, char *out)
{
	const char *base = strrchr(path, '/');
	base = base ? base + 1 : path;
	if (!*base && *path)
		base = "?";     /* (a path that ends in a slash: no name to show) */
	size_t n = strlen(base);
	if (n > DPANEL_NAME_MAX) {
		memcpy(out, base, DPANEL_NAME_MAX - 1);
		out[DPANEL_NAME_MAX - 1] = (char) 0xaf;        /* >> in the PC's font */
		out[DPANEL_NAME_MAX] = 0;
	} else {
		memcpy(out, base, n + 1);
	}
}

int dpanel_led(dpanel_led_t *l, uint32_t count, uint32_t now_ms)
{
	if (count != l->seen) {
		l->seen = count;
		l->at = now_ms;
		l->lit = 1;
	} else if (l->lit && now_ms - l->at >= DPANEL_LED_MS) {
		l->lit = 0;
	}
	return l->lit;
}
