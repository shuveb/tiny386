/*
 * Serial console commands for the disk manager (DISKMGR_CONSOLE in the board
 * header), for testing without a keyboard or a browser: test scripts type
 * these on the USB-serial port the log comes out of.  One command a line:
 *
 *   dm state                    drives, images, job, network
 *   dm fd a|b <path>|-          floppy in or out
 *   dm hd c|d <path>|-          hard disk in or out (resets the PC)
 *   dm cd <path>|-              disc in the CD-ROM drive, or out (/sdcard/CDROM/X.ISO, X.BIN)
 *   dm reset | dm defaults
 *   dm create NAME.IMG <MB> empty|freedos    (any size from 32 to 32768)
 *   dm format erase [exfat|fat32]            (an unreadable card only)
 *   dm set                      the settings (settings.h) and their values
 *   dm set <key> <value>        change one: dm set scale 4:3, dm set volume 60
 *   dm set defaults
 *   dm heap                     free memory by kind
 *   dm time [<local time>]      the board's clock (hostclock.c): dm time 2026-12-07T07:15:00
 *   dm time zone <minutes>      its offset from UTC, east positive
 *   dm perf start|stop|cal      with PERF_DEBUG: sample the emulator, time
 *   dm perf hdmi off|on         memory, stop the HDMI read-out (perfdbg.c)
 *   dm key <key>[+<key>...] ... keys through the keyboard path (so the hot
 *                               key and the menu see them): ctrl+alt+f12,
 *                               up, down, left, right, enter, esc, a..z, 0..9
 *   dm type <text>              type text into the guest; \r is Enter
 *
 * The USB-Serial/JTAG receive FIFO is read by polling; nothing else in the
 * firmware reads it.
 */
#if defined(USE_DISKMGR) && defined(DISKMGR_CONSOLE)
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "hal/usb_serial_jtag_ll.h"
#include "esp_heap_caps.h"

#include "diskmgr.h"
#include "settings.h"
#include "hostclock.h"
#ifdef AUDIO_DEBUG
#include "audiodbg.h"
#endif
#ifdef PERF_DEBUG
#include "perfdbg.h"
#endif

static const struct { const char *name; int code; } keys[] = {
	{ "esc", 1 }, { "enter", 28 }, { "tab", 15 }, { "space", 57 }, { "bksp", 14 },
	{ "ctrl", 29 }, { "alt", 56 }, { "shift", 42 }, { "up", 103 }, { "down", 108 },
	{ "left", 105 }, { "right", 106 }, { "pgup", 104 }, { "pgdn", 109 },
	{ "home", 102 }, { "end", 107 }, { "minus", 12 },
	{ "f1", 59 }, { "f2", 60 }, { "f3", 61 }, { "f4", 62 }, { "f5", 63 }, { "f6", 64 },
	{ "f7", 65 }, { "f8", 66 }, { "f9", 67 }, { "f10", 68 }, { "f11", 87 }, { "f12", 88 },
};

/* US layout: the key and whether Shift is held, for an ASCII character */
static int char_key(int ch, int *shift)
{
	static const char plain[] = "\x1b" "1234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
	static const char shifted[] = "\0!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0\0\0\0";
	for (int i = 0; i < (int) sizeof(plain) - 1; i++) {
		if (plain[i] && plain[i] == ch) {
			*shift = 0;
			return i + 1;
		}
		if (i < (int) sizeof(shifted) - 1 && shifted[i] && shifted[i] == ch) {
			*shift = 1;
			return i + 1;
		}
	}
	return 0;
}

static int key_by_name(const char *name)
{
	int shift;
	for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
		if (strcmp(keys[i].name, name) == 0)
			return keys[i].code;
	return name[0] && !name[1] ? char_key(name[0], &shift) : 0;
}

static void press(int code, int ms)
{
	kbd_event(1, code);
	vTaskDelay(pdMS_TO_TICKS(ms));
	kbd_event(0, code);
	vTaskDelay(pdMS_TO_TICKS(ms));
}

