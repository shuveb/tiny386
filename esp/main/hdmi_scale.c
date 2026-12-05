/*
 * Scaling the emulator's picture up into the HDMI frame: see hdmi_scale.h.
 *
 * Each destination line is made from one line of the picture, or from two
 * mixed; a line of the picture is first scaled across into a buffer of
 * 0x00RRGGBB words (two are kept, since the next destination line mostly
 * needs one of them again), then written to the frame four pixels as three
 * words.  The frame is in PSRAM on the board and the writes to it are what
 * costs time, so nothing is written that did not have to be.
 */
#include <stddef.h>
#include "hdmi_scale.h"

#define W_ONE 32        /* weights are parts of W_ONE */
#define W_BITS 6        /* and take this many bits of a map entry */
#define W_MASK ((1 << W_BITS) - 1)
_Static_assert(W_ONE <= W_MASK, "a weight does not fit its bits");
_Static_assert(HDMI_SCALE_MAX_SRC < (1 << (16 - W_BITS)), "a picture's column does not fit a map entry");

/* An RGB565 pixel as B, G, R bytes from the lowest up, each widened by
   repeating its top bits (as lcd_draw_lines() does unscaled). */
static inline uint32_t rgb565_to_888(uint32_t c)
{
	uint32_t v = ((c & 0x1f) << 3) | ((c & 0x7e0) << 5) | ((c & 0xf800) << 8);
	return v | ((v >> 5) & 0x070007) | ((v >> 6) & 0x000300);
}

/* a * (W_ONE - w) + b * w, rounded, for each of the three bytes */
static inline uint32_t mix(uint32_t a, uint32_t b, uint32_t w)
{
	uint32_t rb = ((a & 0xff00ff) * (W_ONE - w) + (b & 0xff00ff) * w + 0x100010) >> 5;
	uint32_t g = ((a & 0x00ff00) * (W_ONE - w) + (b & 0x00ff00) * w + 0x001000) >> 5;
	return (rb & 0xff00ff) | (g & 0x00ff00);
}

unsigned hdmi_scale_mem(int frame_w, int frame_h)
{
	return 2 * frame_w * sizeof(uint32_t) + (frame_w + frame_h) * sizeof(uint16_t);
}

void hdmi_scale_init(hdmi_scale_t *s, void *mem, int frame_w, int frame_h)
{
	s->frame_w = frame_w;
	s->frame_h = frame_h;
	s->line[0] = mem;
	s->line[1] = s->line[0] + frame_w;
	s->xmap = (uint16_t *) (s->line[1] + frame_w);
	s->ymap = s->xmap + frame_w;
	s->line_src[0] = s->line_src[1] = -1;
	s->sw = s->sh = s->dw = s->dh = 0;
}

void hdmi_scale_fit(int view, int sw, int sh, int frame_w, int frame_h,
		    int *dx, int *dy, int *dw, int *dh)
{
	/* the shape to keep: aw to ah */
	int aw = view == HDMI_VIEW_43 ? 4 : sw;
	int ah = view == HDMI_VIEW_43 ? 3 : sh;
	int w, h;
	if ((int64_t) frame_h * aw <= (int64_t) frame_w * ah) {
		/* the height is what stops it */
		h = frame_h;
		w = (int) ((int64_t) frame_h * aw / ah);
	} else {
		w = frame_w;
		h = (int) ((int64_t) frame_w * ah / aw);
	}
	w &= ~3;
	*dw = w;
	*dh = h;
	*dx = ((frame_w - w) / 2) & ~3;
	*dy = (frame_h - h) / 2;
}

void hdmi_scale_fit_beside(int view, int sw, int sh, int frame_w, int frame_h, int left,
			   int *dx, int *dy, int *dw, int *dh)
{
	hdmi_scale_fit(view, sw, sh, frame_w, frame_h, dx, dy, dw, dh);
	if (*dx >= left || left >= frame_w)
		return;
	hdmi_scale_fit(view, sw, sh, frame_w - left, frame_h, dx, dy, dw, dh);
	*dx += left;
}

/* n_dst entries for n_src pixels, n_dst >= n_src */
static void build_map(uint16_t *map, int n_dst, int n_src, int smooth)
{
	for (int d = 0; d < n_dst; d++) {
		int i, w = 0;
		if (smooth) {
			/* the destination pixel covers start .. end of the
			   picture, in units of 1 / n_dst of a pixel: no more
			   than one pixel wide, so it lies on two at most */
			int64_t start = (int64_t) d * n_src, end = start + n_src;
			i = (int) (start / n_dst);
			int64_t over = end - (int64_t) (i + 1) * n_dst;
			if (over > 0)
				w = (int) ((over * W_ONE + n_src / 2) / n_src);
			if (w >= W_ONE) {
				i++;
				w = 0;
			}
		} else {
			/* the pixel under its middle */
			i = (int) (((int64_t) 2 * d + 1) * n_src / (2 * n_dst));
		}
		if (i >= n_src - 1) {
			i = n_src - 1;
			w = 0;          /* there is no next one */
		}
		map[d] = (uint16_t) (i << W_BITS | w);
	}
}

