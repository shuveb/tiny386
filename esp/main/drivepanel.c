/*
 * The drive panel on HDMI: see drivepanel.h.
 *
 * Small, and in the frame's top left corner.  From the top: the mark
 * (MARK_H lines), then a card for each drive, PITCH lines apart.  A card,
 * from its own top left (the strip's column LEFT):
 *
 *   x 0..23, y 0..19     the drawing
 *   x 30.., y 1..7       the drive's letter
 *   x 30..37, 41..48     the lights, y 12..14
 *   x 0.., y 24..30      the image's name
 *
 * The text is a thin 5x7 font of its own (the classic dot matrix set), a
 * column of space between letters.
 */
#include <string.h>
#include "drivepanel.h"

#define TOP 8           /* the mark's first line in the frame */
#define LEFT 6          /* everything's first column in the strip */
#define MARK_H 18       /* the mark, its rule and the space under it */
#define CARD_H 32
#define PITCH 40
#define LED_Y 12        /* a light's first line in its card */
#define LED_H DPANEL_LED_LINES
#define LED_W 8
#define LED_RD_X 30
#define LED_WR_X 41

/* Colours, 0xRRGGBB, on the bar's black: the Monokai set, bright on dark.
   Text and small parts have the full colours; the drawings' bigger surfaces
   are those colours toned down, so that a card does not outshine the PC's
   picture beside it. */
#define MK_WHITE   0xf8f8f2
#define MK_PINK    0xf92672
#define MK_GREEN   0xa6e22e
#define MK_YELLOW  0xe6db74
#define MK_ORANGE  0xfd971f
#define MK_BLUE    0x66d9ef
#define MK_PURPLE  0xae81ff
#define MK_GREY    0x75715e     /* Monokai's comments */
#define MK_LINE    0x49483e     /* its line highlight */

#define COL_MARK     MK_WHITE
#define COL_MARK2    MK_PINK    /* "386" */
#define COL_RULE     MK_LINE
#define COL_RULE2    MK_PINK
#define COL_LABEL    MK_BLUE    /* the drive's letter */
#define COL_NAME     MK_WHITE
#define COL_DIM      MK_GREY    /* an empty drive's letter and "empty" */
#define COL_GHOST    MK_LINE    /* an empty drive's drawing: outlines */
#define COL_RD_ON    MK_GREEN
#define COL_RD_OFF   0x26340b
#define COL_WR_ON    MK_PINK
#define COL_WR_OFF   0x3d0a1d

