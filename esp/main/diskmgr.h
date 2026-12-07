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
#define DM_ID_MAX 80
#define DM_MAX_IMAGES 160
/* Folders in /sdcard/FLOPPY, /sdcard/HDD and /sdcard/CDROM: this many below each other, and
   this many in all.  Their names are 1 to 8 characters and have no dot, so
   the deepest image's path is 63 characters. */
#define DM_MAX_DEPTH 4
#define DM_MAX_FOLDERS 64

/* A: B: floppies, C: D: hard disks (first IDE channel), and the CD-ROM
   drive (the second channel's master; DOS gives it the first free letter,
   so the user is told "CD-ROM", and "e" is only its name in NVS, in the
   API and in an image's in_use) */
enum { DM_A, DM_B, DM_C, DM_D, DM_E, DM_NDRIVES };
#define DM_CDROM DM_E
#define DM_CD_IDE_INDEX 2       /* PCConfig.disks[], pc_change_cd() */
enum { DM_FLOPPY, DM_HD, DM_CD };

enum {
	DM_OK = 0,
	DM_ERR_INUSE,     /* the image is in a drive */
	DM_ERR_BUSY,      /* the image is being read or written by someone else */
	DM_ERR_NOTFOUND,
	DM_ERR_KIND,      /* a floppy for a hard disk drive, a CD for a floppy drive, ... */
	DM_ERR_OPEN,      /* the emulator could not open it */
	DM_ERR_TIMEOUT,   /* the emulator did not answer */
	DM_ERR_FIXED,     /* the drive is not ours to change (the ini file's CD or raw card) */
	DM_ERR_NAME,      /* not an 8.3 name ending in .IMG (.ISO for a CD image) */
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
	DM_ERR_FOLDERNAME,/* not a folder's name */
	DM_ERR_NOFOLDER,  /* the folder is not there */
	DM_ERR_DEPTH,     /* folders more than DM_MAX_DEPTH below each other */
	DM_ERR_NOTEMPTY,  /* a folder with something in it */
	DM_ERR_FOREIGN,   /* a folder with files in it that are not images: not deleted */
	DM_ERR_CROSS,     /* a move between FLOPPY, HDD and CDROM, or into the folder itself */
	DM_ERR_NOFS,      /* a CD image: there is no looking into it */
	DM_ERR_FOLDERS,   /* DM_MAX_FOLDERS folders are there: no more */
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
#define DM_DIR_CDROM   "/sdcard/CDROM"
#define DM_DIR_BUILTIN "/spiflash"

typedef struct {
	char path[DM_PATH_MAX];   /* "/sdcard/HDD/DOS/GAMES.IMG" */
	char id[DM_ID_MAX];       /* "hdd/DOS/GAMES.IMG" */
	char name[DM_NAME_MAX];   /* "GAMES.IMG" */
	int64_t size;
	uint8_t kind;             /* DM_FLOPPY, DM_HD, DM_CD */
	uint8_t builtin;
	char in_use;              /* 'a'..'e', or 0 */
	uint8_t busy;
} dm_image_t;

typedef struct {
	char id[DM_ID_MAX];       /* "hdd/DOS", "floppy/GAMES/RPG" */
} dm_folder_t;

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

/* Any task.  path NULL or "": empty the drive.  Hard disks reset the PC;
   floppies and CDs change while it runs. */
int diskmgr_set(int drive, const char *path);
int diskmgr_drive_kind(int drive);             /* DM_FLOPPY, DM_HD, DM_CD */
/* The same for what the drive really is: it differs from the kind only for
   a drive the ini file fixed (a CD drive as C: or D:, a hard disk where the
   CD-ROM drive is).  For showing the drive, not for the rules. */
int diskmgr_drive_media(int drive);
const char *diskmgr_drive_label(int drive);    /* "A:" ... "D:", "CD-ROM" */
/* DM_FLOPPY, DM_HD or DM_CD by the folder of the card the path lies under;
   -1 for a path elsewhere (a built-in image is a floppy or a hard disk by
   its size) */
int diskmgr_path_kind(const char *path);
const char *diskmgr_kind_ext(int kind);        /* ".IMG", for DM_CD ".ISO" */
const char *diskmgr_kind_dir(int kind);        /* DM_DIR_FLOPPY, ... */
/* the size of a CD image: whole 2048-byte sectors, or whole raw ones of
   2352 bytes (a BIN dump), 17 of them at least */
int diskmgr_cd_size(int64_t size);
int diskmgr_reset(void);
int diskmgr_defaults(void);
void diskmgr_drive_path(int drive, char *out /* DM_PATH_MAX */);
int diskmgr_drive_fixed(int drive);
/* 'a'..'e' when the image is in a drive, else 0 */
char diskmgr_in_use(const char *path);

/* The images, and the folders on the card (DM_MAX_FOLDERS of them: the
   list is also what the search works from).  Returns the number of images;
   an image's folder is its id without the last part.
   *cut (if not NULL) is set when the lists are not everything on the card:
   more images or folders than fit, or a folder that could not be read. */
int diskmgr_list(dm_image_t *out, int max, dm_folder_t *folders, int *nfolders, int *cut);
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
/* UPLOAD.BAK in /sdcard/FLOPPY, /sdcard/HDD or /sdcard/CDROM back among the
   images, as RESCUEn.IMG (.ISO); 0 when there is none left, -1 when it could
   not be renamed */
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

/* An image's id ("hdd/GAMES.IMG", "hdd/DOS/GAMES.IMG") and its path. */
int diskmgr_id_to_path(const char *id, char *path /* DM_PATH_MAX */);
int diskmgr_path_to_id(const char *path, char *id /* DM_ID_MAX */);
int diskmgr_is_builtin(const char *path);
/* "GAME.EXE": upper-case 8.3, nothing DOS would not take */
int diskmgr_name_ok(const char *name);
/* "GAMES.IMG": the same, ending in .IMG (only those are listed) */
int diskmgr_image_name_ok(const char *name);
/* the same for an image of that kind: "GAMES.IMG", for DM_CD "GAMES.ISO"
   or "GAMES.BIN" (how a disc is read goes by its content, not its name) */
int diskmgr_kind_name_ok(const char *name, int kind);
/* "GAMES": the same, without a dot (a folder on the card) */
int diskmgr_folder_name_ok(const char *name);

/* Folders on the card.  A folder's id is "floppy", "hdd" or "cdrom" (the top
   ones, which are always there) and the folders below, "hdd/DOS/GAMES". */
int diskmgr_folder_path(const char *id, char *path /* DM_PATH_MAX */);
/* DM_OK when the folder an image's path lies in is there, else DM_ERR_NOFOLDER */
int diskmgr_image_folder_ok(const char *image_path);
int diskmgr_mkdir(const char *id);
/* An empty folder; with recursive, the images and folders in it too (never
   while one of them is in a drive or busy; files that are not images stay,
   and the folder with them: DM_ERR_FOREIGN). */
int diskmgr_rmdir(const char *id, int recursive);
/* Rename or move an image ("floppy/A.IMG" to "floppy/GAMES/B.IMG") or a
   folder with all that is in it ("hdd/DOS" to "hdd/OLD/DOS").  Never from
   one of floppy, hdd and cdrom to another, never onto something that is there. */
int diskmgr_move(const char *from_id, const char *to_id);

/* The claim of a task that reads or writes an image file: it fails when the
   image is in a drive or claimed already, and while it is held the image
   cannot be put in a drive. */
int diskmgr_acquire(const char *path);
void diskmgr_release(const char *path);

/* New hard disk image in /sdcard/HDD, made by a task of its own. */
/* folder: "hdd", "hdd/DOS" (NULL: "hdd").
   size_mb: 32 to 32768; FAT16 inside to 2048, FAT32 above.  DM_ERR_FAT32CARD
   for 4096 and up on a card that is not exFAT. */
int diskmgr_create_hd(const char *folder, const char *name, int size_mb, int bootable);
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
	char ntp[64];   /* the time server; "": the default, "0": none (hostclock.c) */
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
