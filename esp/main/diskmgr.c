/*
 * Disk manager (see diskmgr.h).
 *
 * Everything that touches the PC, its floppy link or its IDE drives runs on
 * the emulator's task: other tasks post one request at a time and wait.
 * The drive choices are kept in NVS and win over the ini file's fda/fdb/hda/
 * hdb at the next start; "-" stands for a drive left empty on purpose.
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <ctype.h>
#include <dirent.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "ff.h"
#include "diskio_impl.h"
#include "diskio_sdmmc.h"

#include "../../pc.h"
#include "diskmgr.h"
#include "imgio.h"

static const char *TAG = "diskmgr";

extern void *rawsd;   /* storage.c: the mounted card, or NULL */
extern int storage_sd_unreadable;
int storage_sd_format(int exfat, const char **why);

static PC *dm_pc;
static TaskHandle_t dm_emu_task;
static SemaphoreHandle_t dm_lock;       /* the tables below */
static SemaphoreHandle_t dm_req_lock;   /* one request at a time */
static SemaphoreHandle_t dm_req_done;

static char dm_cur[DM_NDRIVES][DM_PATH_MAX];   /* "" = empty */
static char dm_ini[DM_NDRIVES][DM_PATH_MAX];
static uint8_t dm_fixed[DM_NDRIVES];
/* what the drive is: its place's kind, unless the ini file put another
   there (diskmgr_boot_config()) */
static uint8_t dm_media[DM_NDRIVES] = { DM_FLOPPY, DM_FLOPPY, DM_HD, DM_HD, DM_CD };
#define DM_NCLAIMS 6
static char dm_claims[DM_NCLAIMS][DM_PATH_MAX];
static int dm_sd;
static int dm_sd_fs;                    /* DM_FS_..., once it has been read */
static volatile int dm_sd_state;
static const char *dm_sd_error = "";

volatile int diskmgr_pending;
#define PEND_REQUEST 1
#define PEND_OVERLAY 2

enum { REQ_SET, REQ_RESET, REQ_DEFAULTS };
static struct {
	int op, drive;
	char path[DM_PATH_MAX];
	int result;
} dm_req;

static dm_job_t dm_job;

/* FAT16 to 2 GB, FAT32 above (mkfat16.c); 4 GB and up need an exFAT card */
const int diskmgr_hd_sizes_mb[] = { 32, 64, 128, 256, 504, 1024, 2048,
				    4096, 8192, 16384, 32768, 0 };

static const char nvs_keys[DM_NDRIVES][2] = { "a", "b", "c", "d", "e" };

int diskmgr_drive_kind(int drive)
{
	return drive < DM_C ? DM_FLOPPY : drive == DM_CDROM ? DM_CD : DM_HD;
}

int diskmgr_drive_media(int drive)
{
	return dm_media[drive];
}

const char *diskmgr_drive_label(int drive)
{
	static const char *const labels[DM_NDRIVES] = { "A:", "B:", "C:", "D:", "CD-ROM" };
	return labels[drive];
}

const char *diskmgr_kind_ext(int kind)
{
	return kind == DM_CD ? ".ISO" : ".IMG";
}

const char *diskmgr_kind_dir(int kind)
{
	return kind == DM_FLOPPY ? DM_DIR_FLOPPY : kind == DM_CD ? DM_DIR_CDROM : DM_DIR_HDD;
}

int diskmgr_cd_size(int64_t size)
{
	return (size >= 17 * 2048 && size % 2048 == 0) ||
	       (size >= 17 * 2352 && size % 2352 == 0);
}

const char *diskmgr_strerror(int err)
{
	switch (err) {
	case DM_OK: return "OK";
	case DM_ERR_INUSE: return "The image is attached to a drive";
	case DM_ERR_BUSY: return "The image is busy";
	case DM_ERR_NOTFOUND: return "No such image";
	case DM_ERR_KIND: return "Wrong kind of image for this drive";
	case DM_ERR_OPEN: return "The image could not be opened";
	case DM_ERR_TIMEOUT: return "The emulator did not answer";
	case DM_ERR_FIXED: return "This drive is set in tiny386.ini and cannot be changed here";
	case DM_ERR_NAME:
		return "Image names are upper-case 8.3 and end in .IMG (like GAMES.IMG), "
		       "CD images in .ISO or .BIN";
	case DM_ERR_EXISTS: return "The name is already taken";
	case DM_ERR_NOSPACE: return "Not enough space on the SD card";
	case DM_ERR_NOSD:
		return dm_sd_state == DM_SD_UNREADABLE ? "The SD card cannot be read: it needs formatting" :
			dm_sd_state == DM_SD_FORMATTING ? "The SD card is being formatted" : "No SD card";
	case DM_ERR_IO: return "Read or write error";
	case DM_ERR_ARG: return "Bad request";
	case DM_ERR_READONLY: return "Built-in images cannot be changed";
	case DM_ERR_SDREADABLE: return "The SD card is readable: it is not formatted from here";
	case DM_ERR_NOTSAVED: return "The drive is changed, but the choice could not be stored: it is lost at the next start";
	case DM_ERR_NOMEM: return "Out of memory";
	case DM_ERR_TOOBIG: return "The image is too big for the emulated drive (128 GB at most)";
	case DM_ERR_FAT32CARD:
		return "The SD card is not exFAT, and FAT32 holds no file of 4 GB or more: "
		       "bigger images need a card formatted exFAT";
	case DM_ERR_FOLDERNAME:
		return "Folder names are 1 to 8 characters, upper-case, without a dot (like GAMES)";
	case DM_ERR_NOFOLDER: return "No such folder";
	case DM_ERR_DEPTH: return "Folders go 4 deep at most";
	case DM_ERR_NOTEMPTY: return "The folder is not empty";
	case DM_ERR_FOREIGN:
		return "The folder holds files that are not images: they are left, and the folder with them";
	case DM_ERR_CROSS:
		return "Floppy images stay under floppy, hard disk images under hdd and "
		       "CD images under cdrom, and a folder cannot go into itself";
	case DM_ERR_NOFS: return "CD images cannot be looked into";
	case DM_ERR_FOLDERS: return "The card has 64 folders of images: no more can be made";
	}
	return "Error";
}

/* (not stat(): its size is 32 bits) */
static int file_size(const char *path, int64_t *size)
{
	return imgio_stat(path, size);
}

int diskmgr_floppy_size(int64_t size)
{
	return size > 0 && size <= 4 * 1024 * 1024 && emulink_floppy_is_size((long) size);
}

/* path lies in dir, however deep */
static int under(const char *path, const char *dir)
{
	size_t n = strlen(dir);
	return strncasecmp(path, dir, n) == 0 && path[n] == '/' && path[n + 1];
}

/* path lies in dir itself */
static int has_prefix(const char *path, const char *dir)
{
	return under(path, dir) && !strchr(path + strlen(dir) + 1, '/');
}

static int is_dir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* a file or a folder is there (stat()'s size is of no use: see file_size()) */
static int exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

static void parent_of(const char *path, char *out /* DM_PATH_MAX */)
{
	const char *slash = strrchr(path, '/');
	snprintf(out, DM_PATH_MAX, "%.*s", slash ? (int) (slash - path) : 0, path);
}

int diskmgr_is_builtin(const char *path)
{
	return has_prefix(path, DM_DIR_BUILTIN);
}

int diskmgr_name_ok(const char *name)
{
	int base = 0, ext = 0, dot = 0;
	for (const char *p = name; *p; p++) {
		unsigned char c = *p;
		if (c == '.') {
			if (dot || base == 0)
				return 0;
			dot = 1;
			continue;
		}
		if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		      (c && strchr("_-~!#$%&(){}@^'", c))))
			return 0;
		if (dot)
			ext++;
		else
			base++;
	}
	return base >= 1 && base <= 8 && ext <= 3 && !(dot && ext == 0);
}

