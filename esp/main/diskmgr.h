/*
 * Disk manager: which image file is in which drive of the emulated PC, the
 * list of images, and the rules for changing them.  The on-screen overlay
 * (overlay.c), the web server (web.c) and the serial console (dmconsole.c)
 * all go through here.  Built with USE_DISKMGR (board header).
 */
#ifndef DISKMGR_H
#define DISKMGR_H

#include <stdint.h>
#include <stddef.h>

#define DM_PATH_MAX 96
#define DM_NAME_MAX 40
#define DM_MAX_IMAGES 96

enum { DM_A, DM_B, DM_C, DM_D, DM_NDRIVES };
enum { DM_FLOPPY, DM_HD };

enum {
	DM_OK = 0,
	DM_ERR_INUSE,     /* the image is in a drive */
	DM_ERR_BUSY,      /* the image is being read or written by someone else */
	DM_ERR_NOTFOUND,
	DM_ERR_KIND,      /* a floppy for a hard disk drive, or the reverse */
	DM_ERR_OPEN,      /* the emulator could not open it */
	DM_ERR_TIMEOUT,   /* the emulator did not answer */
	DM_ERR_FIXED,     /* the drive is not ours to change (a CD, the raw card) */
	DM_ERR_NAME,      /* not an 8.3 name */
	DM_ERR_EXISTS,
	DM_ERR_NOSPACE,
	DM_ERR_NOSD,
	DM_ERR_IO,
	DM_ERR_ARG,
	DM_ERR_READONLY,  /* a built-in image */
	DM_ERR_SDREADABLE,/* format: the card has a file system we can read */
	DM_ERR_NOTSAVED,  /* the drive changed, but NVS did not take the choice */
	DM_ERR_NOMEM,
	DM_ERR_TOOBIG,    /* an image past the emulated drive's 28-bit sector numbers (128 GB) */
	DM_ERR_FAT32CARD, /* an image of 4 GB or more on a card that is not exFAT */
};

/* the SD card */
enum {
	DM_SD_NONE,        /* no card (it is looked for when the board starts) */
	DM_SD_OK,
	DM_SD_UNREADABLE,  /* a card with no FAT32 or exFAT file system on it */
	DM_SD_FORMATTING,
};

#define DM_DIR_FLOPPY  "/sdcard/FLOPPY"
#define DM_DIR_HDD     "/sdcard/HDD"
#define DM_DIR_BUILTIN "/spiflash"

typedef struct {
	char path[DM_PATH_MAX];   /* "/sdcard/HDD/GAMES.IMG" */
	char id[DM_NAME_MAX + 8]; /* "hdd/GAMES.IMG" */
	char name[DM_NAME_MAX];
	int64_t size;
	uint8_t kind;             /* DM_FLOPPY, DM_HD */
	uint8_t builtin;
	char in_use;              /* 'a'..'d', or 0 */
	uint8_t busy;
} dm_image_t;

typedef struct {
	int active;        /* running now */
	int finished;      /* ran, and ended (error[0] set if it failed) */
	char name[DM_NAME_MAX];
	int64_t done, total;
	char error[64];
} dm_job_t;

struct PCConfig_;
/* Start-up, in this order (esp_main.c): */
void diskmgr_init(void);                 /* storage is mounted */
void diskmgr_boot_config(void *pcconfig);/* ini is parsed: put our choices in */
void diskmgr_start(void *pc, void *fb);  /* the PC exists; called on its task */

/* The emulator's loop calls diskmgr_poll() when this is not 0. */
extern volatile int diskmgr_pending;
void diskmgr_poll(void);
/* Requests from other tasks, served on the emulator's task (overlay.c calls
   this from its own loop while the PC is paused). */
void diskmgr_serve(void);

