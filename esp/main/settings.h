/*
 * Settings the user changes while the PC runs: how big the picture is on
 * HDMI, the sound volume and so on.  They are kept in NVS and changed from
 * the on-screen menu (overlay.c), the web page (web.c) and the serial
 * console (dmconsole.c), which all go through here.  A change is in force
 * at once: nothing here needs the PC reset.  (A setting that does will need
 * more than this has: what is wanted apart from what is in force, and a way
 * to say so to the user.)  Built with USE_DISKMGR.
 *
 * A setting is a whole number: one of a list of named values (the number is
 * its place in the list), or a number between two ends.
 */
#ifndef SETTINGS_H
#define SETTINGS_H

#include <stddef.h>

enum {
	SET_SCALE,      /* HDMI_VIEW_... (hdmi_scale.h) */
	SET_FILTER,     /* 0 sharp, 1 smooth */
	SET_GFX_FPS,    /* looks at a graphics picture a second */
	SET_VOLUME,     /* 0 (off) .. 100 */
	SET_PANEL,      /* the drive panel beside the picture: 0 off, 1 on */
	SET_COUNT
};

enum {
	SET_OK = 0,
	SET_ERR_VALUE,      /* not a value this setting takes */
	SET_ERR_NOTSAVED,   /* in force, but NVS did not take it: gone at the next start */
	SET_ERR_DEVICE,     /* what it is for did not take it (the sound chip) */
};

typedef struct {
	const char *key;            /* "scale": its name in NVS, the API and the console */
	const char *label;          /* "Picture size" */
	const char *help;           /* a sentence or two for the user; \n between lines
				       of at most 59 characters, and at most
				       SET_HELP_LINES of them (the menu's room) */
	/* a list: the values' names in the API ("4:3") and for the user
	   ("Full height, 4:3"), NULL after the last, as many of each; both
	   NULL for a number.  The value is the place in the list, and that
	   is what NVS holds: add at the end only. */
	const char *const *values;
	const char *const *names;
	int min, max, step;         /* a number: its ends and the menu's step */
	const char *unit;           /* a number: "%", or "" */
	const char *zero;           /* a number: what 0 is called ("Off"), or NULL */
	int def;
} setting_info_t;

/* lines of help the menu has room for (overlay.c checks it against its rows) */
#define SET_HELP_LINES 7
#define SET_LABEL_MAX 18

/* After NVS is up (diskmgr_init()): reads what is stored and puts it in force. */
void settings_init(void);
const setting_info_t *settings_info(int id);
int settings_find(const char *key);            /* an id, or -1 */
int settings_get(int id);
/* Puts a value in force (any task).  It is not stored until settings_save(),
   so that a key held down in a menu does not write flash every time.
   SET_OK, SET_ERR_VALUE (also for an id that is none), SET_ERR_DEVICE (the
   value is the setting's now, but what it is for did not take it). */
int settings_set(int id, int value);
/* Stores what is not stored yet.  SET_OK or SET_ERR_NOTSAVED. */
int settings_save(void);
/* All back to what they were made with, and stored.  SET_OK, SET_ERR_DEVICE
   or SET_ERR_NOTSAVED. */
int settings_defaults(void);
/* The value after (dir 1) or before (dir -1) the one in force: a list goes
   round, a number stops at its ends. */
int settings_next(int id, int dir);
/* "4:3", "80": a value as the API and the console write it, and back
   (0, or SET_ERR_VALUE). */
void settings_value_text(int id, int value, char *out, size_t size);
int settings_parse(int id, const char *text, int *value);
/* "Full height, 4:3", "80 %", "Off": for the user */
void settings_value_name(int id, int value, char *out, size_t size);
const char *settings_strerror(int err);

/* lcd_hdmi_lt8912b.c */
void lcd_view_set(int view, int smooth);
/* the drive panel in the bar left of the picture */
void lcd_panel_set(int on);
/* "640x400 shown 960x720" */
void lcd_view_describe(char *out, size_t size);
/* i2s.c: 0 (silent) .. 100; 0, or -1 when the codec did not take it */
int i2s_set_volume(int percent);

#endif /* SETTINGS_H */