static void cmd_key(char *arg)
{
	for (char *combo = strtok(arg, " "); combo; combo = strtok(NULL, " ")) {
		int codes[4], n = 0;
		char *save = NULL;
		for (char *k = strtok_r(combo, "+", &save); k && n < 4; k = strtok_r(NULL, "+", &save)) {
			int c = key_by_name(k);
			if (!c) {
				printf("dm: no key '%s'\n", k);
				return;
			}
			codes[n++] = c;
		}
		for (int i = 0; i < n; i++) {
			kbd_event(1, codes[i]);
			vTaskDelay(pdMS_TO_TICKS(30));
		}
		for (int i = n - 1; i >= 0; i--) {
			kbd_event(0, codes[i]);
			vTaskDelay(pdMS_TO_TICKS(30));
		}
		vTaskDelay(pdMS_TO_TICKS(120));
	}
}

static void cmd_type(const char *text)
{
	for (; *text; text++) {
		int ch = *text, shift = 0;
		if (ch == '\\' && text[1] == 'r') {
			ch = '\r';
			text++;
		}
		int code = char_key(ch, &shift);
		if (!code)
			continue;
		if (shift)
			kbd_event(1, 42);
		press(code, 40);
		if (shift)
			kbd_event(0, 42);
	}
}

static void cmd_state(void)
{
	char path[DM_PATH_MAX], ip[16] = "";
	dm_job_t job;
	static dm_image_t *list;
	static dm_folder_t *folders;
	int nfolders = 0, cut = 0;
	if (!list)
		list = heap_caps_malloc(sizeof(dm_image_t) * DM_MAX_IMAGES, MALLOC_CAP_SPIRAM);
	if (!folders)
		folders = heap_caps_malloc(sizeof(dm_folder_t) * DM_MAX_FOLDERS, MALLOC_CAP_SPIRAM);
	for (int i = 0; i < DM_NDRIVES; i++) {
		diskmgr_drive_path(i, path);
		printf("dm: %s %s\n", i == DM_CDROM ? "CD:" : diskmgr_drive_label(i),
		       path[0] ? path : "(empty)");
	}
	if (!list || !folders)
		printf("dm: no memory for the list of images\n");
	int n = list && folders ? diskmgr_list(list, DM_MAX_IMAGES, folders, &nfolders, &cut) : 0;
	if (cut)
		printf("dm: the list is cut: not everything on the card is on it\n");
	for (int i = 0; i < nfolders; i++)
		printf("dm: folder %s\n", folders[i].id);
	for (int i = 0; i < n; i++)
		printf("dm: image %s %s %lld%s%s\n", list[i].id, list[i].kind == DM_FLOPPY ? "floppy" : list[i].kind == DM_CD ? "cd" : "hd",
		       (long long) list[i].size, list[i].in_use ? " in-use" : "", list[i].busy ? " busy" : "");
	diskmgr_job(&job);
	printf("dm: job %s active=%d finished=%d %lld/%lld %s\n", job.name, job.active, job.finished,
	       (long long) job.done, (long long) job.total, job.error);
#ifdef USE_ETH
	eth_get_ip(ip);
#endif
	static const char *const sd_states[] = { "none", "ok", "unreadable", "formatting" };
	printf("dm: sd=%d (%s%s%s) fs=%s max_image=%lld ip=%s overlay=%d\n", diskmgr_sd_present(),
	       sd_states[diskmgr_sd_state()], diskmgr_sd_error()[0] ? ": " : "", diskmgr_sd_error(),
	       diskmgr_fs_name(diskmgr_sd_fs()), (long long) diskmgr_max_image(),
	       ip, overlay_is_open());
}

