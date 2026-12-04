/*
 * Image files with 64-bit offsets.
 *
 * off_t is a 32-bit long in this toolchain, so stdio and the POSIX calls
 * stop at 2 GB in a file (and stat() gives a wrapped size).  FatFs itself
 * counts file sizes in 64 bits when exFAT is on, so image files are opened
 * through it directly: the emulator's disks (../../ide.c), the web server's
 * uploads and downloads, and FatFs-on-an-image (imgfs.c).
 *
 * Paths are the usual ones ("/sdcard/HDD/BIG.IMG", "/spiflash/hd.img").
 * What can go wrong is left in errno (ENOENT, ENOSPC, EIO, ...).
 */
#ifndef IMGIO_H
#define IMGIO_H

#include <stdint.h>
#include <stddef.h>

typedef struct imgio imgio_t;

enum {
	IMGIO_READ,    /* a file that is there, read only */
	IMGIO_RW,      /* a file that is there, read and written; it cannot grow
			  (a write that would reach past its end fails) */
	IMGIO_CREATE,  /* a new or emptied file, written from its start */
	IMGIO_APPEND,  /* written on at its end (made, empty, when it is not
			  there: look at imgio_size()) */
};
/* with IMGIO_READ or IMGIO_RW: many seeks will follow.  The file's clusters
   are looked up once (FatFs's "fast seek"), so that a seek does not walk
   the FAT: on FAT32 that is about 1 MB of FAT (16 KB clusters) for one
   step back in a 4 GB file.  Costs that walk at open; a contiguous file on exFAT needs none. */
#define IMGIO_SEEKS 0x10

imgio_t *imgio_open(const char *path, int mode);
int imgio_close(imgio_t *f);                    /* 0, or -1: the last writes may be lost */
int64_t imgio_size(imgio_t *f);
/* bytes read (fewer than n only at the end of the file, 0 past it), or -1 */
int imgio_read(imgio_t *f, int64_t off, void *buf, size_t n);
int imgio_write(imgio_t *f, int64_t off, const void *buf, size_t n);   /* 0, or -1 */
int imgio_sync(imgio_t *f);

/* 0 and the size of a file; -1 when there is none (a folder is none; errno
   ENOENT) or it could not be looked at (another errno, and a log line) */
int imgio_stat(const char *path, int64_t *size);

/* storage.c: "/sdcard/HDD/X.IMG" -> "1:/HDD/X.IMG", the name FatFs's own
   calls take.  -1: not on a FAT volume that is mounted. */
int storage_ff_path(const char *path, char *out, size_t size);

/* The handful of stdio calls ide.c uses, with the same meaning, so that it
   needs no other change than their names (see the top of ide.c). */
imgio_t *imgio_fopen(const char *path, const char *mode);   /* "rb", "r+b" */
int imgio_fclose(imgio_t *f);
int imgio_fseeko(imgio_t *f, int64_t off, int whence);
int64_t imgio_ftello(imgio_t *f);
size_t imgio_fread(void *buf, size_t size, size_t n, imgio_t *f);
size_t imgio_fwrite(const void *buf, size_t size, size_t n, imgio_t *f);

#endif /* IMGIO_H */
