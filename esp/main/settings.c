/*
 * Settings the user changes while the PC runs: see settings.h.
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "settings.h"
#include "hdmi_scale.h"

static const char *TAG = "settings";

/* (the value is the place in the list: HDMI_VIEW_... for scale) */
static const char *const scale_values[] = { "1x", "4:3", "square", NULL };
static const char *const scale_names[] = {
	"Actual size", "Full height, 4:3", "Largest, square pixels", NULL
};
_Static_assert(sizeof(scale_values) / sizeof(scale_values[0]) == HDMI_VIEW_N + 1,
	       "scale_values has to follow HDMI_VIEW_...");
static const char *const filter_values[] = { "sharp", "smooth", NULL };
static const char *const filter_names[] = { "Sharp", "Smooth", NULL };
static const char *const panel_values[] = { "off", "on", NULL };
static const char *const panel_names[] = { "Off", "On", NULL };

static const setting_info_t infos[SET_COUNT] = {
	[SET_SCALE] = {
		.key = "scale", .label = "Picture size",
		.help = "Actual size: one HDMI pixel for each dot the VGA puts\n"
			"out, small. Full height, 4:3: fills the height in the\n"
			"shape a PC monitor gives every mode. Largest, square\n"
			"pixels: as big as fits in the shape of the VGA's own\n"
			"dots (640x400 for a 320x200 mode); text is as wide as fits.\n"
			"The picture is never pulled out of shape to fill the\n"
			"screen. Bigger pictures cost the PC some speed.",
		.values = scale_values, .names = scale_names, .def = HDMI_VIEW_1X,
	},
	[SET_FILTER] = {
		.key = "filter", .label = "Scaling",
		.help = "For the two scaled sizes. Smooth: even letters and\n"
			"lines, slightly soft edges. Sharp: hard edges, but\n"
			"some rows and columns come out thicker than others.",
		.values = filter_values, .names = filter_names, .def = 1,
	},
	[SET_GFX_FPS] = {
		.key = "gfx_fps", .label = "Graphics refresh",
		.help = "How often a second a graphics picture is looked at for\n"
			"changes. More is smoother to watch and leaves the PC\n"
			"less time: games get fewer frames of their own done.\n"
			"Text is not affected.",
		.min = 5, .max = 30, .step = 5, .unit = "per second", .def = VGA_GRAPHIC_FPS_CAP,
	},
	[SET_VOLUME] = {
		.key = "volume", .label = "Volume",
		.help = "Of the headphone socket: Sound Blaster, AdLib and the\n"
			"PC speaker together. 0 is silence.",
		.min = 0, .max = 100, .step = 5, .unit = "%", .zero = "Off", .def = 80,
	},
	[SET_PANEL] = {
		.key = "panel", .label = "Drive panel",
		.help = "The small strip in the top left corner: which image is in\n"
			"each drive, with a green light for reads and a pink one for\n"
			"writes. Off: the bar is plain black. With it on, the\n"
			"widest pictures of Largest, square pixels (text, and\n"
			"640x350 graphics) are a little smaller, to leave it room.",
		.values = panel_values, .names = panel_names, .def = 1,
	},
};

/* vga.c reads this (VGA_GRAPHIC_FPS_VAR in the board header) */
volatile int settings_graphics_fps = VGA_GRAPHIC_FPS_CAP;

static int cur[SET_COUNT];      /* in force */
static int stored[SET_COUNT];   /* in NVS, or the default when nothing is */
static SemaphoreHandle_t lock;

const setting_info_t *settings_info(int id)
{
	return id >= 0 && id < SET_COUNT ? &infos[id] : NULL;
}

int settings_find(const char *key)
{
	for (int i = 0; i < SET_COUNT; i++)
		if (strcmp(infos[i].key, key) == 0)
			return i;
	return -1;
}

static int nvalues(const setting_info_t *in)
{
	int n = 0;
	while (in->values && in->values[n])
		n++;
	return n;
}

static int value_ok(int id, int value)
{
	const setting_info_t *in = &infos[id];
	if (in->values)
		return value >= 0 && value < nvalues(in);
	return value >= in->min && value <= in->max;
}

