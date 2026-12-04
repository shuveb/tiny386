/*
 * FatFs on a disk image file, for the web server's file browser and for
 * putting FreeDOS on a new image (see diskmgr.h).
 *
 * Each slot is a FatFs "physical drive" whose sectors are read and written
 * in the image file.  FatFs finds the first FAT partition behind a partition
 * table by itself and takes a floppy image (no table) as it is, so FAT12,
 * FAT16 and FAT32 images all go the same way.
 */
#ifdef USE_DISKMGR
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "ff.h"
#include "diskio_impl.h"

#include "diskmgr.h"
#include "imgio.h"

#define SLOTS 2
#define IDLE_US (5 * 1000000LL)

static const char *TAG = "imgfs";

static struct slot {
	SemaphoreHandle_t lock;
	BYTE pdrv;
	imgio_t *f;             /* NULL: nothing mounted */
	int mode;               /* as given to imgfs_open() */
	int readonly;
	int claimed;            /* the claim on the image is ours to give back */
	uint32_t sectors;
	char path[DM_PATH_MAX];
	FATFS *fs;
	int64_t last_use;
} slots[SLOTS];

static struct slot *by_pdrv(BYTE pdrv)
{
	for (int i = 0; i < SLOTS; i++)
		if (slots[i].pdrv == pdrv)
			return &slots[i];
	return NULL;
}

static DSTATUS dio_init(BYTE pdrv)
{
	struct slot *s = by_pdrv(pdrv);
	return s && s->f ? (s->readonly ? STA_PROTECT : 0) : STA_NOINIT;
}

static DRESULT dio_read(BYTE pdrv, BYTE *buf, uint32_t sector, unsigned count)
{
	struct slot *s = by_pdrv(pdrv);
	if (!s || !s->f)
		return RES_NOTRDY;
	if (sector + count > s->sectors)
		return RES_PARERR;
	return imgio_read(s->f, (int64_t) sector * 512, buf, count * 512) == (int) (count * 512) ?
		RES_OK : RES_ERROR;
}

static DRESULT dio_write(BYTE pdrv, const BYTE *buf, uint32_t sector, unsigned count)
{
	struct slot *s = by_pdrv(pdrv);
	if (!s || !s->f)
		return RES_NOTRDY;
	if (s->readonly)
		return RES_WRPRT;
	if (sector + count > s->sectors)
		return RES_PARERR;
	return imgio_write(s->f, (int64_t) sector * 512, buf, count * 512) == 0 ? RES_OK : RES_ERROR;
}

static DRESULT dio_ioctl(BYTE pdrv, BYTE cmd, void *buf)
{
	struct slot *s = by_pdrv(pdrv);
	if (!s || !s->f)
		return RES_NOTRDY;
	switch (cmd) {
	case CTRL_SYNC:
		if (!s->readonly && imgio_sync(s->f) != 0) {
			ESP_LOGE(TAG, "%s: sync: %s", s->path, strerror(errno));
			return RES_ERROR;
		}
		return RES_OK;
	case GET_SECTOR_COUNT:
		*(LBA_t *) buf = s->sectors;
		return RES_OK;
	case GET_SECTOR_SIZE:
		*(WORD *) buf = 512;
		return RES_OK;
	case GET_BLOCK_SIZE:
		*(DWORD *) buf = 1;
		return RES_OK;
	}
	return RES_PARERR;
}

static const ff_diskio_impl_t dio = {
	.init = dio_init,
	.status = dio_init,
	.read = dio_read,
	.write = dio_write,
	.ioctl = dio_ioctl,
};

/* the slot's lock is held */
static void unmount(struct slot *s)
{
	char drv[4] = { '0' + s->pdrv, ':', 0 };
	if (!s->f)
		return;
	f_mount(NULL, drv, 0);
	/* (FatFs has written everything by now: every f_close() and f_mkdir()
	   syncs, and reports it when that fails) */
	if (imgio_close(s->f) != 0)
		ESP_LOGE(TAG, "%s: close: %s", s->path, strerror(errno));
	s->f = NULL;
	if (s->claimed)
		diskmgr_release(s->path);
	s->claimed = 0;
	s->path[0] = 0;
}