/* 0x20 to 0x7f, five columns each, the top line in bit 0; 0x7f is "..." */
static const uint8_t font5x7[96][5] = {
	{ 0x00, 0x00, 0x00, 0x00, 0x00 },	/*   */
	{ 0x00, 0x00, 0x5f, 0x00, 0x00 },	/* ! */
	{ 0x00, 0x07, 0x00, 0x07, 0x00 },	/* " */
	{ 0x14, 0x7f, 0x14, 0x7f, 0x14 },	/* # */
	{ 0x24, 0x2a, 0x7f, 0x2a, 0x12 },	/* $ */
	{ 0x23, 0x13, 0x08, 0x64, 0x62 },	/* % */
	{ 0x36, 0x49, 0x55, 0x22, 0x50 },	/* & */
	{ 0x00, 0x05, 0x03, 0x00, 0x00 },	/* ' */
	{ 0x00, 0x1c, 0x22, 0x41, 0x00 },	/* ( */
	{ 0x00, 0x41, 0x22, 0x1c, 0x00 },	/* ) */
	{ 0x14, 0x08, 0x3e, 0x08, 0x14 },	/* * */
	{ 0x08, 0x08, 0x3e, 0x08, 0x08 },	/* + */
	{ 0x00, 0x50, 0x30, 0x00, 0x00 },	/* , */
	{ 0x08, 0x08, 0x08, 0x08, 0x08 },	/* - */
	{ 0x00, 0x60, 0x60, 0x00, 0x00 },	/* . */
	{ 0x20, 0x10, 0x08, 0x04, 0x02 },	/* / */
	{ 0x3e, 0x51, 0x49, 0x45, 0x3e },	/* 0 */
	{ 0x00, 0x42, 0x7f, 0x40, 0x00 },	/* 1 */
	{ 0x42, 0x61, 0x51, 0x49, 0x46 },	/* 2 */
	{ 0x21, 0x41, 0x45, 0x4b, 0x31 },	/* 3 */
	{ 0x18, 0x14, 0x12, 0x7f, 0x10 },	/* 4 */
	{ 0x27, 0x45, 0x45, 0x45, 0x39 },	/* 5 */
	{ 0x3c, 0x4a, 0x49, 0x49, 0x30 },	/* 6 */
	{ 0x01, 0x71, 0x09, 0x05, 0x03 },	/* 7 */
	{ 0x36, 0x49, 0x49, 0x49, 0x36 },	/* 8 */
	{ 0x06, 0x49, 0x49, 0x29, 0x1e },	/* 9 */
	{ 0x00, 0x36, 0x36, 0x00, 0x00 },	/* : */
	{ 0x00, 0x56, 0x36, 0x00, 0x00 },	/* ; */
	{ 0x08, 0x14, 0x22, 0x41, 0x00 },	/* < */
	{ 0x14, 0x14, 0x14, 0x14, 0x14 },	/* = */
	{ 0x00, 0x41, 0x22, 0x14, 0x08 },	/* > */
	{ 0x02, 0x01, 0x51, 0x09, 0x06 },	/* ? */
	{ 0x32, 0x49, 0x79, 0x41, 0x3e },	/* @ */
	{ 0x7e, 0x11, 0x11, 0x11, 0x7e },	/* A */
	{ 0x7f, 0x49, 0x49, 0x49, 0x36 },	/* B */
	{ 0x3e, 0x41, 0x41, 0x41, 0x22 },	/* C */
	{ 0x7f, 0x41, 0x41, 0x22, 0x1c },	/* D */
	{ 0x7f, 0x49, 0x49, 0x49, 0x41 },	/* E */
	{ 0x7f, 0x09, 0x09, 0x09, 0x01 },	/* F */
	{ 0x3e, 0x41, 0x49, 0x49, 0x7a },	/* G */
	{ 0x7f, 0x08, 0x08, 0x08, 0x7f },	/* H */
	{ 0x00, 0x41, 0x7f, 0x41, 0x00 },	/* I */
	{ 0x20, 0x40, 0x41, 0x3f, 0x01 },	/* J */
	{ 0x7f, 0x08, 0x14, 0x22, 0x41 },	/* K */
	{ 0x7f, 0x40, 0x40, 0x40, 0x40 },	/* L */
	{ 0x7f, 0x02, 0x0c, 0x02, 0x7f },	/* M */
	{ 0x7f, 0x04, 0x08, 0x10, 0x7f },	/* N */
	{ 0x3e, 0x41, 0x41, 0x41, 0x3e },	/* O */
	{ 0x7f, 0x09, 0x09, 0x09, 0x06 },	/* P */
	{ 0x3e, 0x41, 0x51, 0x21, 0x5e },	/* Q */
	{ 0x7f, 0x09, 0x19, 0x29, 0x46 },	/* R */
	{ 0x46, 0x49, 0x49, 0x49, 0x31 },	/* S */
	{ 0x01, 0x01, 0x7f, 0x01, 0x01 },	/* T */
	{ 0x3f, 0x40, 0x40, 0x40, 0x3f },	/* U */
	{ 0x1f, 0x20, 0x40, 0x20, 0x1f },	/* V */
	{ 0x3f, 0x40, 0x38, 0x40, 0x3f },	/* W */
	{ 0x63, 0x14, 0x08, 0x14, 0x63 },	/* X */
	{ 0x07, 0x08, 0x70, 0x08, 0x07 },	/* Y */
	{ 0x61, 0x51, 0x49, 0x45, 0x43 },	/* Z */
	{ 0x00, 0x7f, 0x41, 0x41, 0x00 },	/* [ */
	{ 0x02, 0x04, 0x08, 0x10, 0x20 },	/* backslash */
	{ 0x00, 0x41, 0x41, 0x7f, 0x00 },	/* ] */
	{ 0x04, 0x02, 0x01, 0x02, 0x04 },	/* ^ */
	{ 0x40, 0x40, 0x40, 0x40, 0x40 },	/* _ */
	{ 0x00, 0x01, 0x02, 0x04, 0x00 },	/* ` */
	{ 0x20, 0x54, 0x54, 0x54, 0x78 },	/* a */
	{ 0x7f, 0x48, 0x44, 0x44, 0x38 },	/* b */
	{ 0x38, 0x44, 0x44, 0x44, 0x20 },	/* c */
	{ 0x38, 0x44, 0x44, 0x48, 0x7f },	/* d */
	{ 0x38, 0x54, 0x54, 0x54, 0x18 },	/* e */
	{ 0x08, 0x7e, 0x09, 0x01, 0x02 },	/* f */
	{ 0x0c, 0x52, 0x52, 0x52, 0x3e },	/* g */
	{ 0x7f, 0x08, 0x04, 0x04, 0x78 },	/* h */
	{ 0x00, 0x44, 0x7d, 0x40, 0x00 },	/* i */
	{ 0x20, 0x40, 0x44, 0x3d, 0x00 },	/* j */
	{ 0x7f, 0x10, 0x28, 0x44, 0x00 },	/* k */
	{ 0x00, 0x41, 0x7f, 0x40, 0x00 },	/* l */
	{ 0x7c, 0x04, 0x18, 0x04, 0x78 },	/* m */
	{ 0x7c, 0x08, 0x04, 0x04, 0x78 },	/* n */
	{ 0x38, 0x44, 0x44, 0x44, 0x38 },	/* o */
	{ 0x7c, 0x14, 0x14, 0x14, 0x08 },	/* p */
	{ 0x08, 0x14, 0x14, 0x18, 0x7c },	/* q */
	{ 0x7c, 0x08, 0x04, 0x04, 0x08 },	/* r */
	{ 0x48, 0x54, 0x54, 0x54, 0x20 },	/* s */
	{ 0x04, 0x3f, 0x44, 0x40, 0x20 },	/* t */
	{ 0x3c, 0x40, 0x40, 0x20, 0x7c },	/* u */
	{ 0x1c, 0x20, 0x40, 0x20, 0x1c },	/* v */
	{ 0x3c, 0x40, 0x30, 0x40, 0x3c },	/* w */
	{ 0x44, 0x28, 0x10, 0x28, 0x44 },	/* x */
	{ 0x0c, 0x50, 0x50, 0x50, 0x3c },	/* y */
	{ 0x44, 0x64, 0x54, 0x4c, 0x44 },	/* z */
	{ 0x00, 0x08, 0x36, 0x41, 0x00 },	/* { */
	{ 0x00, 0x00, 0x7f, 0x00, 0x00 },	/* | */
	{ 0x00, 0x41, 0x36, 0x08, 0x00 },	/* } */
	{ 0x08, 0x04, 0x08, 0x10, 0x08 },	/* ~ */
	{ 0x40, 0x00, 0x40, 0x00, 0x40 },	/* ... */
};