/* cur[] to where it does something.  SET_OK or SET_ERR_DEVICE. */
static int apply(int id)
{
	switch (id) {
	case SET_SCALE:
	case SET_FILTER:
#ifdef USE_LCD_HDMI_LT8912B
		lcd_view_set(cur[SET_SCALE], cur[SET_FILTER]);
#endif
		break;
	case SET_GFX_FPS:
		settings_graphics_fps = cur[SET_GFX_FPS];
		break;
	case SET_VOLUME:
		if (i2s_set_volume(cur[SET_VOLUME]) != 0)
			return SET_ERR_DEVICE;
		break;
	case SET_PANEL:
#ifdef USE_LCD_HDMI_LT8912B
		lcd_panel_set(cur[SET_PANEL]);
#endif
		break;
	}
	return SET_OK;
}

int settings_get(int id)
{
	return id >= 0 && id < SET_COUNT ? cur[id] : 0;
}

static void take(void)
{
	if (lock)
		xSemaphoreTake(lock, portMAX_DELAY);
}

static void give(void)
{
	if (lock)
		xSemaphoreGive(lock);
}

int settings_set(int id, int value)
{
	if (id < 0 || id >= SET_COUNT || !value_ok(id, value))
		return SET_ERR_VALUE;
	int err = SET_OK;
	take();
	if (cur[id] != value) {
		cur[id] = value;
		err = apply(id);
	}
	give();
	return err;
}

/* with the lock held */
static int save_locked(void)
{
	nvs_handle_t h;
	int dirty = 0;
	for (int i = 0; i < SET_COUNT; i++)
		dirty |= cur[i] != stored[i];
	if (!dirty)
		return SET_OK;
	const char *step = "open";
	esp_err_t err = nvs_open("settings", NVS_READWRITE, &h);
	if (err == ESP_OK) {
		for (int i = 0; i < SET_COUNT && err == ESP_OK; i++) {
			if (cur[i] != stored[i]) {
				step = infos[i].key;
				err = nvs_set_i32(h, infos[i].key, cur[i]);
			}
		}
		if (err == ESP_OK) {
			step = "commit";
			err = nvs_commit(h);
		}
		nvs_close(h);
	}
	if (err != ESP_OK) {
		/* (stored[] stays: the next save tries all of it again) */
		ESP_LOGE(TAG, "not stored (%s): %s", step, esp_err_to_name(err));
		return SET_ERR_NOTSAVED;
	}
	memcpy(stored, cur, sizeof(stored));
	return SET_OK;
}

int settings_save(void)
{
	take();
	int err = save_locked();
	give();
	return err;
}

int settings_defaults(void)
{
	int err = SET_OK;
	take();
	for (int i = 0; i < SET_COUNT; i++) {
		if (cur[i] != infos[i].def) {
			cur[i] = infos[i].def;
			int e = apply(i);
			if (!err)
				err = e;
		}
	}
	int saved = save_locked();
	give();
	return err ? err : saved;
}

int settings_next(int id, int dir)
{
	const setting_info_t *in = settings_info(id);
	if (!in)
		return 0;
	int v = cur[id];
	if (in->values) {
		int n = nvalues(in);
		return (v + (dir > 0 ? 1 : n - 1)) % n;
	}
	/* to the next multiple of the step that way */
	if (dir > 0)
		v = (v / in->step + 1) * in->step;
	else
		v = (v + in->step - 1) / in->step * in->step - in->step;
	return v < in->min ? in->min : v > in->max ? in->max : v;
}

void settings_value_text(int id, int value, char *out, size_t size)
{
	const setting_info_t *in = settings_info(id);
	if (!in || !value_ok(id, value))
		snprintf(out, size, "?");
	else if (in->values)
		snprintf(out, size, "%s", in->values[value]);
	else
		snprintf(out, size, "%d", value);
}

int settings_parse(int id, const char *text, int *value)
{
	const setting_info_t *in = settings_info(id);
	if (!in)
		return SET_ERR_VALUE;
	if (in->values) {
		for (int i = 0; in->values[i]; i++) {
			if (strcmp(in->values[i], text) == 0) {
				*value = i;
				return SET_OK;
			}
		}
		return SET_ERR_VALUE;
	}
	char *end;
	long v = strtol(text, &end, 10);
	if (end == text || *end || !value_ok(id, (int) v) || v != (int) v)
		return SET_ERR_VALUE;
	*value = (int) v;
	return SET_OK;
}

void settings_value_name(int id, int value, char *out, size_t size)
{
	const setting_info_t *in = settings_info(id);
	if (!in || !value_ok(id, value))
		snprintf(out, size, "?");
	else if (in->values)
		snprintf(out, size, "%s", in->names[value]);
	else if (value == 0 && in->zero)
		snprintf(out, size, "%s", in->zero);
	else
		snprintf(out, size, "%d %s", value, in->unit);
}