/* Any task.  path NULL or "": empty the drive.  Hard disks reset the PC. */
int diskmgr_set(int drive, const char *path);
int diskmgr_reset(void);
int diskmgr_defaults(void);
void diskmgr_drive_path(int drive, char *out /* DM_PATH_MAX */);
int diskmgr_drive_fixed(int drive);
/* 'a'..'d' when the image is in a drive, else 0 */
char diskmgr_in_use(const char *path);

int diskmgr_list(dm_image_t *out, int max);
int diskmgr_sd_present(void);                  /* a card, and we can read it */
int diskmgr_sd_state(void);                    /* DM_SD_... */
/* The card's file system.  exFAT is the one to have: FAT32 holds no file of
   4 GB or more, so no image that big. */
enum { DM_FS_NONE, DM_FS_FAT16, DM_FS_FAT32, DM_FS_EXFAT };
int diskmgr_sd_fs(void);
const char *diskmgr_fs_name(int fs);           /* "exFAT" */
/* The largest image file, in bytes: what the card's file system holds in one
   file and the emulated drive can address.  0 without a readable card. */
int64_t diskmgr_max_image(void);
/* DM_OK when an image file of that many bytes can be on the card, or why not:
   DM_ERR_TOOBIG, DM_ERR_FAT32CARD, DM_ERR_NOSD, DM_ERR_IO (the card's file
   system could not be read) */
int diskmgr_size_err(int64_t size);
/* UPLOAD.BAK in /sdcard/FLOPPY or /sdcard/HDD back among the images, as
   RESCUEn.IMG; 0 when there is none left, -1 when it could not be renamed */
int diskmgr_rescue_bak(const char *dir);
/* 2^28 - 1 sectors, the most 28-bit LBA counts (no 48-bit LBA in ide.c): 128 GB */
#define DM_IMAGE_MAX ((((int64_t) 1 << 28) - 1) * 512)
#define DM_FAT_FILE_MAX ((int64_t) 0xFFFFFE00) /* 4 GB less a sector */
/* Format an unreadable card (never a readable one), on a task of its own:
   the state is DM_SD_FORMATTING, then DM_SD_OK, or DM_SD_UNREADABLE with
   diskmgr_sd_error() saying why.  Erases the card: ask first.
   fs: DM_FS_EXFAT (what to offer first) or DM_FS_FAT32. */
int diskmgr_sd_format(int fs);
/* "", or what is wrong with the card: why the last format failed, or that
   our folders could not be made on a card that is mounted */
const char *diskmgr_sd_error(void);
int diskmgr_sd_space(uint64_t *total, uint64_t *free_bytes);

/* An image's id ("hdd/GAMES.IMG") and its path. */
int diskmgr_id_to_path(const char *id, char *path /* DM_PATH_MAX */);
int diskmgr_path_to_id(const char *path, char *id /* DM_NAME_MAX + 8 */);
int diskmgr_is_builtin(const char *path);
/* "GAME.EXE": upper-case 8.3, nothing DOS would not take */
int diskmgr_name_ok(const char *name);
/* "GAMES.IMG": the same, ending in .IMG (only those are listed) */
int diskmgr_image_name_ok(const char *name);

/* The claim of a task that reads or writes an image file: it fails when the
   image is in a drive or claimed already, and while it is held the image
   cannot be put in a drive. */
int diskmgr_acquire(const char *path);
void diskmgr_release(const char *path);

/* New hard disk image in /sdcard/HDD, made by a task of its own. */
/* size_mb: 32 to 32768; FAT16 inside to 2048, FAT32 above.  DM_ERR_FAT32CARD
   for 4096 and up on a card that is not exFAT. */
int diskmgr_create_hd(const char *name, int size_mb, int bootable);
int diskmgr_hd_size_ok(int size_mb);       /* one of diskmgr_hd_sizes_mb */
void diskmgr_job(dm_job_t *out);
void diskmgr_request_overlay(void);
extern const int diskmgr_hd_sizes_mb[];   /* 0 ends the list */

const char *diskmgr_strerror(int err);