/* "dm set", "dm set scale 4:3", "dm set defaults" */
static void cmd_set(const char *key, const char *text)
{
	char v[40], view[64] = "";
	int id, value, err = SET_ERR_VALUE;
	if (key && strcmp(key, "defaults") == 0 && !text) {
		err = settings_defaults();
	} else if (key && text) {
		id = settings_find(key);
		if (id < 0) {
			printf("dm: no setting '%s'\n", key);
			return;
		}
		err = settings_parse(id, text, &value);
		if (!err)
			err = settings_set(id, value);
		if (!err)
			err = settings_save();
	} else if (key) {
		printf("dm: dm set <key> <value>, dm set defaults, or dm set alone for the list\n");
		return;
	} else {
		for (int i = 0; i < SET_COUNT; i++) {
			const setting_info_t *in = settings_info(i);
			settings_value_text(i, settings_get(i), v, sizeof(v));
			printf("dm: set %s %s", in->key, v);
			if (in->values) {
				printf("   (");
				for (int k = 0; in->values[k]; k++)
					printf("%s%s", k ? " " : "", in->values[k]);
				printf(")\n");
			} else {
				printf("   (%d to %d)\n", in->min, in->max);
			}
		}
#ifdef USE_LCD_HDMI_LT8912B
		lcd_view_describe(view, sizeof(view));
#endif
		printf("dm: picture %s\n", view);
		return;
	}
	printf("dm: %s\n", settings_strerror(err));
}