const char *settings_strerror(int err)
{
	switch (err) {
	case SET_OK: return "ok";
	case SET_ERR_VALUE: return "Not a value this setting takes";
	case SET_ERR_NOTSAVED:
		return "Changed, but it could not be stored: it is gone at the next start";
	case SET_ERR_DEVICE:
		return "The sound chip did not take the volume (see the serial log)";
	}
	return "Unknown error";
}

/* The table above, looked over once at start: a mistake in it is found at
   the first boot after it was made, with its place said, not later as a
   crash in a menu. */
static void check_table(void)
{
	for (int i = 0; i < SET_COUNT; i++) {
		const setting_info_t *in = &infos[i];
		const char *bad = NULL;
		int lines = 1;
		if (!in->key || !in->label || !in->help)
			bad = "key, label or help missing";
		else if (strlen(in->key) > 15)
			bad = "key longer than NVS takes (15)";
		else if (strlen(in->label) > SET_LABEL_MAX)
			bad = "label too long for the menu";
		else if (in->values) {
			int n = nvalues(in), m = 0;
			while (in->names && in->names[m])
				m++;
			if (n < 1 || n != m)
				bad = "values and names differ in number";
			else if (in->def < 0 || in->def >= n)
				bad = "default is none of the values";
		} else if (in->step < 1 || in->min < 0 || in->min > in->max || !in->unit)
			bad = "step, ends or unit of a number";
		else if (in->def < in->min || in->def > in->max)
			bad = "default outside the ends";
		for (const char *p = in->help; !bad && p && *p; ) {
			size_t n = strcspn(p, "\n");
			if (n > 59)
				bad = "a help line longer than the menu (59)";
			p += n;
			if (*p == '\n') {
				p++;
				lines++;
			}
		}
		if (!bad && lines > SET_HELP_LINES)
			bad = "more help lines than the menu shows";
		if (bad) {
			ESP_LOGE(TAG, "settings table, entry %d (%s): %s", i,
				 in->key ? in->key : "?", bad);
			abort();
		}
	}
}

void settings_init(void)
{
	nvs_handle_t h;
	check_table();
	lock = xSemaphoreCreateMutex();
	if (!lock)
		ESP_LOGE(TAG, "no lock: two changes at once may mix");
	for (int i = 0; i < SET_COUNT; i++)
		cur[i] = stored[i] = infos[i].def;
	/* (ESP_ERR_NVS_NOT_FOUND: nothing was ever stored) */
	esp_err_t err = nvs_open("settings", NVS_READONLY, &h);
	if (err == ESP_OK) {
		for (int i = 0; i < SET_COUNT; i++) {
			int32_t v;
			err = nvs_get_i32(h, infos[i].key, &v);
			if (err == ESP_ERR_NVS_NOT_FOUND)
				continue;
			if (err != ESP_OK) {
				ESP_LOGW(TAG, "%s not read (%s): the default is used",
					 infos[i].key, esp_err_to_name(err));
				continue;
			}
			if (value_ok(i, v)) {
				cur[i] = stored[i] = v;
			} else {
				/* from another version of the firmware, which
				   this one does not take: the default, and
				   that is stored at the next save */
				ESP_LOGW(TAG, "%s: stored value %d is none of its values: the default is used",
					 infos[i].key, (int) v);
				stored[i] = v;
			}
		}
		nvs_close(h);
	} else if (err != ESP_ERR_NVS_NOT_FOUND) {
		ESP_LOGE(TAG, "stored settings not read (%s): the defaults are used",
			 esp_err_to_name(err));
	}
	for (int i = 0; i < SET_COUNT; i++)
		apply(i);       /* (i2s.c logs a volume the codec did not take) */
	char scale[40], filter[16];
	settings_value_text(SET_SCALE, cur[SET_SCALE], scale, sizeof(scale));
	settings_value_text(SET_FILTER, cur[SET_FILTER], filter, sizeof(filter));
	ESP_LOGI(TAG, "scale %s, filter %s, graphics %d a second, volume %d, drive panel %s", scale, filter,
		 cur[SET_GFX_FPS], cur[SET_VOLUME], cur[SET_PANEL] ? "on" : "off");
}
#endif /* USE_DISKMGR */