int diskmgr_kind_name_ok(const char *name, int kind)
{
	size_t n = strlen(name);
	return diskmgr_name_ok(name) && n > 4 &&
	       (strcmp(name + n - 4, diskmgr_kind_ext(kind)) == 0 ||
		(kind == DM_CD && strcmp(name + n - 4, ".BIN") == 0));
}

int diskmgr_image_name_ok(const char *name)
{
	return diskmgr_kind_name_ok(name, DM_HD);
}

int diskmgr_folder_name_ok(const char *name)
{
	return diskmgr_name_ok(name) && !strchr(name, '.');
}

/* (the first three in the order of DM_FLOPPY, DM_HD, DM_CD) */
static const struct { const char *dir, *name; } dm_tops[] = {
	{ DM_DIR_FLOPPY, "floppy" }, { DM_DIR_HDD, "hdd" }, { DM_DIR_CDROM, "cdrom" },
	{ DM_DIR_BUILTIN, "builtin" },
};
#define DM_TOP_BUILTIN 3
#define DM_NTOPS 4

int diskmgr_path_kind(const char *path)
{
	for (int i = 0; i < DM_TOP_BUILTIN; i++)
		if (strcasecmp(path, dm_tops[i].dir) == 0 || under(path, dm_tops[i].dir))
			return i;
	return -1;
}

/* The path an id stands for: an image's ("hdd/DOS/GAMES.IMG"), or a folder's
   ("hdd", "hdd/DOS").  Every part is checked, so nothing but names gets
   into the path. */
static int parse_id(const char *id, char *path, int image)
{
	size_t n = strcspn(id, "/");
	const char *rest = id + n;      /* "", or "/DOS/GAMES.IMG" */
	int top = -1, depth = 0;
	for (int i = 0; i < DM_NTOPS; i++)
		if (strlen(dm_tops[i].name) == n && strncmp(id, dm_tops[i].name, n) == 0)
			top = i;
	if (top < 0 || strlen(id) >= DM_ID_MAX || (image && !rest[0]))
		return DM_ERR_ARG;
	if (top == DM_TOP_BUILTIN) {
		/* images only, no folders; spelled as the ini file has them */
		if (!image)
			return DM_ERR_ARG;      /* (rest may be "": nothing after it to look at) */
		const char *name = rest + 1;
		n = strlen(name);
		if (!name[0] || strchr(name, '/') || strchr(name, '\\') ||
		    strstr(name, "..") || n >= DM_NAME_MAX)
			return DM_ERR_ARG;
		if (n < 5 || strcasecmp(name + n - 4, ".img") != 0)
			return DM_ERR_NAME;
	}
	for (const char *p = rest; top != DM_TOP_BUILTIN && *p; ) {
		const char *name = p + 1;       /* (p is at a '/') */
		char part[16];
		n = strcspn(name, "/");
		int last = image && !name[n];
		if (n == 0 || n >= sizeof(part))
			return last ? DM_ERR_NAME : DM_ERR_FOLDERNAME;
		memcpy(part, name, n);
		part[n] = 0;
		if (last) {
			if (!diskmgr_kind_name_ok(part, top))
				return DM_ERR_NAME;
		} else {
			if (!diskmgr_folder_name_ok(part))
				return DM_ERR_FOLDERNAME;
			if (++depth > DM_MAX_DEPTH)
				return DM_ERR_DEPTH;
		}
		p = name + n;
	}
	snprintf(path, DM_PATH_MAX, "%s%s", dm_tops[top].dir, rest);
	return DM_OK;
}

int diskmgr_id_to_path(const char *id, char *path)
{
	return parse_id(id, path, 1);
}

int diskmgr_folder_path(const char *id, char *path)
{
	return parse_id(id, path, 0);
}

int diskmgr_path_to_id(const char *path, char *id)
{
	for (int i = 0; i < DM_NTOPS; i++) {
		const char *dir = dm_tops[i].dir;
		if (!(i == DM_TOP_BUILTIN ? has_prefix(path, dir) : under(path, dir)))
			continue;
		if (snprintf(id, DM_ID_MAX, "%s/%s", dm_tops[i].name,
			     path + strlen(dir) + 1) >= DM_ID_MAX)
			break;
		/* one spelling for a file, however the ini file wrote it */
		for (char *p = strchr(id, '/'); *p; p++)
			*p = toupper((unsigned char) *p);
		return DM_OK;
	}
	id[0] = 0;
	return DM_ERR_NOTFOUND;
}

/* floppy, hard disk or CD, by where the image is; built-in ones (floppy or
   hard disk) by their size */
static int image_kind(const char *path, int64_t size)
{
	int kind = diskmgr_path_kind(path);
	if (kind >= 0)
		return kind;
	return size <= 2949120 && diskmgr_floppy_size(size) ? DM_FLOPPY : DM_HD;
}

static char in_use_locked(const char *path)
{
	for (int i = 0; i < DM_NDRIVES; i++)
		if (dm_cur[i][0] && strcasecmp(dm_cur[i], path) == 0)
			return 'a' + i;
	return 0;
}

/* The claim on a folder covers all that is in it: a path is claimed when a
   claim is on it, on a folder above it, or on something inside it. */
static int claimed_locked(const char *path)
{
	for (int i = 0; i < DM_NCLAIMS; i++)
		if (dm_claims[i][0] && (strcasecmp(dm_claims[i], path) == 0 ||
					under(dm_claims[i], path) || under(path, dm_claims[i])))
			return 1;
	return 0;
}

/* the image is in a drive, or (path a folder) an image in it is */
static char tree_in_use_locked(const char *path)
{
	for (int i = 0; i < DM_NDRIVES; i++)
		if (dm_cur[i][0] && (strcasecmp(dm_cur[i], path) == 0 || under(dm_cur[i], path)))
			return 'a' + i;
	return 0;
}

char diskmgr_in_use(const char *path)
{
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	char c = in_use_locked(path);
	xSemaphoreGive(dm_lock);
	return c;
}

int diskmgr_acquire(const char *path)
{
	int ret = DM_ERR_BUSY;
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	if (tree_in_use_locked(path)) {
		ret = DM_ERR_INUSE;
	} else if (!claimed_locked(path)) {
		for (int i = 0; i < DM_NCLAIMS; i++) {
			if (!dm_claims[i][0]) {
				strlcpy(dm_claims[i], path, DM_PATH_MAX);
				ret = DM_OK;
				break;
			}
		}
	}
	xSemaphoreGive(dm_lock);
	return ret;
}

void diskmgr_release(const char *path)
{
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	for (int i = 0; i < DM_NCLAIMS; i++)
		if (strcasecmp(dm_claims[i], path) == 0)
			dm_claims[i][0] = 0;
	xSemaphoreGive(dm_lock);
}

void diskmgr_drive_path(int drive, char *out)
{
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	strlcpy(out, dm_cur[drive], DM_PATH_MAX);
	xSemaphoreGive(dm_lock);
}

int diskmgr_drive_fixed(int drive)
{
	return dm_fixed[drive];
}

