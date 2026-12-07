/*
 * Image files with 64-bit offsets, through FatFs (see imgio.h).
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "ff.h"

#include "esp_timer.h"
#include "imgio.h"
#include "diskmgr.h"

static const char *TAG = "imgio";

struct imgio {
	FIL fil;        /* (zeroed before f_open: FatFs allocates its sector
			   buffer only when the pointer in it is NULL) */
	int64_t pos;    /* of the stdio look-alikes */
	int writable;
	int fixed;      /* IMGIO_RW: the file must not grow */
	int complained; /* failed reads and writes logged so far */
};

/* A failed read or write of a drive's image is otherwise seen by nobody
   (the guest gets an IDE error at best): the first few go to the log. */
static void complain(imgio_t *f, const char *what, int64_t off, size_t n, FRESULT fr)
{
	if (f->complained >= 8)
		return;
	f->complained++;
	ESP_LOGE(TAG, "%s of %u bytes at %lld failed (FatFs %d)%s", what, (unsigned) n,
		 (long long) off, (int) fr,
		 f->complained == 8 ? "; no more of these for this file" : "");
}

static int fr_errno(FRESULT fr)
{
	switch (fr) {
	case FR_OK: return 0;
	case FR_NO_FILE: case FR_NO_PATH: case FR_INVALID_NAME: return ENOENT;
	case FR_EXIST: return EEXIST;
	case FR_DENIED: return EACCES;
	case FR_WRITE_PROTECTED: return EROFS;
	case FR_NOT_ENOUGH_CORE: return ENOMEM;
	case FR_TOO_MANY_OPEN_FILES: return ENFILE;
	default: return EIO;
	}
}

#if FF_USE_FASTSEEK
/* The table of the file's fragments.  0, or -1 when the FAT could not be
   read (FatFs has given up on the file object then). */
static int link_map(imgio_t *f, const char *path)
{
	DWORD words = 64;       /* 31 fragments; most images are in one */
	for (int i = 0; i < 2; i++) {
		DWORD *tbl = heap_caps_malloc(words * sizeof(DWORD), MALLOC_CAP_SPIRAM);
		if (!tbl) {
			ESP_LOGW(TAG, "%s: no memory for its cluster map (%u words): "
				 "seeks in it will be slow", path, (unsigned) words);
			return 0;
		}
		tbl[0] = words;
		f->fil.cltbl = tbl;
		FRESULT fr = f_lseek(&f->fil, CREATE_LINKMAP);
		if (fr == FR_OK) {
			if (tbl[0] > 4)
				ESP_LOGI(TAG, "%s is in %u pieces on its volume", path,
					 (unsigned) (tbl[0] / 2 - 1));
			return 0;
		}
		words = tbl[0];     /* what it takes */
		f->fil.cltbl = NULL;
		free(tbl);
		if (fr != FR_NOT_ENOUGH_CORE) {
			ESP_LOGE(TAG, "%s: its clusters cannot be read (FatFs %d)", path, fr);
			errno = EIO;
			return -1;
		}
		if (words > 256 * 1024)
			break;
	}
	ESP_LOGW(TAG, "%s is in too many pieces (%u) to keep track of: seeks in it "
		 "will be slow. Copying it to a freshly formatted card puts it in one.",
		 path, (unsigned) (words / 2));
	return 0;
}
#endif

imgio_t *imgio_open(const char *path, int mode)
{
	static const BYTE ff_modes[] = {
		[IMGIO_READ] = FA_READ,
		[IMGIO_RW] = FA_READ | FA_WRITE,
		[IMGIO_CREATE] = FA_CREATE_ALWAYS | FA_WRITE,
		[IMGIO_APPEND] = FA_OPEN_APPEND | FA_WRITE,
	};
	char ff_path[160];
	int seeks = mode & IMGIO_SEEKS;
	mode &= ~IMGIO_SEEKS;
	if (mode < 0 || mode > IMGIO_APPEND) {
		errno = EINVAL;
		return NULL;
	}
	if (storage_ff_path(path, ff_path, sizeof(ff_path)) != 0) {
		errno = ENOENT;
		return NULL;
	}
	imgio_t *f = heap_caps_calloc(1, sizeof(*f), MALLOC_CAP_SPIRAM);
	if (!f) {
		errno = ENOMEM;
		return NULL;
	}
	FRESULT fr = f_open(&f->fil, ff_path, ff_modes[mode]);
	if (fr != FR_OK) {
		free(f);
		if (fr != FR_NO_FILE && fr != FR_NO_PATH)
			ESP_LOGE(TAG, "%s: cannot be opened (FatFs %d)", path, (int) fr);
		errno = fr_errno(fr);
		return NULL;
	}
	f->writable = mode != IMGIO_READ;
	f->fixed = mode == IMGIO_RW;
#if FF_USE_FASTSEEK
	if (seeks && (mode == IMGIO_READ || mode == IMGIO_RW) && link_map(f, path) != 0) {
		f_close(&f->fil);
		free(f);
		return NULL;
	}
#else
	(void) seeks;
#endif
	return f;
}

int imgio_close(imgio_t *f)
{
	FRESULT fr = f_close(&f->fil);
#if FF_USE_FASTSEEK
	free(f->fil.cltbl);
#endif
	free(f);
	if (fr != FR_OK) {
		ESP_LOGE(TAG, "closing a file failed (FatFs %d)", (int) fr);
		errno = fr_errno(fr);
		return -1;
	}
	return 0;
}

int64_t imgio_size(imgio_t *f)
{
	return (int64_t) f_size(&f->fil);
}