/* misc.c: is this the size of a floppy disk image?  (a long is 32 bits
   here: ask diskmgr_floppy_size() about a size that may be bigger) */
int emulink_floppy_is_size(long size);
int diskmgr_floppy_size(int64_t size);

/* esp_main.c: the PC stood still for this long; its clock does not count it */
void emu_clock_skip(uint32_t us);

/* overlay.c */
void overlay_init(void *fb);
void overlay_run(void *pc);                 /* on the emulator's task */
int overlay_key_event(int is_down, int linux_keycode);   /* 1: swallowed */
int overlay_is_open(void);
void overlay_vga_lock(void);
void overlay_vga_unlock(void);

/* keys from the USB keyboard or the serial console, to the overlay or the guest */
void kbd_event(int is_down, int linux_keycode);

/* imgfs.c: FatFs on an image file.  Two slots, so that files can be copied
   from one image to another.  imgfs_open() mounts (if that image is not
   mounted in the slot already) and locks the slot until imgfs_close(); the
   drive prefix for FatFs calls ("2:") is returned in drv.  The image stays
   mounted, and claimed, for a few seconds after the last use.
   mode: 0 read and write, 1 read-only, IMGFS_PEEK: read-only without a
   claim, for reading an image that may be in a drive (the boot floppy, when
   FreeDOS is copied), IMGFS_OWNED: read and write on the claim the caller
   holds already (a new image being made).
   imgfs_open() gives up with DM_ERR_BUSY when the slot stays locked for 3 s
   (a web request must not hang while FreeDOS is copied to a new image);
   imgfs_open_wait() takes the time to wait in ms, -1 for as long as it takes. */
#define IMGFS_PEEK 2
#define IMGFS_OWNED 3
int imgfs_open(int slot, const char *path, int mode, char *drv /* 4 */);
int imgfs_open_wait(int slot, const char *path, int mode, char *drv, int wait_ms);
void imgfs_close(int slot);
/* imgfs_close(), and the image is unmounted at once */
void imgfs_close_unmount(int slot);
/* Unmount now if that image (or, path NULL, any) is mounted and no one is
   using it.  0: not mounted any more. */
int imgfs_drop(const char *path);
void imgfs_init(void);

/* mkfat16.c: FAT16 to 2 GB, FAT32 above */
typedef int (*mkfat_write_fn)(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t nsect);
int mkfat16(uint32_t total_sectors, uint32_t volume_id, mkfat_write_fn wr, void *ctx);
int mkfat32(uint32_t total_sectors, uint32_t volume_id, mkfat_write_fn wr, void *ctx,
	    uint8_t *work, uint32_t work_sectors,
	    void (*progress)(uint32_t done, uint32_t total));
#define MKFAT16_MAX_MB 2048
/* Make a volume boot from the FreeDOS boot sector in bootsect (512 bytes):
   returns the sector to write at the partition's first sector in out (for
   FAT32 also at its sector 6, the copy). */
int mkfat16_bootsect(const uint8_t *current, const uint8_t *bootsect, uint8_t *out);
int mkfat32_bootsect(const uint8_t *current, const uint8_t *bootsect, uint8_t *out);

/* dmsys.c: FreeDOS onto a freshly formatted image; NULL or what went wrong */
const char *dmsys_install(const char *image);
#define MKFAT_PART_START 63

/* eth.c */
typedef struct {
	char hostname[32];
	char ip[16], netmask[16], gateway[16];
	int web;   /* 0: no web server */
} eth_config_t;
void eth_start(const eth_config_t *conf);
/* the network could not be started (not: no cable) */
int eth_failed(void);
/* "192.168.1.37", or "" with no address yet */
void eth_get_ip(char *out /* 16 */);
const char *eth_hostname(void);
int eth_link_up(void);

/* web.c */
void web_start(void);
int web_running(void);

/* dmconsole.c */
void dmconsole_start(void);

#endif /* DISKMGR_H */