int imgfs_open_wait(int slot, const char *path, int mode, char *drv, int wait_ms)
{
	struct slot *s = &slots[slot];
	int64_t size = 0;
	int readonly = mode == 1 || mode == IMGFS_PEEK;
	int claim = mode == 0 || mode == 1;

	if (!s->fs || !s->lock)
		return DM_ERR_IO;
	if (xSemaphoreTake(s->lock, wait_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(wait_ms)) != pdTRUE)
		return DM_ERR_BUSY;
	drv[0] = '0' + s->pdrv;
	drv[1] = ':';
	drv[2] = 0;
	if (s->f && strcasecmp(s->path, path) == 0 && s->mode == mode) {
		s->last_use = esp_timer_get_time();
		return DM_OK;
	}
	unmount(s);
	int err = claim ? diskmgr_acquire(path) : DM_OK;
	if (err) {
		xSemaphoreGive(s->lock);
		return err;
	}
	/* (IMGIO_SEEKS: FatFs jumps between the image's FAT and its data) */
	s->f = imgio_open(path, (readonly ? IMGIO_READ : IMGIO_RW) | IMGIO_SEEKS);
	if (!s->f) {
		err = errno == ENOENT ? DM_ERR_NOTFOUND : DM_ERR_IO;
		ESP_LOGW(TAG, "%s: open: %s", path, strerror(errno));
	} else if ((size = imgio_size(s->f)) < 512) {
		err = DM_ERR_KIND;
	} else if (size / 512 > UINT32_MAX) {
		err = DM_ERR_TOOBIG;    /* (FatFs counts sectors in 32 bits: 2 TB) */
	}
	if (err) {
		if (s->f)
			imgio_close(s->f);
		s->f = NULL;
		if (claim)
			diskmgr_release(path);
		xSemaphoreGive(s->lock);
		return err;
	}
	s->sectors = (uint32_t) (size / 512);
	s->mode = mode;
	s->readonly = readonly;
	s->claimed = claim;
	strlcpy(s->path, path, sizeof(s->path));
	FRESULT fr = f_mount(s->fs, drv, 1);
	if (fr != FR_OK) {
		ESP_LOGW(TAG, "%s: mount failed (FatFs %d)", path, fr);
		unmount(s);
		xSemaphoreGive(s->lock);
		return fr == FR_NO_FILESYSTEM ? DM_ERR_KIND : DM_ERR_IO;
	}
	s->last_use = esp_timer_get_time();
	return DM_OK;
}

int imgfs_open(int slot, const char *path, int mode, char *drv)
{
	return imgfs_open_wait(slot, path, mode, drv, 3000);
}

void imgfs_close(int slot)
{
	struct slot *s = &slots[slot];
	s->last_use = esp_timer_get_time();
	xSemaphoreGive(s->lock);
}

void imgfs_close_unmount(int slot)
{
	struct slot *s = &slots[slot];
	unmount(s);
	xSemaphoreGive(s->lock);
}

int imgfs_drop(const char *path)
{
	int left = 0;
	for (int i = 0; i < SLOTS; i++) {
		struct slot *s = &slots[i];
		if (!s->lock || !s->f)   /* (a glance without the lock) */
			continue;
		if (xSemaphoreTake(s->lock, 0) != pdTRUE) {
			left |= !path || strcasecmp(s->path, path) == 0;
			continue;
		}
		if (s->f && (!path || strcasecmp(s->path, path) == 0))
			unmount(s);
		xSemaphoreGive(s->lock);
	}
	return left;
}

/* an image nobody has used for a while is given back */
static void idle_task(void *arg)
{
	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(1000));
		for (int i = 0; i < SLOTS; i++) {
			struct slot *s = &slots[i];
			if (!s->lock || !s->f || xSemaphoreTake(s->lock, 0) != pdTRUE)
				continue;
			if (s->f && esp_timer_get_time() - s->last_use > IDLE_US)
				unmount(s);
			xSemaphoreGive(s->lock);
		}
	}
}

void imgfs_init(void)
{
	for (int i = 0; i < SLOTS; i++) {
		struct slot *s = &slots[i];
		s->pdrv = FF_DRV_NOT_USED;
		if (ff_diskio_get_drive(&s->pdrv) != ESP_OK) {
			ESP_LOGE(TAG, "no free FatFs drive (CONFIG_FATFS_VOLUME_COUNT)");
			continue;
		}
		ff_diskio_register(s->pdrv, &dio);
		s->lock = xSemaphoreCreateMutex();
		s->fs = heap_caps_calloc(1, sizeof(FATFS), MALLOC_CAP_SPIRAM);
		if (!s->lock || !s->fs)
			ESP_LOGE(TAG, "no memory: images cannot be browsed");
	}
	if (xTaskCreatePinnedToCoreWithCaps(idle_task, "imgfs_idle", 3072, NULL, 1, NULL, 0,
					    SLOW_TASK_STACK_CAPS) != pdPASS)
		ESP_LOGE(TAG, "the idle task did not start: a browsed image stays busy "
			 "until it is put in a drive");
}
#endif /* USE_DISKMGR */
