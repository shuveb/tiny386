/*
 * Scaling the emulator's picture up into the HDMI frame
 * (lcd_hdmi_lt8912b.c).  Nothing here knows the board: the same code is
 * built on a computer by dos/tools/scale-test.sh.
 *
 * The picture is a rectangle of the emulator's RGB565 buffer (the part the
 * guest's video mode fills); it is drawn into a rectangle of the RGB888
 * frame that is never smaller.  Only the part of the frame that a changed
 * part of the picture reaches is written.
 */
#ifndef HDMI_SCALE_H
#define HDMI_SCALE_H

#include <stdint.h>

/* How big the picture is shown */
enum {
	HDMI_VIEW_1X,      /* a pixel for a pixel (no scaling: not done here) */
	HDMI_VIEW_43,      /* the frame's full height, 4:3 as on a PC's monitor */
	HDMI_VIEW_SQUARE,  /* as big as fits with the picture's own shape */
	HDMI_VIEW_N
};

#define HDMI_SCALE_MAX_SRC 1023    /* the picture's width and height at most */

typedef struct {
	int sx, sy, sw, sh;     /* the picture in the emulator's buffer */
	int dx, dy, dw, dh;     /* where it goes in the frame */
	int frame_w, frame_h;   /* the frame the memory was made for */
	/* For every column and line of the destination: the picture's column
	   (line) it shows, << 6, and how much of the next one is mixed in,
	   0 to 31 of 32. */
	uint16_t *xmap, *ymap;
	/* two lines of the picture scaled across, as 0x00RRGGBB */
	uint32_t *line[2];
	int line_src[2];
} hdmi_scale_t;

/* The memory hdmi_scale_setup() needs for a frame of that size, and handing
   it over (mem aligned for a uint32_t).  The destination of every setup has
   to lie in that frame. */
unsigned hdmi_scale_mem(int frame_w, int frame_h);
void hdmi_scale_init(hdmi_scale_t *s, void *mem, int frame_w, int frame_h);

/* Where a picture of sw x sh goes in a frame of frame_w x frame_h: as big as
   fits, in the middle, never another shape than the view asks for (4:3, or
   sw:sh).  The width and the left edge are multiples of four. */
void hdmi_scale_fit(int view, int sw, int sh, int frame_w, int frame_h,
		    int *dx, int *dy, int *dw, int *dh);

/* The same with the frame's first `left` columns (a multiple of four) kept
   free, for the drive panel: where hdmi_scale_fit() puts the picture if
   that leaves them free, else as big as fits in the rest of the frame, in
   the middle of that. */
void hdmi_scale_fit_beside(int view, int sw, int sh, int frame_w, int frame_h, int left,
			   int *dx, int *dy, int *dw, int *dh);

/* smooth: a destination pixel is the mean of what it covers of the picture
   (even widths, soft edges); else the one pixel in its middle (hard edges,
   uneven widths when the factor is not a whole number).
   Returns 0, or -1 for sizes it cannot do: a destination smaller than the
   picture or outside the frame, edges not in fours (then nothing is set up,
   and what was set up before stays). */
int hdmi_scale_setup(hdmi_scale_t *s, int sx, int sy, int sw, int sh,
		     int dx, int dy, int dw, int dh, int smooth);

/* The part of the frame that columns x .. x + w - 1 of lines y .. y + h - 1
   of the buffer reach (columns in fours).  0: none of it is in the picture. */
int hdmi_scale_span(const hdmi_scale_t *s, int x, int y, int w, int h,
		    int *ox, int *oy, int *ow, int *oh);

/* Draw that part.  fb: the emulator's buffer, fb_w pixels a line; frame:
   B, G, R bytes, the width given to hdmi_scale_init() a line, on a word
   boundary, with that width * 3 a multiple of four. */
void hdmi_scale_draw(hdmi_scale_t *s, const uint16_t *fb, int fb_w,
		     uint8_t *frame, int ox, int oy, int ow, int oh);

#endif /* HDMI_SCALE_H */