int diskmgr_sd_present(void)
{
	return dm_sd;
}

int diskmgr_sd_state(void)
{
	return dm_sd_state;
}

const char *diskmgr_sd_error(void)
{
	return dm_sd_error;
}

int diskmgr_sd_fs(void)
{
	FATFS *fs;
	DWORD nclst;
	char drv[8];
	if (!dm_sd)
		return DM_FS_NONE;
	if (dm_sd_fs)
		return dm_sd_fs;
	/* FatFs tells the type only through the volume's own object (the first
	   call counts the free clusters, as diskmgr_sd_space() would) */
	snprintf(drv, sizeof(drv), "%d:", ff_diskio_get_pdrv_card(rawsd));
	FRESULT fr = f_getfree(drv, &nclst, &fs);
	if (fr != FR_OK) {
		/* (asked again next time: the state is polled, so one line only) */
		static int said;
		if (!said)
			ESP_LOGE(TAG, "the SD card's file system cannot be read (FatFs %d)", (int) fr);
		said = 1;
		return DM_FS_NONE;
	}
	dm_sd_fs = fs->fs_type == FS_EXFAT ? DM_FS_EXFAT :
		fs->fs_type == FS_FAT32 ? DM_FS_FAT32 : DM_FS_FAT16;
	return dm_sd_fs;
}

const char *diskmgr_fs_name(int fs)
{
	static const char *const names[] = { "", "FAT16", "FAT32", "exFAT" };
	return names[fs >= 0 && fs <= DM_FS_EXFAT ? fs : 0];
}

int64_t diskmgr_max_image(void)
{
	int fs = diskmgr_sd_fs();
	return fs == DM_FS_NONE ? 0 : fs == DM_FS_EXFAT ? DM_IMAGE_MAX : DM_FAT_FILE_MAX;
}

int diskmgr_size_err(int64_t size)
{
	int fs = diskmgr_sd_fs();
	if (!dm_sd)
		return DM_ERR_NOSD;
	if (fs == DM_FS_NONE)
		return DM_ERR_IO;       /* (not "the card is FAT32": we do not know) */
	if (size > DM_IMAGE_MAX)
		return DM_ERR_TOOBIG;
	if (fs != DM_FS_EXFAT && size > DM_FAT_FILE_MAX)
		return DM_ERR_FAT32CARD;
	return DM_OK;
}

static int make_dir(const char *dir)
{
	struct stat st;
	if (mkdir(dir, 0777) != 0 && errno != EEXIST)
		ESP_LOGE(TAG, "mkdir %s: %s", dir, strerror(errno));
	if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode))
		return 0;
	ESP_LOGE(TAG, "%s is not there", dir);
	return -1;
}

/* The card is mounted: our folders on it.  When they cannot be made the card
   stays "ok" (it is readable, and must not be offered for formatting) with
   diskmgr_sd_error() saying what is wrong. */
static void sd_ready(void)
{
	int bad = 0;
	for (int i = 0; i < DM_TOP_BUILTIN; i++)
		bad |= make_dir(dm_tops[i].dir);
	if (bad)
		dm_sd_error = "The FLOPPY, HDD and CDROM folders could not be made on the SD card "
			      "(is it write-protected or damaged?)";
	for (int i = 0; i < DM_TOP_BUILTIN; i++) {
		char tmp[DM_PATH_MAX];
		/* what a broken upload left behind */
		snprintf(tmp, sizeof(tmp), "%s/UPLOAD.TMP", dm_tops[i].dir);
		unlink(tmp);
		diskmgr_rescue_bak(dm_tops[i].dir);
	}
}

/* UPLOAD.BAK is an image that stepped aside for the upload replacing it
   (web.c).  One that is still there was never replaced (the power went, or
   both renames failed), and may be the only copy: it gets a name the lists
   show, RESCUE0.IMG to RESCUE9.IMG (.ISO in CDROM).  0: there is no UPLOAD.BAK (any more);
   -1: there is one and it could not be renamed. */
int diskmgr_rescue_bak(const char *dir)
{
	static char note[64 + DM_PATH_MAX];
	char bak[DM_PATH_MAX], to[DM_PATH_MAX];
	int64_t size;
	snprintf(bak, sizeof(bak), "%s/UPLOAD.BAK", dir);
	if (file_size(bak, &size) != 0)
		return errno == ENOENT ? 0 : -1;
	for (int i = 0; i < 10; i++) {
		snprintf(to, sizeof(to), "%s/RESCUE%d%s", dir, i,
			 diskmgr_kind_ext(diskmgr_path_kind(dir)));
		if (file_size(to, &size) == 0 || errno != ENOENT)
			continue;
		if (rename(bak, to) != 0)
			break;
		ESP_LOGW(TAG, "%s: an image an upload was replacing, now %s", bak, to);
		snprintf(note, sizeof(note), "An upload that broke off left the image it was "
			 "replacing as %s", to + strlen("/sdcard/"));
		dm_sd_error = note;
		return 0;
	}
	ESP_LOGE(TAG, "%s (an image an upload was replacing) could not be renamed", bak);
	return -1;
}

/*
 * A task for a long job (create, format).  Its stack comes from RTC RAM like
 * the other tasks in no hurry: 8 KB of the main heap for minutes can starve
 * the Ethernet and USB drivers.  No SD card buffer may be on that stack
 * (CLAUDE.md, "Internal RAM").  *caps says how to delete it.
 */
static int job_task_start(TaskFunction_t fn, const char *name, void *arg, int *caps)
{
	*caps = 1;
	if (xTaskCreatePinnedToCoreWithCaps(fn, name, 8192, arg, 4, NULL, 0,
					    SLOW_TASK_STACK_CAPS) == pdPASS)
		return 0;
	*caps = 0;
	ESP_LOGW(TAG, "%s: no slow RAM for the stack, trying the main heap", name);
	return xTaskCreatePinnedToCore(fn, name, 8192, arg, 4, NULL, 0) == pdPASS ? 0 : -1;
}

static void job_task_end(int caps)
{
	if (caps)
		vTaskDeleteWithCaps(NULL);
	vTaskDelete(NULL);
}

static int format_task_caps;

static void format_task(void *arg)
{
	const char *why = "";
	int r = storage_sd_format((int) (intptr_t) arg == DM_FS_EXFAT, &why);
	if (r >= 0) {
		if (r == 1)
			dm_sd_error = "The SD card could be read after all: it was not formatted";
		sd_ready();
		dm_sd_fs = 0;
		dm_sd = 1;
		dm_sd_state = DM_SD_OK;
	} else {
		dm_sd_error = why[0] ? why : "The SD card could not be formatted";
		dm_sd_state = DM_SD_UNREADABLE;
	}
	ESP_LOGI(TAG, "format SD card: %s", r == 0 ? "done" : r == 1 ?
		 "not needed, the card mounts" : "failed");
	job_task_end(format_task_caps);
}

int diskmgr_sd_format(int fs)
{
	int err = DM_OK;
	if (fs != DM_FS_EXFAT && fs != DM_FS_FAT32)
		return DM_ERR_ARG;
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	if (dm_sd_state == DM_SD_NONE)
		err = DM_ERR_NOSD;
	else if (dm_sd_state == DM_SD_OK)
		err = DM_ERR_SDREADABLE;
	else if (dm_sd_state == DM_SD_FORMATTING)
		err = DM_ERR_BUSY;
	else
		dm_sd_state = DM_SD_FORMATTING;
	xSemaphoreGive(dm_lock);
	if (err)
		return err;
	dm_sd_error = "";
	if (job_task_start(format_task, "dm_format", (void *) (intptr_t) fs, &format_task_caps) != 0) {
		dm_sd_error = "Out of memory";
		dm_sd_state = DM_SD_UNREADABLE;
		return DM_ERR_NOMEM;
	}
	return DM_OK;
}