static int seek_to(imgio_t *f, int64_t off)
{
	if (off < 0) {
		errno = EINVAL;
		return -1;
	}
	if ((FSIZE_t) off == f_tell(&f->fil))
		return 0;
	FRESULT fr = f_lseek(&f->fil, (FSIZE_t) off);
	if (fr != FR_OK) {
		complain(f, "a seek", off, 0, fr);
		errno = fr_errno(fr);
		return -1;
	}
	return 0;
}

int imgio_read(imgio_t *f, int64_t off, void *buf, size_t n)
{
	UINT br = 0;
	/* (FatFs's seek past the end of a file open for writing makes it
	   longer: nothing is read there instead) */
	if (off >= 0 && (FSIZE_t) off >= f_size(&f->fil))
		return 0;
	if (seek_to(f, off) != 0)
		return -1;
	FRESULT fr = f_read(&f->fil, buf, n, &br);
	if (fr != FR_OK) {
		complain(f, "a read", off, n, fr);
		errno = fr_errno(fr);
		return -1;
	}
	return (int) br;
}

int imgio_write(imgio_t *f, int64_t off, const void *buf, size_t n)
{
	UINT bw = 0;
	/* IMGIO_RW: the file keeps its size (a drive's image, whatever sector
	   the guest asks for).  The others are written at their end at most. */
	if (off < 0 || (FSIZE_t) off > f_size(&f->fil) ||
	    (f->fixed && (FSIZE_t) off + n > f_size(&f->fil))) {
		errno = EINVAL;
		return -1;
	}
	if (seek_to(f, off) != 0)
		return -1;
	FRESULT fr = f_write(&f->fil, buf, n, &bw);
	if (fr != FR_OK) {
		complain(f, "a write", off, n, fr);
		errno = fr_errno(fr);
		return -1;
	}
	if (bw != n) {
		errno = ENOSPC;
		return -1;
	}
	return 0;
}

int imgio_sync(imgio_t *f)
{
	FRESULT fr = f->writable ? f_sync(&f->fil) : FR_OK;
	if (fr != FR_OK) {
		ESP_LOGE(TAG, "a sync failed (FatFs %d)", (int) fr);
		errno = fr_errno(fr);
		return -1;
	}
	return 0;
}

int imgio_stat(const char *path, int64_t *size)
{
	char ff_path[160];
	/* (not on the stack: 300 bytes with the long name, and callers are deep) */
	FILINFO *fno;
	int ret = -1;
	FRESULT fr;
	if (storage_ff_path(path, ff_path, sizeof(ff_path)) != 0) {
		errno = ENOENT;
		return -1;
	}
	fno = heap_caps_malloc(sizeof(*fno), MALLOC_CAP_SPIRAM);
	if (!fno) {
		ESP_LOGE(TAG, "%s: no memory to look at it", path);
		errno = ENOMEM;
		return -1;
	}
	fr = f_stat(ff_path, fno);
	if (fr == FR_OK && !(fno->fattrib & AM_DIR)) {
		if (size)
			*size = (int64_t) fno->fsize;
		ret = 0;
	} else {
		/* (a card that fails here makes an image look missing: say so) */
		if (fr != FR_OK && fr != FR_NO_FILE && fr != FR_NO_PATH)
			ESP_LOGE(TAG, "%s: cannot be looked at (FatFs %d)", path, (int) fr);
		errno = fr == FR_OK ? ENOENT : fr_errno(fr);
	}
	free(fno);
	return ret;
}

/* ---- for ide.c ---- */

imgio_t *imgio_fopen(const char *path, const char *mode)
{
	return imgio_open(path, (strchr(mode, '+') ? IMGIO_RW : IMGIO_READ) | IMGIO_SEEKS);
}

int imgio_fclose(imgio_t *f)
{
	return imgio_close(f);
}

int imgio_fseeko(imgio_t *f, int64_t off, int whence)
{
	if (whence == SEEK_END)
		off += imgio_size(f);
	else if (whence == SEEK_CUR)
		off += f->pos;
	if (off < 0) {
		errno = EINVAL;
		return -1;
	}
	f->pos = off;
	return 0;
}

int64_t imgio_ftello(imgio_t *f)
{
	return f->pos;
}

/* These two are the emulated drives' (ide.c), called by the emulator's task,
   which stands still meanwhile: the time the card takes is not on the PC's
   clock (emu_clock_skip()).  With it there, a write that took longer than a
   timer tick left the next tick waiting when the guest's timer handler
   returned, and SMARTDRV writes from that handler: ticks nested until
   Windows 95 Setup's DOS extender ran out of interrupt stacks ("Standard
   Mode: Stack Overflow" while copying files, 2026-12-07). */
size_t imgio_fread(void *buf, size_t size, size_t n, imgio_t *f)
{
	int64_t t0 = esp_timer_get_time();
	int got = imgio_read(f, f->pos, buf, size * n);
	emu_clock_skip((uint32_t) (esp_timer_get_time() - t0));
	if (got <= 0)
		return 0;
	f->pos += got;
	return size ? (size_t) got / size : 0;
}

size_t imgio_fwrite(const void *buf, size_t size, size_t n, imgio_t *f)
{
	int64_t t0 = esp_timer_get_time();
	int err = imgio_write(f, f->pos, buf, size * n);
	emu_clock_skip((uint32_t) (esp_timer_get_time() - t0));
	if (err != 0)
		return 0;
	f->pos += size * n;
	return n;
}
#endif /* USE_DISKMGR */
