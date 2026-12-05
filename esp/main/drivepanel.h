/*
 * The drive panel: a strip in the black bar left of the PC's picture on
 * HDMI that shows, under an "ESPC386" mark, every drive the PC has: a small
 * drawing of what is in it (floppy, hard disk, CD), its letter, the name of
 * the image, and two lights, read (green) and write (red; a CD drive has
 * only the first).  Dark on
 * purpose: dim colours on the bar's black, so that it does not pull the eye
 * from the picture.
 *
 * Nothing here knows the board: lcd_hdmi_lt8912b.c says what to show and
 * where and flushes what was drawn; dos/tools/panel-test.sh builds this on
 * a computer.
 */
#ifndef DRIVEPANEL_H
#define DRIVEPANEL_H

#include <stdint.h>

#define DPANEL_W 120            /* the strip's width (a multiple of four) */
_Static_assert(DPANEL_W % 4 == 0, "the scaler puts pictures on columns in fours");
#define DPANEL_MAX_DRIVES 5
#define DPANEL_NAME_MAX 14      /* characters of an image's name shown */
#define DPANEL_LED_LINES 6      /* a light's height: what a change of it redraws */
#define DPANEL_LED_MS 120       /* a light stays on this long after an access */

enum { DPANEL_FLOPPY, DPANEL_HD, DPANEL_CD };

typedef struct {
	uint8_t kind;           /* DPANEL_... */
	uint8_t loaded;         /* an image is in the drive */
	uint8_t rd, wr;         /* the lights */
	char label[4];          /* "A:", "CD" */
	char name[DPANEL_NAME_MAX + 1];   /* the image's (dpanel_name()) */
} dpanel_drive_t;

typedef struct {
	int n;
	dpanel_drive_t d[DPANEL_MAX_DRIVES];
} dpanel_state_t;

/* lines y .. y + h - 1 of the frame were drawn on */
typedef void dpanel_flush_fn(int y, int h);

typedef struct {
	uint8_t *frame;         /* B, G, R bytes, frame_w pixels a line */
	int frame_w, frame_h;
	const uint8_t *font;    /* 256 characters of 8x16, a byte a line */
	int x;                  /* the strip's left edge, when drawn */
	int drawn;              /* shown is on the frame */
	dpanel_state_t shown;
} dpanel_t;

void dpanel_init(dpanel_t *p, uint8_t *frame, int frame_w, int frame_h, const uint8_t *font);
/* The frame was cleared: nothing of the panel is on it any more. */
void dpanel_forget(dpanel_t *p);
/* Makes the frame show want with the strip's left edge at x, drawing only
   what differs from what is there: a light is DPANEL_LED_LINES lines, a drive whose image
   changed its own part, and all of it when it was not there, moves or has
   another number of drives.  want NULL: the panel goes (its place black).
   Returns the number of flush calls made (0: nothing changed), or -1 for
   a want that cannot be shown (a strip not all in the frame, more drives
   than DPANEL_MAX_DRIVES or than the frame's height takes): nothing is
   drawn then, and what was there goes. */
int dpanel_update(dpanel_t *p, int x, const dpanel_state_t *want, dpanel_flush_fn *flush);
/* The lines the panel takes for n drives: first line and height. */
void dpanel_extent(const dpanel_t *p, int n, int *y, int *h);

/* "/sdcard/HDD/DOS/GAMES.IMG" to "GAMES.IMG"; a name longer than
   DPANEL_NAME_MAX is cut and ends in the font's ">>" sign; "" stays "",
   a path with nothing after its last slash gives "?". */
void dpanel_name(const char *path, char *out /* DPANEL_NAME_MAX + 1 */);

/* A light: on when the drive's access count moved since the last look, and
   for DPANEL_LED_MS after, so that one sector read can be seen. */
typedef struct {
	uint32_t seen, at;
	uint8_t lit;
} dpanel_led_t;
int dpanel_led(dpanel_led_t *l, uint32_t count, uint32_t now_ms);

#endif /* DRIVEPANEL_H */