int diskmgr_sd_space(uint64_t *total, uint64_t *free_bytes)
{
	/* the first call counts the free clusters (the whole FAT, on a FAT32
	   card with no usable FSINFO; exFAT's bitmap); after that FatFs keeps
	   count.  diskmgr_init() pays for it, through diskmgr_sd_fs(). */
	if (!dm_sd)
		return -1;
	esp_err_t err = esp_vfs_fat_info("/sdcard", total, free_bytes);
	if (err != ESP_OK)
		ESP_LOGE(TAG, "the SD card's free space cannot be read: %s", esp_err_to_name(err));
	return err == ESP_OK ? 0 : -1;
}

/* a file the manager shows in a folder of that kind (-1: the built-in ones) */
static int is_image_name(const char *name, int kind)
{
	size_t len = strlen(name);
	return len >= 5 && len < DM_NAME_MAX &&
	       (strcasecmp(name + len - 4, diskmgr_kind_ext(kind)) == 0 ||
		(kind == DM_CD && strcasecmp(name + len - 4, ".BIN") == 0));
}

/* A folder the manager shows: its name, in upper case, in out; else 0 (a
   long name, a dot in it: such a folder and what is in it are not ours). */
static int folder_entry(const struct dirent *e, char *out /* 12 */)
{
	size_t len = strlen(e->d_name);
	if (e->d_type != DT_DIR || len == 0 || len > 8)
		return 0;
	for (size_t i = 0; i <= len; i++)
		out[i] = toupper((unsigned char) e->d_name[i]);
	return diskmgr_folder_name_ok(out);
}

static int depth_of(const char *folder_id)
{
	int n = 0;
	for (; *folder_id; folder_id++)
		n += *folder_id == '/';
	return n;
}

struct scan {
	dm_image_t *out;
	int n, max;
	dm_folder_t *folders;
	int nf;
	int cut;        /* not everything is on the lists */
};

/* The images in one folder; the folders in it go on the list, and are
   scanned from there (diskmgr_list()). */
static void scan_dir(struct scan *s, const char *dir, const char *id)
{
	/* (said once for each way of being cut, not at every scan) */
	static int said_images, said_folders;
	DIR *d = opendir(dir);
	if (!d) {
		ESP_LOGW(TAG, "%s cannot be listed: %s", dir, strerror(errno));
		s->cut = 1;
		return;
	}
	struct dirent *e;
	int builtin = strcmp(dir, DM_DIR_BUILTIN) == 0;
	int kind = diskmgr_path_kind(dir);
	int depth = depth_of(id);
	char name[12];
	while ((e = readdir(d)) != NULL) {
		if (e->d_type == DT_DIR) {
			if (builtin || depth >= DM_MAX_DEPTH || !folder_entry(e, name))
				continue;
			if (s->nf >= DM_MAX_FOLDERS) {
				if (!said_folders)
					ESP_LOGW(TAG, "more than %d folders: the rest, from %s/%s on, "
						 "is not listed", DM_MAX_FOLDERS, dir, name);
				said_folders = 1;
				s->cut = 1;
				continue;
			}
			snprintf(s->folders[s->nf++].id, DM_ID_MAX, "%s/%s", id, name);
			continue;
		}
		if (!is_image_name(e->d_name, kind))
			continue;   /* (UPLOAD.TMP, the ini file, ...) */
		if (s->n >= s->max) {
			if (!said_images)
				ESP_LOGW(TAG, "more than %d images: the rest, from %s/%s on, "
					 "is not listed", s->max, dir, e->d_name);
			said_images = 1;
			s->cut = 1;
			continue;       /* (the folders after it are still wanted) */
		}
		dm_image_t *im = &s->out[s->n];
		memset(im, 0, sizeof(*im));
		if (snprintf(im->path, sizeof(im->path), "%s/%s", dir, e->d_name) >=
		    (int) sizeof(im->path))
			continue;
		if (file_size(im->path, &im->size) != 0) {
			ESP_LOGW(TAG, "%s: its size cannot be read: %s", im->path, strerror(errno));
			s->cut = 1;
			continue;
		}
		if (diskmgr_path_to_id(im->path, im->id) != DM_OK)
			continue;       /* (a name the manager does not take) */
		strlcpy(im->name, e->d_name, sizeof(im->name));
		im->builtin = builtin;
		im->kind = image_kind(im->path, im->size);
		s->n++;
	}
	closedir(d);
}

int diskmgr_list(dm_image_t *out, int max, dm_folder_t *folders, int *nfolders, int *cut)
{
	struct scan s = { .out = out, .max = max, .folders = folders };
	char path[DM_PATH_MAX];
	scan_dir(&s, DM_DIR_BUILTIN, "builtin");
	if (dm_sd) {
		for (int i = 0; i < DM_TOP_BUILTIN; i++)
			scan_dir(&s, dm_tops[i].dir, dm_tops[i].name);
		/* (the list grows while it is gone through) */
		for (int i = 0; i < s.nf; i++)
			if (parse_id(folders[i].id, path, 0) == DM_OK)
				scan_dir(&s, path, folders[i].id);
	}
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	for (int i = 0; i < s.n; i++) {
		out[i].in_use = in_use_locked(out[i].path);
		out[i].busy = claimed_locked(out[i].path);
	}
	xSemaphoreGive(dm_lock);
	if (nfolders)
		*nfolders = s.nf;
	if (cut)
		*cut = s.cut;
	return s.n;
}

/* ---- folders on the card ---- */

#define WORK_MAX (DM_PATH_MAX + 48)

int diskmgr_image_folder_ok(const char *image_path)
{
	char parent[DM_PATH_MAX];
	parent_of(image_path, parent);
	return is_dir(parent) ? DM_OK : DM_ERR_NOFOLDER;
}

/* The folders under path (a work buffer of WORK_MAX) that the manager shows,
   or -1 when one of them cannot be read. */
static int count_folders(char *path, int depth)
{
	size_t len = strlen(path);
	struct dirent *e;
	char sub[12];
	int n = 0;
	DIR *d = opendir(path);
	if (!d)
		return -1;
	while (n >= 0 && depth < DM_MAX_DEPTH && (e = readdir(d)) != NULL) {
		if (!folder_entry(e, sub))
			continue;
		snprintf(path + len, WORK_MAX - len, "/%s", sub);
		int below = count_folders(path, depth + 1);
		path[len] = 0;
		n = below < 0 ? -1 : n + 1 + below;
	}
	closedir(d);
	return n;
}

/* An entry of the folder at path, any at all?  -1: it cannot be read. */
static int has_entries(const char *path)
{
	struct dirent *e;
	int n = 0;
	DIR *d = opendir(path);
	if (!d)
		return -1;
	while (!n && (e = readdir(d)) != NULL)
		n = strcmp(e->d_name, ".") != 0 && strcmp(e->d_name, "..") != 0;
	closedir(d);
	return n;
}

