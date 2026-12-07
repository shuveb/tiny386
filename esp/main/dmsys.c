/*
 * FreeDOS onto a freshly formatted hard disk image: what SYS and a copy of
 * the boot floppy would do.
 *
 *  - The boot sector is FreeDOS's, for FAT16 or for FAT32 as the image is
 *    (/spiflash/fat16bs.bin and fat32bs.bin, built by dos/build-bootsect.sh),
 *    around the image's own BPB.
 *  - Every file on the boot floppy in flash (/spiflash/freedos.img) is
 *    copied over, KERNEL.SYS and FDCONFIG.SYS included; FDAUTO.BAT is
 *    written here, as the floppy's says A: everywhere.
 * Nothing of FreeDOS is in the firmware itself.
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "ff.h"

#include "diskmgr.h"
#include "imgio.h"

#define SRC_FLOPPY "/spiflash/freedos.img"
#define BOOTSECT16 "/spiflash/fat16bs.bin"
#define BOOTSECT32 "/spiflash/fat32bs.bin"
#define COPY_BUF   (16 * 1024)

static const char fdauto[] =
	"@echo off\r\n"
	"SET DOSDRV=C:\r\n"
	"SET DOSDIR=C:\\FREEDOS\r\n"
	"SET LANG=EN\r\n"
	"SET TZ=UTC\r\n"
	"SET NLSPATH=%dosdir%\\NLS\r\n"
	"SET PATH=%dosdir%\\BIN\r\n"
	"SET DIRCMD=/OGN /Y\r\n"
	"SET COPYCMD=/-Y\r\n"
	"SET OS_NAME=FreeDOS\r\n"
	"SET OS_VERSION=1.4\r\n"
	"alias reboot=fdapm warmboot\r\n"
	"alias halt=fdapm poweroff\r\n"
	"CTMOUSE.EXE > NUL\r\n"
	/* the CD-ROM drive (UDVD2.SYS in FDCONFIG.SYS, copied from the floppy) */
	"SHSUCDX.COM /D:?ESPCD001 /~+ /Q+ > NUL\r\n"
	/* the start screen, as the floppy's (dos/floppy/FDAUTO.BAT); ESPC.COM
	   (the banner, colours, the CD drive's letter) comes with the floppy's
	   files, and a floppy from before it has none */
	"if not exist C:\\FREEDOS\\BIN\\ESPC.COM goto plain\r\n"
	"cls\r\n"
	"echo.\r\n"
	"ESPC\r\n"
	"echo.\r\n"
	"ESPC  {0E}Ctrl+Alt+F12{07}  the menu: floppy, hard disk and CD images, settings, reset\r\n"
	"ESPC  {0E}Web page{07}      http://espc386.local, or the address the menu shows:\r\n"
	"ESPC                upload and manage images, look into them, the same settings\r\n"
	"echo.\r\n"
	"ESPC  {0B}C:{07}            this hard disk image; FreeDOS and its programs in C:\\FREEDOS\r\n"
	"ESPC  {0B}{cd}{07}            CD-ROM: discs are put in from the menu or the web page\r\n"
	"echo.\r\n"
	"goto end\r\n"
	":plain\r\n"
	"echo.\r\n"
	"echo FreeDOS 1.4 on ESPC386, booted from this hard disk image.\r\n"
	"echo.\r\n"
	":end\r\n";

static struct {
	FIL in, out;
	char src[160], dst[160];
	uint8_t *buf;
} *w;

static const char *TAG = "dmsys";

/* the message, with what FatFs said in the log */
static const char *failed(const char *msg, const char *what, FRESULT fr)
{
	ESP_LOGE(TAG, "%s: %s (FatFs %d)", what, msg, fr);
	return msg;
}