int hdmi_scale_setup(hdmi_scale_t *s, int sx, int sy, int sw, int sh,
		     int dx, int dy, int dw, int dh, int smooth)
{
	if (sw < 1 || sh < 1 || sw > HDMI_SCALE_MAX_SRC || sh > HDMI_SCALE_MAX_SRC ||
	    dw < sw || dh < sh || (dw & 3) || (dx & 3) || sx < 0 || sy < 0 || dx < 0 || dy < 0 ||
	    dx + dw > s->frame_w || dy + dh > s->frame_h)
		return -1;
	s->sx = sx; s->sy = sy; s->sw = sw; s->sh = sh;
	s->dx = dx; s->dy = dy; s->dw = dw; s->dh = dh;
	build_map(s->xmap, dw, sw, smooth);
	build_map(s->ymap, dh, sh, smooth);
	s->line_src[0] = s->line_src[1] = -1;
	return 0;
}

/* Pixels a .. b - 1 of n_src reach these of n_dst: all whose part of the
   picture touches them (which also holds every one whose middle is in
   them).  0: none. */
static int span(int a, int b, int n_src, int n_dst, int *d0, int *d1)
{
	if (a < 0)
		a = 0;
	if (b > n_src)
		b = n_src;
	if (a >= b)
		return 0;
	*d0 = (int) ((int64_t) a * n_dst / n_src);
	*d1 = (int) (((int64_t) b * n_dst + n_src - 1) / n_src);
	return 1;
}

int hdmi_scale_span(const hdmi_scale_t *s, int x, int y, int w, int h,
		    int *ox, int *oy, int *ow, int *oh)
{
	int x0, x1, y0, y1;
	if (s->sw < 1 ||
	    !span(x - s->sx, x + w - s->sx, s->sw, s->dw, &x0, &x1) ||
	    !span(y - s->sy, y + h - s->sy, s->sh, s->dh, &y0, &y1))
		return 0;
	x0 &= ~3;
	x1 = (x1 + 3) & ~3;     /* dw is a multiple of four: still inside */
	*ox = s->dx + x0;
	*ow = x1 - x0;
	*oy = s->dy + y0;
	*oh = y1 - y0;
	return 1;
}

/* columns c0 .. c1 - 1 of the destination from one line of the picture */
static void scale_across(const hdmi_scale_t *s, const uint16_t *src, uint32_t *out,
			 int c0, int c1)
{
	const uint16_t *map = s->xmap;
	for (int c = c0; c < c1; c++) {
		unsigned m = map[c], i = m >> W_BITS, w = m & W_MASK;
		uint32_t a = src[i];
		if (w == 0) {
			out[c] = rgb565_to_888(a);
		} else {
			uint32_t b = src[i + 1];
			out[c] = a == b ? rgb565_to_888(a) :
				mix(rgb565_to_888(a), rgb565_to_888(b), w);
		}
	}
}

/* line l of the picture scaled across, in the buffer that does not hold
   line keep */
static int get_line(hdmi_scale_t *s, const uint16_t *fb, int fb_w, int l, int keep,
		    int c0, int c1)
{
	int k;
	if (s->line_src[0] == l)
		return 0;
	if (s->line_src[1] == l)
		return 1;
	k = s->line_src[0] == keep ? 1 : 0;
	scale_across(s, fb + (size_t) (s->sy + l) * fb_w + s->sx, s->line[k], c0, c1);
	s->line_src[k] = l;
	return k;
}

void hdmi_scale_draw(hdmi_scale_t *s, const uint16_t *fb, int fb_w,
		     uint8_t *frame, int ox, int oy, int ow, int oh)
{
	int c0 = ox - s->dx, c1 = c0 + ow, frame_w = s->frame_w;
	/* the buffers hold other columns, or what the picture was before */
	s->line_src[0] = s->line_src[1] = -1;
	for (int y = oy; y < oy + oh; y++) {
		unsigned m = s->ymap[y - s->dy];
		int l = m >> W_BITS;
		uint32_t w = m & W_MASK;
		const uint32_t *a = s->line[get_line(s, fb, fb_w, l, w ? l + 1 : -1, c0, c1)] + c0;
		uint32_t *d = (uint32_t *) (frame + ((size_t) y * frame_w + ox) * 3);
		if (w == 0) {
			for (int n = ow / 4; n > 0; n--) {
				uint32_t v1 = a[1], v2 = a[2];
				d[0] = a[0] | (v1 << 24);
				d[1] = (v1 >> 8) | (v2 << 16);
				d[2] = (v2 >> 16) | (a[3] << 8);
				a += 4;
				d += 3;
			}
		} else {
			const uint32_t *b = s->line[get_line(s, fb, fb_w, l + 1, l, c0, c1)] + c0;
			for (int n = ow / 4; n > 0; n--) {
				uint32_t v0 = a[0] == b[0] ? a[0] : mix(a[0], b[0], w);
				uint32_t v1 = a[1] == b[1] ? a[1] : mix(a[1], b[1], w);
				uint32_t v2 = a[2] == b[2] ? a[2] : mix(a[2], b[2], w);
				uint32_t v3 = a[3] == b[3] ? a[3] : mix(a[3], b[3], w);
				d[0] = v0 | (v1 << 24);
				d[1] = (v1 >> 8) | (v2 << 16);
				d[2] = (v2 >> 16) | (v3 << 8);
				a += 4;
				b += 4;
				d += 3;
			}
		}
	}
}