/* unlink(), also of a file marked read-only (as a PC can leave one) */
static int unlink_image(const char *path)
{
	char ff_path[160];
	if (unlink(path) == 0)
		return 0;
	if (errno != EACCES || storage_ff_path(path, ff_path, sizeof(ff_path)) != 0)
		return -1;
	if (f_chmod(ff_path, 0, AM_RDO) != FR_OK) {
		errno = EACCES;
		return -1;
	}
	return unlink(path);
}

int diskmgr_mkdir(const char *id)
{
	char path[DM_PATH_MAX], parent[DM_PATH_MAX], work[WORK_MAX];
	if (!dm_sd)
		return DM_ERR_NOSD;
	int err = parse_id(id, path, 0);
	if (err)
		return err;
	if (!strchr(id, '/'))
		return DM_ERR_EXISTS;   /* (floppy, hdd and cdrom themselves) */
	parent_of(path, parent);
	if (!is_dir(parent))
		return DM_ERR_NOFOLDER;
	if (exists(path))
		return DM_ERR_EXISTS;
	/* one more than the lists hold would be made and never shown */
	int have = 0;
	for (int i = 0; i < DM_TOP_BUILTIN; i++) {
		strlcpy(work, dm_tops[i].dir, sizeof(work));
		int n = count_folders(work, 0);
		if (n < 0)
			return DM_ERR_IO;
		have += n;
	}
	if (have >= DM_MAX_FOLDERS)
		return DM_ERR_FOLDERS;
	if (mkdir(path, 0777) != 0) {
		ESP_LOGE(TAG, "mkdir %s: %s", path, strerror(errno));
		/* (FatFs says "denied" when the card, or the folder's table, is full) */
		return errno == ENOSPC || errno == EACCES ? DM_ERR_NOSPACE :
		       errno == EEXIST ? DM_ERR_EXISTS : DM_ERR_IO;
	}
	ESP_LOGI(TAG, "folder %s made", path);
	return DM_OK;
}

/* How many folders lie below each other under path (a work buffer of
   WORK_MAX), counting only those the manager shows, and no more than budget.
   -1 when one of them cannot be read. */
static int tree_height(char *path, int budget)
{
	size_t len = strlen(path);
	struct dirent *e;
	char sub[12];
	int h = 0;
	if (budget <= 0)
		return 0;
	DIR *d = opendir(path);
	if (!d) {
		ESP_LOGE(TAG, "%s cannot be read: %s", path, strerror(errno));
		return -1;
	}
	while (h >= 0 && (e = readdir(d)) != NULL) {
		if (!folder_entry(e, sub))
			continue;
		snprintf(path + len, WORK_MAX - len, "/%s", sub);
		int below = tree_height(path, budget - 1);
		path[len] = 0;
		if (below < 0)
			h = -1;
		else if (below + 1 > h)
			h = below + 1;
	}
	closedir(d);
	return h;
}

/* Why rmdir() of path failed (errno is its): FatFs's "denied" is a folder
   with something in it, which the caller names (not_empty), but also one
   marked read-only. */
static int rmdir_error(const char *path, int not_empty)
{
	int e = errno;
	if (e == EACCES && has_entries(path) == 1)
		return not_empty;
	ESP_LOGE(TAG, "rmdir %s: %s", path, strerror(e));
	return DM_ERR_IO;
}

/* The images and folders in path (a work buffer of WORK_MAX; depth: how deep
   path itself is) are deleted; other files stay, and so do folders the
   manager does not show, and the folders such things are in: all the rest
   still goes, and the answer is DM_ERR_FOREIGN.  The caller holds the claim
   on path. */
static int remove_tree(char *path, int depth)
{
	size_t len = strlen(path);
	int kind = diskmgr_path_kind(path);
	int kept = 0;   /* folders in path that had to stay: the first of its folders */
	for (;;) {
		struct dirent *e;
		char sub[12], next[12] = "";
		int err = DM_OK, seen = 0;
		DIR *d = opendir(path);
		if (!d) {
			ESP_LOGE(TAG, "%s cannot be read: %s", path, strerror(errno));
			return DM_ERR_IO;
		}
		while (!err && (e = readdir(d)) != NULL) {
			if (e->d_type == DT_DIR) {
				/* (a folder that stays keeps its place in the table, so
				   the ones kept so far are the first `kept` of them) */
				if (!next[0] && folder_entry(e, sub) && seen++ == kept)
					strcpy(next, sub);
				continue;
			}
			if (!is_image_name(e->d_name, kind))
				continue;
			snprintf(path + len, WORK_MAX - len, "/%s", e->d_name);
			if (unlink_image(path) != 0) {
				ESP_LOGE(TAG, "unlink %s: %s", path, strerror(errno));
				err = DM_ERR_IO;
			}
			path[len] = 0;
		}
		closedir(d);
		if (err)
			return err;
		if (!next[0])
			return kept ? DM_ERR_FOREIGN : DM_OK;
		if (depth >= DM_MAX_DEPTH)
			return DM_ERR_FOREIGN;  /* (deeper than the lists go: all of them stay) */
		snprintf(path + len, WORK_MAX - len, "/%s", next);
		err = remove_tree(path, depth + 1);
		if (!err && rmdir(path) != 0)
			err = rmdir_error(path, DM_ERR_FOREIGN);
		path[len] = 0;
		if (err == DM_ERR_FOREIGN)
			kept++;
		else if (err)
			return err;
	}
}

int diskmgr_rmdir(const char *id, int recursive)
{
	char path[DM_PATH_MAX], work[WORK_MAX];
	if (!dm_sd)
		return DM_ERR_NOSD;
	int err = parse_id(id, path, 0);
	if (err)
		return err;
	if (!strchr(id, '/'))
		return DM_ERR_ARG;      /* (floppy, hdd and cdrom themselves stay) */
	if (!is_dir(path))
		return DM_ERR_NOFOLDER;
	imgfs_drop(NULL);       /* the web side's mounts, if idle */
	err = diskmgr_acquire(path);
	if (err)
		return err;
	strlcpy(work, path, sizeof(work));
	if (recursive)
		err = remove_tree(work, depth_of(id));
	if (!err && rmdir(path) != 0) {
		err = rmdir_error(path, recursive ? DM_ERR_FOREIGN : DM_ERR_NOTEMPTY);
	}
	diskmgr_release(path);
	if (!err)
		ESP_LOGI(TAG, "folder %s deleted%s", path, recursive ? ", with what was in it" : "");
	return err;
}