static void run(char *line)
{
	char *cmd, *a, *b, *c;
	int err = DM_ERR_ARG;
	if (strncmp(line, "dm ", 3) != 0)
		return;
	line += 3;
	if (strncmp(line, "type ", 5) == 0) {
		cmd_type(line + 5);
		printf("dm: ok\n");
		return;
	}
	if (strncmp(line, "key ", 4) == 0) {
		cmd_key(line + 4);
		printf("dm: ok\n");
		return;
	}
	cmd = strtok(line, " ");
	a = strtok(NULL, " ");
	b = strtok(NULL, " ");
	c = strtok(NULL, " ");
	if (!cmd)
		return;
	if (strcmp(cmd, "state") == 0) {
		cmd_state();
		return;
	} else if ((strcmp(cmd, "fd") == 0 || strcmp(cmd, "hd") == 0) && a && b) {
		int drive = tolower((unsigned char) a[0]) - 'a';
		if (drive >= 0 && drive < DM_NDRIVES &&
		    diskmgr_drive_kind(drive) == (cmd[0] == 'f' ? DM_FLOPPY : DM_HD))
			err = diskmgr_set(drive, strcmp(b, "-") == 0 ? NULL : b);
	} else if (strcmp(cmd, "cd") == 0 && a) {
		err = diskmgr_set(DM_CDROM, strcmp(a, "-") == 0 ? NULL : a);
	} else if (strcmp(cmd, "set") == 0) {
		cmd_set(a, b);
		return;
#ifdef AUDIO_DEBUG
	} else if (strcmp(cmd, "audio") == 0) {
		if (a && strcmp(a, "rec") == 0 && b)
			printf("dm: %s\n", audiodbg_rec(atoi(b)) == 0 ? "recording" : "not started");
		else
			audiodbg_print();
		return;
#endif
#ifdef PERF_DEBUG
	} else if (strcmp(cmd, "perf") == 0 && a) {
		/* perfdbg.c: dm perf start|stop|cal, dm perf hdmi off|on */
		if (strcmp(a, "start") == 0)
			perfdbg_start();
		else if (strcmp(a, "stop") == 0)
			perfdbg_stop();
		else if (strcmp(a, "cal") == 0)
			perfdbg_cal();
		else if (strcmp(a, "hdmi") == 0 && b)
			perfdbg_hdmi(strcmp(b, "on") == 0);
		return;
#endif
#ifdef PD_TRACE
	} else if (strcmp(cmd, "trace") == 0) {
		/* what the CPU ran last (fast/fast.h), printed by the emulator's task */
		extern volatile int cpui386_trace_req;
		cpui386_trace_req = 1;
		return;
#endif
#ifdef USE_HOSTCLOCK
	} else if (strcmp(cmd, "time") == 0) {
		/* "dm time": the board's clock; "dm time 2026-12-07T07:15:00" sets it
		   (also over network time, until that comes again); "dm time zone 330":
		   minutes east of UTC */
		time_t t;
		char text[24];
		int bad = 0;
		if (a && strcmp(a, "zone") == 0)
			bad = !b || hostclock_set(0, 1, atoi(b), 0);
		else if (a)
			bad = hostclock_parse(a, &t) || hostclock_set(t, 0, 0, 1);
		hostclock_text(text, sizeof(text));
		printf("dm: time %s source %s utc_offset %d%s\n", text, hostclock_source_name(),
		       hostclock_offset(), bad ? " (refused or not stored)" : "");
		return;
#endif
	} else if (strcmp(cmd, "heap") == 0) {
		/* every block of the internal RAM drivers can use for DMA */
		heap_caps_dump(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
	} else if (strcmp(cmd, "reset") == 0) {
		err = diskmgr_reset();
	} else if (strcmp(cmd, "defaults") == 0) {
		err = diskmgr_defaults();
	} else if (strcmp(cmd, "format") == 0 && a && strcmp(a, "erase") == 0) {
		/* "dm format erase [exfat|fat32]": an unreadable SD card only, exFAT
		   unless told otherwise; dm state shows the end */
		err = b && strcmp(b, "fat32") == 0 ? diskmgr_sd_format(DM_FS_FAT32) :
			!b || strcmp(b, "exfat") == 0 ? diskmgr_sd_format(DM_FS_EXFAT) : DM_ERR_ARG;
	} else if (strcmp(cmd, "create") == 0 && a && b && c) {
		/* "dm create GAMES.IMG 64 empty", or "dm create DOS/GAMES.IMG ..."
		   for one in the folder hdd/DOS */
		char folder[DM_ID_MAX] = "hdd";
		char *name = strrchr(a, '/');
		if (name)
			snprintf(folder, sizeof(folder), "hdd/%.*s", (int) (name - a), a);
		err = diskmgr_create_hd(folder, name ? name + 1 : a, atoi(b), strcmp(c, "freedos") == 0);
	} else if (strcmp(cmd, "mkdir") == 0 && a) {
		err = diskmgr_mkdir(a);                 /* dm mkdir hdd/DOS */
	} else if (strcmp(cmd, "rmdir") == 0 && a) {
		err = diskmgr_rmdir(a, 0);              /* an empty one */
	} else if (strcmp(cmd, "move") == 0 && a && b) {
		err = diskmgr_move(a, b);               /* dm move hdd/A.IMG hdd/DOS/A.IMG */
	}
	printf("dm: %s\n", err ? diskmgr_strerror(err) : "ok");
}

static void console_task(void *arg)
{
	static char line[200];
	size_t len = 0;
	for (;;) {
		uint8_t buf[32];
		int n = usb_serial_jtag_ll_rxfifo_data_available() ?
			usb_serial_jtag_ll_read_rxfifo(buf, sizeof(buf)) : 0;
		if (n <= 0) {
			vTaskDelay(pdMS_TO_TICKS(20));
			continue;
		}
		for (int i = 0; i < n; i++) {
			if (buf[i] == '\n' || buf[i] == '\r') {
				line[len] = 0;
				if (len)
					run(line);
				len = 0;
			} else if (len < sizeof(line) - 1) {
				line[len++] = buf[i];
			}
		}
	}
}

void dmconsole_start(void)
{
	/* (mkdir, rmdir and move work on the card from this task: FatFs with long
	   names needs about 3 KB of stack below them; 3072 overflowed in dm move) */
	if (xTaskCreatePinnedToCoreWithCaps(console_task, "dmconsole", 6144, NULL, 2, NULL, 0,
					    SLOW_TASK_STACK_CAPS) != pdPASS)
		printf("dmconsole: no memory, the dm commands are not there\n");
}
#endif