void dpanel_init(dpanel_t *p, uint8_t *frame, int frame_w, int frame_h)
{
	memset(p, 0, sizeof(*p));
	p->frame = frame;
	p->frame_w = frame_w;
	p->frame_h = frame_h;
}

void dpanel_forget(dpanel_t *p)
{
	p->drawn = 0;
}

void dpanel_extent(const dpanel_t *p, int n, int *y, int *h)
{
	(void) p;
	*h = MARK_H + (n > 0 ? (n - 1) * PITCH + CARD_H : 0);
	*y = TOP;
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

/* c over pixel x, y, a parts of 16 */
static void blend(dpanel_t *p, int x, int y, uint32_t c, int a)
{
	if (a <= 0 || x < p->x || x >= p->x + DPANEL_W || y < 0 || y >= p->frame_h)
		return;
	uint8_t *d = p->frame + ((size_t) y * p->frame_w + x) * 3;
	for (int k = 0; k < 3; k++, c >>= 8)
		d[k] = (uint8_t) ((d[k] * (16 - a) + (c & 0xff) * a + 8) / 16);
}

/*
 * Everything within r8 eighths of a pixel of the line from the middle of
 * pixel x0, y0 to the middle of x1, y1 (the same pixel: a disc), with soft
 * edges: each pixel gets the colour by how many of 16 points in it are
 * inside.  What is under it shows through at the edge, so the order of
 * drawing matters, and a card is always drawn from black.
 */
static void capsule(dpanel_t *p, int x0, int y0, int x1, int y1, int r8, uint32_t c)
{
	int reach = (r8 + 7) / 8;
	int xa = (x0 < x1 ? x0 : x1) - reach, xb = (x0 > x1 ? x0 : x1) + reach;
	int ya = (y0 < y1 ? y0 : y1) - reach, yb = (y0 > y1 ? y0 : y1) + reach;
	int vx = (x1 - x0) * 8, vy = (y1 - y0) * 8;
	int64_t vv = (int64_t) vx * vx + (int64_t) vy * vy;
	for (int y = ya; y <= yb; y++) {
		for (int x = xa; x <= xb; x++) {
			int in = 0;
			for (int s = 0; s < 16; s++) {
				/* the point, from the middle of pixel x0, y0 */
				int dx = (x - x0) * 8 + (s & 3) * 2 - 3;
				int dy = (y - y0) * 8 + (s >> 2) * 2 - 3;
				if (vv == 0) {
					in += dx * dx + dy * dy <= r8 * r8;
					continue;
				}
				int64_t t = (int64_t) dx * vx + (int64_t) dy * vy;
				t = t < 0 ? 0 : t > vv ? vv : t;
				/* (from the nearest point of the line, times vv) */
				int64_t ex = dx * vv - vx * t, ey = dy * vv - vy * t;
				in += ex * ex + ey * ey <= (int64_t) r8 * r8 * vv * vv;
			}
			blend(p, x, y, c, in);
		}
	}
}

/* a disc of r pixels around the middle of pixel cx, cy */
static void disc(dpanel_t *p, int cx, int cy, int r, uint32_t c)
{
	capsule(p, cx, cy, cx, cy, r * 8 + 4, c);
}

/* a line a pixel wide */
static void stroke(dpanel_t *p, int x0, int y0, int x1, int y1, uint32_t c)
{
	capsule(p, x0, y0, x1, y1, 5, c);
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

/* text in the 5x7 font, six columns a letter; only the dots are drawn.  A
   character the font has not is a "?". */
static void text(dpanel_t *p, int x, int y, const char *s, uint32_t c)
{
	for (; *s; s++, x += DPANEL_CHAR_W) {
		unsigned ch = (uint8_t) *s;
		const uint8_t *g = font5x7[ch >= 0x20 && ch <= 0x7f ? ch - 0x20 : '?' - 0x20];
		for (int col = 0; col < 5; col++)
			for (int r = 0; r < 7; r++)
				if (g[col] & (1 << r))
					rect(p, x + col, y + r, 1, 1, c);
	}
}

/* ---- the drawings, each in a box of 24x20 at x, y, from its left edge ---- */

/* a floppy's outline, filled: a rectangle with the top right corner cut */
static void floppy_shape(dpanel_t *p, int x, int y, int w, int h, uint32_t c)
{
	for (int i = 0; i < 3; i++) {
		rect(p, x, y + i, w - (3 - i), 1, c);
		blend(p, x + w - (3 - i), y + i, c, 8);     /* the slant's soft edge */
	}
	rect(p, x, y + 3, w, h - 3, c);
}

static void draw_floppy(dpanel_t *p, int x, int y, int on)
{
	if (!on) {
		floppy_shape(p, x, y, 18, 20, COL_GHOST);
		floppy_shape(p, x + 1, y + 1, 16, 18, 0);
		frame(p, x + 4, y, 9, 7, COL_GHOST);
		return;
	}
	const uint32_t body = 0x7a5cd6, metal = 0xc9c9c2, label = MK_YELLOW, ink = 0x8f8848;
	floppy_shape(p, x, y, 18, 20, body);
	/* the shutter and its window */
	rect(p, x + 4, y, 9, 7, metal);
	rect(p, x + 9, y + 1, 2, 5, body);
	/* the label */
	rect(p, x + 2, y + 11, 14, 9, label);
	rect(p, x + 4, y + 13, 10, 1, ink);
	rect(p, x + 4, y + 16, 10, 1, ink);
}

static void draw_hd(dpanel_t *p, int x, int y, int on)
{
	if (!on) {
		frame(p, x, y + 1, 24, 18, COL_GHOST);
		ring(p, x + 9, y + 10, 7, COL_GHOST);
		return;
	}
	const uint32_t rim = MK_GREY, body = 0x34352d, platter = 0x4fb4c8, track = 0x3d93a5;
	const uint32_t arm = MK_ORANGE;
	/* the case, its corners taken off */
	rect(p, x + 1, y + 1, 22, 18, rim);
	rect(p, x, y + 2, 24, 16, rim);
	rect(p, x + 1, y + 2, 22, 16, body);
	disc(p, x + 9, y + 10, 7, platter);
	disc(p, x + 9, y + 10, 4, track);
	disc(p, x + 9, y + 10, 3, platter);
	disc(p, x + 9, y + 10, 1, body);
	/* the arm, from its pivot to the head over the platter */
	stroke(p, x + 19, y + 14, x + 13, y + 11, arm);
	stroke(p, x + 19, y + 15, x + 13, y + 12, arm);
	disc(p, x + 19, y + 15, 1, arm);
}

static void draw_cd(dpanel_t *p, int x, int y, int on)
{
	int cx = x + 10, cy = y + 10;
	if (!on) {
		ring(p, cx, cy, 9, COL_GHOST);
		ring(p, cx, cy, 3, COL_GHOST);
		return;
	}
	const uint32_t face = 0xbdbdb6, edge = 0x8f8f89, hub = 0x34352d;
	disc(p, cx, cy, 9, edge);
	disc(p, cx, cy, 8, face);
	/* the light on it: a band of colours each way from the middle */
	stroke(p, cx + 3, cy - 4, cx + 5, cy - 7, MK_PINK);
	stroke(p, cx + 4, cy - 3, cx + 6, cy - 5, MK_ORANGE);
	stroke(p, cx + 4, cy - 2, cx + 7, cy - 4, MK_YELLOW);
	stroke(p, cx - 3, cy + 4, cx - 5, cy + 7, MK_BLUE);
	stroke(p, cx - 4, cy + 3, cx - 6, cy + 5, MK_GREEN);
	stroke(p, cx - 4, cy + 2, cx - 7, cy + 4, MK_PURPLE);
	disc(p, cx, cy, 3, hub);
	disc(p, cx, cy, 1, 0);
}

static void draw_leds(dpanel_t *p, int x, int y, const dpanel_drive_t *d)
{
	rect(p, x + LED_RD_X, y + LED_Y, LED_W, LED_H, d->rd ? COL_RD_ON : COL_RD_OFF);
	/* (nothing is written to a CD: one light) */
	if (d->kind != DPANEL_CD)
		rect(p, x + LED_WR_X, y + LED_Y, LED_W, LED_H, d->wr ? COL_WR_ON : COL_WR_OFF);
}

static void draw_card(dpanel_t *p, int y, const dpanel_drive_t *d)
{
	int x = p->x + LEFT;
	rect(p, p->x, y, DPANEL_W, CARD_H, 0);
	if (d->kind == DPANEL_FLOPPY)
		draw_floppy(p, x, y, d->loaded);
	else if (d->kind == DPANEL_HD)
		draw_hd(p, x, y, d->loaded);
	else
		draw_cd(p, x, y, d->loaded);
	text(p, x + 30, y + 1, d->label, d->loaded ? COL_LABEL : COL_DIM);
	draw_leds(p, x, y, d);
	text(p, x, y + 24, d->loaded ? d->name : "empty", d->loaded ? COL_NAME : COL_DIM);
}

static void draw_mark(dpanel_t *p, int y)
{
	int x = p->x + LEFT;
	text(p, x, y, "ESPC", COL_MARK);
	text(p, x + 4 * DPANEL_CHAR_W, y, "386", COL_MARK2);
	rect(p, x, y + 10, DPANEL_W - 2 * LEFT, 1, COL_RULE);
	rect(p, x, y + 10, 4 * DPANEL_CHAR_W - 1, 1, COL_RULE2);
}

int dpanel_update(dpanel_t *p, int x, const dpanel_state_t *want, dpanel_flush_fn *flush)
{
	int calls = 0, refused = 0, y, h;
	if (want && (x < 0 || x + DPANEL_W > p->frame_w || want->n < 0 ||
		     want->n > DPANEL_MAX_DRIVES))
		refused = 1;
	if (want && !refused) {
		dpanel_extent(p, want->n, &y, &h);
		if (y + h > p->frame_h)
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
			draw_leds(p, p->x + LEFT, cy, w);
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
		out[DPANEL_NAME_MAX - 1] = 0x7f;        /* "..." in the panel's font */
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