int diskmgr_move(const char *from_id, const char *to_id)
{
	char from[DM_PATH_MAX], to[DM_PATH_MAX], parent[DM_PATH_MAX], work[WORK_MAX];
	size_t n = strlen(from_id);
	/* (folders have no dot in their names) */
	int image = n > 4 && (strcasecmp(from_id + n - 4, ".IMG") == 0 ||
			      strcasecmp(from_id + n - 4, ".ISO") == 0 ||
			      strcasecmp(from_id + n - 4, ".BIN") == 0);
	int64_t size;
	if (strncmp(from_id, "builtin", 7) == 0 || strncmp(to_id, "builtin", 7) == 0)
		return DM_ERR_READONLY;
	if (!dm_sd)
		return DM_ERR_NOSD;
	int err = parse_id(from_id, from, image);
	if (!err)
		err = parse_id(to_id, to, image);
	if (err)
		return err;
	if (!image && (!strchr(from_id, '/') || !strchr(to_id, '/')))
		return DM_ERR_ARG;      /* (floppy, hdd and cdrom themselves stay) */
	if (diskmgr_path_kind(from) != diskmgr_path_kind(to))
		return DM_ERR_CROSS;
	if (image) {
		if (file_size(from, &size) != 0) {
			if (errno == ENOENT)
				return DM_ERR_NOTFOUND;
			ESP_LOGE(TAG, "%s: %s", from, strerror(errno));
			return DM_ERR_IO;
		}
	} else if (!is_dir(from)) {
		return DM_ERR_NOFOLDER;
	}
	if (strcasecmp(from, to) == 0)
		return DM_OK;
	if (!image && under(to, from))
		return DM_ERR_CROSS;
	if (exists(to))
		return DM_ERR_EXISTS;
	parent_of(to, parent);
	if (!is_dir(parent))
		return DM_ERR_NOFOLDER;
	if (!image) {
		/* what is in it must not sink out of sight */
		strlcpy(work, from, sizeof(work));
		int height = tree_height(work, DM_MAX_DEPTH);
		if (height < 0)
			return DM_ERR_IO;
		if (depth_of(to_id) + height > DM_MAX_DEPTH)
			return DM_ERR_DEPTH;
	}
	imgfs_drop(image ? from : NULL);
	err = diskmgr_acquire(from);
	if (err)
		return err;
	/* the place it goes to as well: a folder being deleted, a name an upload
	   or a create is about to take */
	err = diskmgr_acquire(to);
	if (err) {
		diskmgr_release(from);
		return err;
	}
	if (rename(from, to) != 0) {
		ESP_LOGE(TAG, "rename %s to %s: %s", from, to, strerror(errno));
		/* (FatFs says "denied" when the folder it goes to cannot grow) */
		err = errno == EEXIST ? DM_ERR_EXISTS :
		      errno == ENOSPC || errno == EACCES ? DM_ERR_NOSPACE : DM_ERR_IO;
	} else {
		ESP_LOGI(TAG, "%s is now %s", from, to);
	}
	diskmgr_release(to);
	diskmgr_release(from);
	return err;
}

/* ---- NVS ---- */

static int nvs_save(int drive, const char *value /* NULL: forget */)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open("diskmgr", NVS_READWRITE, &h);
	if (err == ESP_OK) {
		if (value) {
			err = nvs_set_str(h, nvs_keys[drive], value);
		} else {
			err = nvs_erase_key(h, nvs_keys[drive]);
			if (err == ESP_ERR_NVS_NOT_FOUND)
				err = ESP_OK;
		}
		if (err == ESP_OK)
			err = nvs_commit(h);
		nvs_close(h);
	}
	if (err != ESP_OK)
		ESP_LOGE(TAG, "%s the choice is not stored: %s", diskmgr_drive_label(drive),
			 esp_err_to_name(err));
	return err == ESP_OK ? 0 : -1;
}

static int nvs_load(int drive, char *value)
{
	nvs_handle_t h;
	size_t len = DM_PATH_MAX;
	if (nvs_open("diskmgr", NVS_READONLY, &h) != ESP_OK)
		return -1;
	esp_err_t err = nvs_get_str(h, nvs_keys[drive], value, &len);
	nvs_close(h);
	return err == ESP_OK ? 0 : -1;
}

/* ---- start-up ---- */

void diskmgr_init(void)
{
	dm_lock = xSemaphoreCreateMutex();
	dm_req_lock = xSemaphoreCreateMutex();
	dm_req_done = xSemaphoreCreateBinary();

	esp_err_t err = nvs_flash_init();
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		nvs_flash_erase();
		err = nvs_flash_init();
	}
	if (err != ESP_OK)
		ESP_LOGW(TAG, "NVS: %s (drive choices are not kept)", esp_err_to_name(err));

	dm_sd = rawsd != NULL;
	dm_sd_state = dm_sd ? DM_SD_OK : storage_sd_unreadable ? DM_SD_UNREADABLE : DM_SD_NONE;
	if (dm_sd)
		sd_ready();
	imgfs_init();
	ESP_LOGI(TAG, "SD card %s%s", dm_sd ? "present, " : storage_sd_unreadable ?
		 "not readable (no FAT32 or exFAT file system)" : "absent",
		 diskmgr_fs_name(diskmgr_sd_fs()));
}

/* A file of that size can be a disc: a plain image (whole 2048-byte sectors:
   what is in it is not looked at), or a dump of raw 2352-byte sectors, which
   begins with a sector's sync pattern (../../ide.c reads it by that). */
static int cd_file_ok(const char *path, int64_t size)
{
	static const uint8_t sync[12] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff,
					  0xff, 0xff, 0xff, 0xff, 0xff, 0 };
	uint8_t *head;
	int ok;
	if (!diskmgr_cd_size(size))
		return 0;
	if (size % 2048 == 0)
		return 1;
	/* (not on the stack: the card is not read into a task's stack) */
	head = heap_caps_malloc(512, MALLOC_CAP_SPIRAM);
	imgio_t *f = head ? imgio_open(path, IMGIO_READ) : NULL;
	ok = f && imgio_read(f, 0, head, 12) == 12 && memcmp(head, sync, 12) == 0;
	if (f)
		imgio_close(f);
	free(head);
	return ok;
}

static int usable(int drive, const char *path)
{
	int64_t size;
	if (file_size(path, &size) != 0)
		return 0;
	if (drive < DM_C)
		return diskmgr_floppy_size(size);
	if (drive == DM_CDROM)
		return cd_file_ok(path, size);
	return size >= 512 * 1008 && size <= DM_IMAGE_MAX;
}

void diskmgr_boot_config(void *pcconfig)
{
	PCConfig *conf = pcconfig;
	for (int i = 0; i < DM_NDRIVES; i++) {
		/* C: and D: are hda and hdb; the CD-ROM drive is where hdc would be */
		int ide = i == DM_CDROM ? DM_CD_IDE_INDEX : i - DM_C;
		const char **slot = i < DM_C ? &conf->fdd[i] : &conf->disks[ide];
		const char *ini = *slot ? *slot : "";
		char stored[DM_PATH_MAX];

		if (i >= DM_C && ini[0] &&
		    ((i == DM_CDROM) != !!conf->iscd[ide] || strcmp(ini, "/dev/mmcblk0") == 0)) {
			/* a CD-ROM where we have a hard disk, a hard disk (hdc) where we
			   have the CD-ROM, or the raw card, from the ini file: left alone */
			dm_fixed[i] = 1;
			dm_media[i] = conf->iscd[ide] ? DM_CD : DM_HD;
			strlcpy(dm_cur[i], ini, DM_PATH_MAX);
			ESP_LOGI(TAG, "%s %s (tiny386.ini, not changed from here)",
				 diskmgr_drive_label(i), ini);
			continue;
		}
		strlcpy(dm_ini[i], ini, DM_PATH_MAX);
		strlcpy(dm_cur[i], ini, DM_PATH_MAX);
		if (nvs_load(i, stored) == 0) {
			if (strcmp(stored, "-") == 0)
				dm_cur[i][0] = 0;
			else if (usable(i, stored))
				strlcpy(dm_cur[i], stored, DM_PATH_MAX);
			else
				ESP_LOGW(TAG, "%s stored image %s is missing, using the ini file's",
					 diskmgr_drive_label(i), stored);
		}
		if (dm_cur[i][0] && !usable(i, dm_cur[i])) {
			/* (the emulator would stop on a missing file) */
			ESP_LOGW(TAG, "%s %s is missing or not an image, drive left empty",
				 diskmgr_drive_label(i), dm_cur[i]);
			dm_cur[i][0] = 0;
		}
		*slot = dm_cur[i][0] ? dm_cur[i] : NULL;
		/* the CD-ROM drive is there with or without a disc (pc.c) */
		if (i == DM_CDROM)
			conf->iscd[ide] = 1;
		ESP_LOGI(TAG, "%s %s", diskmgr_drive_label(i), dm_cur[i][0] ? dm_cur[i] : "(empty)");
	}
}