static const char *copy_file(void)
{
	UINT br, bw;
	const char *error = NULL;
	FRESULT fr;
	if ((fr = f_open(&w->in, w->src, FA_READ)) != FR_OK)
		return failed("A file on the boot floppy could not be read", w->src, fr);
	if ((fr = f_open(&w->out, w->dst, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) {
		f_close(&w->in);
		return failed("A file could not be created on the new image", w->dst, fr);
	}
	for (;;) {
		if ((fr = f_read(&w->in, w->buf, COPY_BUF, &br)) != FR_OK) {
			error = failed("A file on the boot floppy could not be read", w->src, fr);
			break;
		}
		if (br == 0)
			break;
		if ((fr = f_write(&w->out, w->buf, br, &bw)) != FR_OK || bw != br) {
			error = failed(fr == FR_OK ? "The new image is too small for FreeDOS" :
				       "Write error on the new image", w->dst, fr);
			break;
		}
	}
	f_close(&w->in);
	if ((fr = f_close(&w->out)) != FR_OK && !error)
		error = failed("Write error on the new image", w->dst, fr);
	return error;
}

/* w->src and w->dst name a directory each; they are put back before returning */
static const char *copy_tree(int depth)
{
	FF_DIR dir;
	FILINFO fno;
	const char *error = NULL;
	size_t sl = strlen(w->src), dl = strlen(w->dst);

	FRESULT fr;

	/* a file left out would make a system that only half works: an error */
	if (depth > 6)
		return failed("The boot floppy's folders are too deep", w->src, FR_OK);
	if ((fr = f_opendir(&dir, w->src)) != FR_OK)
		return failed("The boot floppy could not be read", w->src, fr);
	while (!error) {
		if ((fr = f_readdir(&dir, &fno)) != FR_OK) {
			error = failed("The boot floppy could not be read", w->src, fr);
			break;
		}
		if (!fno.fname[0])
			break;
		/* the short name on both sides: DOS does not see long ones */
		const char *name = fno.altname[0] ? fno.altname : fno.fname;
		if (sl + strlen(name) + 2 > sizeof(w->src) || dl + strlen(name) + 2 > sizeof(w->dst)) {
			error = failed("A path on the boot floppy is too long", w->src, FR_OK);
			break;
		}
		if (depth == 0 && strcasecmp(name, "FDAUTO.BAT") == 0)
			continue;
		snprintf(w->src + sl, sizeof(w->src) - sl, "/%.64s", name);
		snprintf(w->dst + dl, sizeof(w->dst) - dl, "/%.64s", name);
		if (fno.fattrib & AM_DIR) {
			fr = f_mkdir(w->dst);
			if (fr != FR_OK && fr != FR_EXIST)
				error = failed("A folder could not be made on the new image", w->dst, fr);
			else
				error = copy_tree(depth + 1);
		} else {
			error = copy_file();
		}
		w->src[sl] = 0;
		w->dst[dl] = 0;
	}
	f_closedir(&dir);
	return error;
}

static const char *write_bootsect(const char *image)
{
	/* Not on the stack: this task's stack can be in RTC RAM, and the SD
	   driver cannot read a whole sector straight into that ("sdmmc_read_blocks
	   failed (0x106)").  From PSRAM it goes through the driver's own buffer. */
	uint8_t *bs = heap_caps_malloc(3 * 512, MALLOC_CAP_SPIRAM), *cur = bs + 512, *out = bs + 1024;
	const char *error = NULL;
	const int64_t at = (int64_t) MKFAT_PART_START * 512;
	imgio_t *img = NULL;
	FILE *f = NULL;
	int fat32 = 0;

	if (!bs)
		return "Out of memory";
	errno = 0;
	if (!(img = imgio_open(image, IMGIO_RW))) {
		error = "The new image could not be opened";
	} else if (imgio_read(img, at, cur, 512) != 512) {
		error = "The new image could not be read";
	} else {
		fat32 = memcmp(cur + 82, "FAT32", 5) == 0;
		f = fopen(fat32 ? BOOTSECT32 : BOOTSECT16, "rb");
		size_t n = f ? fread(bs, 1, 512, f) : 0;
		if (f)
			fclose(f);
		if (!f)
			error = fat32 ? "fat32bs.bin is not in the board's flash" :
				"fat16bs.bin is not in the board's flash";
		else if (n != 512)
			error = "The boot sector file in flash is not a boot sector";
		else if ((fat32 ? mkfat32_bootsect(cur, bs, out) : mkfat16_bootsect(cur, bs, out)) != 0)
			error = fat32 ? "fat32bs.bin is not a FAT32 boot sector" :
				"fat16bs.bin is not a FAT16 boot sector";
		else if (imgio_write(img, at, out, 512) != 0 ||
			 (fat32 && imgio_write(img, at + 6 * 512, out, 512) != 0))
			error = "Write error on the new image";
	}
	int saved = errno;
	if (img && imgio_close(img) != 0 && !error) {
		saved = errno;
		error = "Write error on the new image";
	}
	if (error)
		ESP_LOGE(TAG, "boot sector of %s: %s (%s)", image, error, strerror(saved));
	free(bs);
	return error;
}

const char *dmsys_install(const char *image)
{
	char sdrv[4], ddrv[4];
	UINT bw;
	FRESULT fr;
	const char *error = write_bootsect(image);
	if (error)
		return error;
	w = heap_caps_calloc(1, sizeof(*w) + COPY_BUF, MALLOC_CAP_SPIRAM);
	if (!w)
		return "Out of memory";
	w->buf = (uint8_t *) (w + 1);
	/* both slots are kept to the end (a web request for one gets "busy"
	   after 3 s); the caller holds the claim on the new image */
	if (imgfs_open_wait(1, SRC_FLOPPY, IMGFS_PEEK, sdrv, -1) != DM_OK) {
		free(w);
		w = NULL;
		return "The boot floppy in flash (freedos.img) could not be read";
	}
	if (imgfs_open_wait(0, image, IMGFS_OWNED, ddrv, -1) != DM_OK) {
		imgfs_close_unmount(1);
		free(w);
		w = NULL;
		return "The new image could not be opened";
	}
	strcpy(w->src, sdrv);
	strcpy(w->dst, ddrv);
	error = copy_tree(0);
	if (!error) {
		snprintf(w->dst, sizeof(w->dst), "%s/FDAUTO.BAT", ddrv);
		if ((fr = f_open(&w->out, w->dst, FA_CREATE_ALWAYS | FA_WRITE)) != FR_OK) {
			error = failed("Write error on the new image", w->dst, fr);
		} else {
			fr = f_write(&w->out, fdauto, sizeof(fdauto) - 1, &bw);
			FRESULT fc = f_close(&w->out);
			if (fr != FR_OK || bw != sizeof(fdauto) - 1 || fc != FR_OK)
				error = failed("Write error on the new image", w->dst, fr ? fr : fc);
		}
	}
	/* unmounted here: the caller's claim ends soon, and nothing of ours may
	   have the image open after that */
	imgfs_close_unmount(0);
	imgfs_close_unmount(1);
	free(w);
	w = NULL;
	return error;
}
#endif /* USE_DISKMGR */