void diskmgr_start(void *pc, void *fb)
{
	dm_pc = pc;
	dm_emu_task = xTaskGetCurrentTaskHandle();
	/* the BIOS finds both floppy drives, empty or not */
	emulink_floppy_drives(dm_pc->emulink, 3);
	overlay_init(fb);
}

/* ---- changes, on the emulator's task ---- */

static int check_attach(int drive, const char *path)
{
	int64_t size;
	if (file_size(path, &size) != 0)
		return DM_ERR_NOTFOUND;
	/* (the ini file's CD image may lie anywhere: "back to tiny386.ini") */
	if (image_kind(path, size) != diskmgr_drive_kind(drive) &&
	    !(drive == DM_CDROM && strcasecmp(path, dm_ini[drive]) == 0))
		return DM_ERR_KIND;
	if (drive < DM_C ? !diskmgr_floppy_size(size) :
	    drive == DM_CDROM ? !cd_file_ok(path, size) : size < 512 * 1008)
		return DM_ERR_KIND;
	if (size > DM_IMAGE_MAX)
		return DM_ERR_TOOBIG;
	return DM_OK;
}

static int exec_set(int drive, const char *path, int save)
{
	int err = DM_OK;
	if (path && !path[0])
		path = NULL;
	if (dm_fixed[drive])
		return DM_ERR_FIXED;
	if (path) {
		err = check_attach(drive, path);
		if (err)
			return err;
		imgfs_drop(path);   /* the web side's mount of it, if idle */
	}
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	if (path) {
		char u = in_use_locked(path);
		if (u && u != 'a' + drive)
			err = DM_ERR_INUSE;
		else if (claimed_locked(path))
			err = DM_ERR_BUSY;
	}
	if (!err && drive < DM_C) {
		if (emulink_attach_floppy(dm_pc->emulink, drive, path) != 0 && path) {
			err = DM_ERR_OPEN;   /* the drive is empty now */
			path = NULL;
		}
		strlcpy(dm_cur[drive], path ? path : "", DM_PATH_MAX);
	} else if (!err && drive == DM_CDROM) {
		/* another disc, or none: the guest sees a changed medium, no reset */
		if (pc_change_cd(dm_pc, DM_CD_IDE_INDEX, path) != 0)
			err = DM_ERR_OPEN;   /* the drive is as it was */
		else
			strlcpy(dm_cur[drive], path ? path : "", DM_PATH_MAX);
	} else if (!err) {
		if (pc_change_hd(dm_pc, drive - DM_C, path) != 0) {
			err = DM_ERR_OPEN;   /* the drive is as it was */
		} else {
			strlcpy(dm_cur[drive], path ? path : "", DM_PATH_MAX);
			dm_pc->reset_request = 1;
		}
	}
	xSemaphoreGive(dm_lock);
	if (!err || (drive < DM_C && err == DM_ERR_OPEN)) {
		ESP_LOGI(TAG, "%s %s", diskmgr_drive_label(drive),
			 dm_cur[drive][0] ? dm_cur[drive] : "(empty)");
		if (save && nvs_save(drive, dm_cur[drive][0] ? dm_cur[drive] : "-") != 0 && !err)
			err = DM_ERR_NOTSAVED;
	}
	return err;
}

static int exec_defaults(void)
{
	int err = DM_OK, e;
	for (int i = 0; i < DM_NDRIVES; i++) {
		if (dm_fixed[i])
			continue;
		if (nvs_save(i, NULL) != 0 && !err)
			err = DM_ERR_NOTSAVED;
		const char *want = dm_ini[i][0] && usable(i, dm_ini[i]) ? dm_ini[i] : NULL;
		if (strcasecmp(want ? want : "", dm_cur[i]) != 0) {
			/* a drive holding the image another one wants gives it up first */
			for (int j = 0; want && j < DM_NDRIVES; j++)
				if (j != i && !dm_fixed[j] && strcasecmp(dm_cur[j], want) == 0)
					if ((e = exec_set(j, NULL, 0)) != 0 && !err)
						err = e;
			if ((e = exec_set(i, want, 0)) != 0 && !err)
				err = e;
		}
	}
	dm_pc->reset_request = 1;
	return err;   /* the first thing that went wrong; the rest was still done */
}

static int exec(int op, int drive, const char *path)
{
	switch (op) {
	case REQ_SET:
		return exec_set(drive, path, 1);
	case REQ_RESET:
		dm_pc->reset_request = 1;
		return DM_OK;
	case REQ_DEFAULTS:
		return exec_defaults();
	}
	return DM_ERR_ARG;
}

void diskmgr_serve(void)
{
	if (!(diskmgr_pending & PEND_REQUEST))
		return;
	dm_req.result = exec(dm_req.op, dm_req.drive, dm_req.path);
	__atomic_and_fetch(&diskmgr_pending, ~PEND_REQUEST, __ATOMIC_SEQ_CST);
	xSemaphoreGive(dm_req_done);
}

void diskmgr_poll(void)
{
	diskmgr_serve();
	if (diskmgr_pending & PEND_OVERLAY) {
		overlay_run(dm_pc);
		__atomic_and_fetch(&diskmgr_pending, ~PEND_OVERLAY, __ATOMIC_SEQ_CST);
	}
}

/* overlay.c: the hot key was pressed */
void diskmgr_request_overlay(void)
{
	__atomic_or_fetch(&diskmgr_pending, PEND_OVERLAY, __ATOMIC_SEQ_CST);
}

static int request(int op, int drive, const char *path)
{
	if (!dm_pc)
		return DM_ERR_TIMEOUT;
	if (xTaskGetCurrentTaskHandle() == dm_emu_task)
		return exec(op, drive, path);   /* the overlay */
	xSemaphoreTake(dm_req_lock, portMAX_DELAY);
	xSemaphoreTake(dm_req_done, 0);
	dm_req.op = op;
	dm_req.drive = drive;
	strlcpy(dm_req.path, path ? path : "", DM_PATH_MAX);
	__atomic_or_fetch(&diskmgr_pending, PEND_REQUEST, __ATOMIC_SEQ_CST);
	int ret = DM_ERR_TIMEOUT;
	if (xSemaphoreTake(dm_req_done, pdMS_TO_TICKS(20000)) == pdTRUE)
		ret = dm_req.result;
	else
		/* served late or never: either way no one waits for it */
		__atomic_and_fetch(&diskmgr_pending, ~PEND_REQUEST, __ATOMIC_SEQ_CST);
	xSemaphoreGive(dm_req_lock);
	return ret;
}

int diskmgr_set(int drive, const char *path)
{
	if (drive < 0 || drive >= DM_NDRIVES)
		return DM_ERR_ARG;
	return request(REQ_SET, drive, path);
}

int diskmgr_reset(void)
{
	return request(REQ_RESET, 0, NULL);
}

int diskmgr_defaults(void)
{
	return request(REQ_DEFAULTS, 0, NULL);
}

/* ---- new hard disk images ---- */

void diskmgr_job(dm_job_t *out)
{
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	*out = dm_job;
	xSemaphoreGive(dm_lock);
}

void diskmgr_job_progress(int64_t done)
{
	/* (64 bits are two stores on this CPU: a reader could see half) */
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	dm_job.done = done;
	xSemaphoreGive(dm_lock);
}

static void job_end(const char *error)
{
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	strlcpy(dm_job.error, error ? error : "", sizeof(dm_job.error));
	if (!error)
		dm_job.done = dm_job.total;
	dm_job.active = 0;
	dm_job.finished = 1;
	xSemaphoreGive(dm_lock);
}

static int fil_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t nsect)
{
	FIL *fp = ctx;
	UINT bw;
	if (f_lseek(fp, (FSIZE_t) lba * 512) != FR_OK)
		return -1;
	if (f_write(fp, buf, nsect * 512, &bw) != FR_OK || bw != nsect * 512)
		return -1;
	return 0;
}

/* formatting is the first half of the job, FreeDOS (if asked for) the second */
static void format_progress(uint32_t done, uint32_t total)
{
	diskmgr_job_progress(dm_job.total / 2 * done / total);
}

struct create_args {
	char path[DM_PATH_MAX];
	uint32_t sectors;
	int bootable;
	int fat32;
};

#define MKFAT_WORK_SECTORS 64

static int create_task_caps;

static void create_task(void *arg)
{
	struct create_args *a = arg;
	const char *error = NULL;
	FIL *fp = heap_caps_calloc(1, sizeof(FIL), MALLOC_CAP_SPIRAM);   /* (zeroed: see web.c) */
	uint8_t *work = heap_caps_malloc(MKFAT_WORK_SECTORS * 512, MALLOC_CAP_SPIRAM);
	char ff_path[DM_PATH_MAX + 4];
	FSIZE_t size = (FSIZE_t) a->sectors * 512;
	uint32_t volume_id = (uint32_t) esp_log_timestamp() * 2654435761u ^ a->sectors;
	int made = 0;
	FRESULT fr = FR_OK;

	if (!fp || !work) {
		error = "Out of memory";
	} else if (storage_ff_path(a->path, ff_path, sizeof(ff_path)) != 0) {
		error = "The SD card is not there any more";
	} else if ((fr = f_open(fp, ff_path, FA_CREATE_NEW | FA_WRITE | FA_READ)) != FR_OK) {
		error = "The file could not be created";
	} else {
		made = 1;
		/* The file gets its clusters without anything being written to them
		   (ftruncate() would write gigabytes of zeros).  In one piece if the
		   card has such a gap: a seek in the image then needs no look at the
		   card's FAT.  Else wherever there is room. */
		fr = f_expand(fp, size, 1);
		if (fr != FR_OK) {
			ESP_LOGI(TAG, "%s: not laid out in one piece (FatFs %d; no gap that "
				 "big, most likely), taking it in several", a->path, fr);
			fr = f_lseek(fp, size);
		}
		if (fr != FR_OK)
			error = "Write error on the SD card";
		else if (f_size(fp) != size)
			error = "Not enough space on the SD card";
		else if ((a->fat32 ? mkfat32(a->sectors, volume_id, fil_write, fp, work,
					     MKFAT_WORK_SECTORS, format_progress) :
			  mkfat16(a->sectors, volume_id, fil_write, fp)) != 0)
			error = "Write error on the SD card";
		FRESULT fc = f_close(fp);
		if (fc != FR_OK && !error) {
			fr = fc;
			error = "Write error on the SD card";
		}
	}
	diskmgr_job_progress(dm_job.total / 2);
	/* our claim on the image is kept to the end: no one can put the half-made
	   image in a drive, and dmsys works on it as IMGFS_OWNED */
	if (!error && a->bootable)
		error = dmsys_install(a->path);
	if (error && made && unlink(a->path) != 0)
		ESP_LOGE(TAG, "the unfinished %s could not be deleted: %s", a->path, strerror(errno));
	diskmgr_release(a->path);
	free(fp);
	free(work);
	if (error)
		ESP_LOGE(TAG, "create %s: %s (FatFs %d)", a->path, error, fr);
	else
		ESP_LOGI(TAG, "create %s: done (%s)", a->path, a->fat32 ? "FAT32" : "FAT16");
	job_end(error);
	free(a);
	job_task_end(create_task_caps);
}

int diskmgr_hd_size_ok(int size_mb)
{
	for (int i = 0; diskmgr_hd_sizes_mb[i]; i++)
		if (diskmgr_hd_sizes_mb[i] == size_mb)
			return 1;
	return 0;
}

int diskmgr_create_hd(const char *folder, const char *name, int size_mb, int bootable)
{
	struct create_args *a;
	char dir[DM_PATH_MAX];
	uint64_t total, free_bytes;

	if (!dm_sd)
		return DM_ERR_NOSD;
	if (!diskmgr_image_name_ok(name))
		return DM_ERR_NAME;
	/* (the menus offer diskmgr_hd_sizes_mb; the serial console may ask for
	   any size in between) */
	if (size_mb < diskmgr_hd_sizes_mb[0] || size_mb > 32768)
		return DM_ERR_ARG;
	/* (by the size asked for, as the menus say it: "4 GB and more need
	   exFAT", though whole cylinders make that image 16 KB less than 4 GB) */
	int err = diskmgr_size_err((int64_t) size_mb * 1024 * 1024);
	if (!err)
		err = parse_id(folder ? folder : "hdd", dir, 0);
	if (err)
		return err;
	if (strcmp(dir, DM_DIR_HDD) != 0 && !under(dir, DM_DIR_HDD))
		return DM_ERR_CROSS;
	if (!is_dir(dir))
		return DM_ERR_NOFOLDER;
	a = calloc(1, sizeof(*a));
	if (!a)
		return DM_ERR_NOMEM;
	if (snprintf(a->path, sizeof(a->path), "%s/%s", dir, name) >= (int) sizeof(a->path)) {
		free(a);
		return DM_ERR_ARG;
	}
	/* whole cylinders of 16 heads x 63 sectors, what the emulated drive reports */
	a->sectors = (uint32_t) ((int64_t) size_mb * 1024 * 1024 / 512 / 1008) * 1008;
	a->bootable = bootable;
	a->fat32 = size_mb > MKFAT16_MAX_MB;
	if (exists(a->path)) {
		free(a);
		return DM_ERR_EXISTS;
	}
	if (diskmgr_sd_space(&total, &free_bytes) != 0) {
		free(a);
		return DM_ERR_IO;
	}
	if (free_bytes < (uint64_t) a->sectors * 512 + 1024 * 1024) {
		free(a);
		return DM_ERR_NOSPACE;
	}
	xSemaphoreTake(dm_lock, portMAX_DELAY);
	if (dm_job.active) {
		xSemaphoreGive(dm_lock);
		free(a);
		return DM_ERR_BUSY;
	}
	memset(&dm_job, 0, sizeof(dm_job));
	dm_job.active = 1;
	strlcpy(dm_job.name, name, sizeof(dm_job.name));
	dm_job.total = (int64_t) a->sectors * 512;
	xSemaphoreGive(dm_lock);
	err = diskmgr_acquire(a->path);
	if (!err && job_task_start(create_task, "dm_create", a, &create_task_caps) != 0) {
		diskmgr_release(a->path);
		err = DM_ERR_NOMEM;
	}
	if (err) {
		job_end(diskmgr_strerror(err));
		free(a);
	}
	return err;
}
#endif /* USE_DISKMGR */
