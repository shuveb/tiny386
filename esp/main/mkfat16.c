/*
 * Make a hard disk image DOS can use: a partition table with one active
 * partition over the whole disk, formatted FAT16 (mkfat16, to 2 GB) or
 * FAT32 (mkfat32, above that: DOS 7.1, Windows 95 OSR2 and later, FreeDOS).
 *
 * Plain C with no ESP dependency: it is also built and tested on the host
 * (dos/tools/mkfat16-test.sh).
 *
 * Geometry.  tiny386's IDE disk reports 16 heads and 63 sectors a track, and
 * its SeaBIOS (built for QEMU, translation taken from CMOS, which says
 * "none") passes that on unchanged through INT 13h, with the cylinders cut
 * at 1024.  So the BPB says 16 heads / 63 sectors for every size; past 1024
 * cylinders (504 MB) DOS has to use LBA, and the partition type says so
 * (0Eh, 0Ch for FAT32).  FatFs's f_mkfs() would write 255 heads, which is
 * why this exists.
 */
#include <stdint.h>
#include <string.h>
#include "diskmgr.h"

#define HEADS 16
#define SPT 63
#define ROOT_ENTRIES 512

/*
 * Master boot record code: moves itself to 0600h, finds the active
 * partition, reads its first sector to 7C00h (by LBA when the BIOS has the
 * INT 13h extensions, else by the CHS in the table) and jumps to it with
 * DL = drive and SI = the partition's table entry.  INT 18h when there is
 * nothing to boot.  Written for this file; the listing:
 *
 *   0000 cli / xor ax,ax / mov ss,ax / mov sp,7C00h / mov ds,ax / mov es,ax
 *   000C sti / cld / mov si,7C00h / mov di,0600h / mov cx,0100h / rep movsw
 *   0019 jmp 0000:061Eh
 *   001E mov si,07BEh / mov cl,4
 *   0023 cmp byte [si],80h / je 0031 / add si,16 / dec cl / jnz 0023
 *   002F int 18h
 *   0031 mov bp,si / push dx
 *   0034 mov ah,41h / mov bx,55AAh / int 13h / pop dx / push dx
 *   003D jc 0060 / cmp bx,0AA55h / jne 0060
 *   0045 push dword 0 / push dword [bp+8] / push 0 / push 7C00h / push 1
 *   0053 push 10h / mov ah,42h / mov si,sp / int 13h / lea sp,[si+16]
 *   005E jnc 0072
 *   0060 pop dx / push dx / mov dh,[bp+1] / mov cx,[bp+2]
 *   0068 mov ax,0201h / mov bx,7C00h / int 13h / jc 0083
 *   0072 cmp word [7DFEh],0AA55h / jne 0083
 *   007A pop dx / mov si,bp / jmp 0000:7C00h
 *   0083 int 18h
 */
static const uint8_t mbr_code[] = {
	0xFA, 0x31, 0xC0, 0x8E, 0xD0, 0xBC, 0x00, 0x7C, 0x8E, 0xD8, 0x8E, 0xC0,
	0xFB, 0xFC, 0xBE, 0x00, 0x7C, 0xBF, 0x00, 0x06, 0xB9, 0x00, 0x01, 0xF3,
	0xA5, 0xEA, 0x1E, 0x06, 0x00, 0x00,
	0xBE, 0xBE, 0x07, 0xB1, 0x04,
	0x80, 0x3C, 0x80, 0x74, 0x09, 0x83, 0xC6, 0x10, 0xFE, 0xC9, 0x75, 0xF4,
	0xCD, 0x18,
	0x89, 0xF5, 0x52,
	0xB4, 0x41, 0xBB, 0xAA, 0x55, 0xCD, 0x13, 0x5A, 0x52,
	0x72, 0x21, 0x81, 0xFB, 0x55, 0xAA, 0x75, 0x1B,
	0x66, 0x6A, 0x00, 0x66, 0xFF, 0x76, 0x08, 0x6A, 0x00, 0x68, 0x00, 0x7C,
	0x6A, 0x01,
	0x6A, 0x10, 0xB4, 0x42, 0x89, 0xE6, 0xCD, 0x13, 0x8D, 0x64, 0x10,
	0x73, 0x12,
	0x5A, 0x52, 0x8A, 0x76, 0x01, 0x8B, 0x4E, 0x02,
	0xB8, 0x01, 0x02, 0xBB, 0x00, 0x7C, 0xCD, 0x13, 0x72, 0x11,
	0x81, 0x3E, 0xFE, 0x7D, 0x55, 0xAA, 0x75, 0x09,
	0x5A, 0x89, 0xEE, 0xEA, 0x00, 0x7C, 0x00, 0x00, 0x90,
	0xCD, 0x18,
};

/*
 * Boot sector code of a disk with no system on it, at offset 3Eh:
 *   003E xor ax,ax / mov ds,ax / mov si,7C60h
 *   0045 lodsb / or al,al / jz 0053 / mov ah,0Eh / mov bx,7 / int 10h / jmp 0045
 *   0053 xor ax,ax / int 16h / int 19h / jmp $
 *   0060 the message
 */
static const uint8_t noboot_code[] = {
	0x31, 0xC0, 0x8E, 0xD8, 0xBE, 0x60, 0x7C,
	0xAC, 0x08, 0xC0, 0x74, 0x09, 0xB4, 0x0E, 0xBB, 0x07, 0x00, 0xCD, 0x10,
	0xEB, 0xF2,
	0x31, 0xC0, 0xCD, 0x16, 0xCD, 0x19, 0xEB, 0xFE,
};
static const char noboot_msg[] =
	"\r\nThis disk has no operating system on it.\r\n"
	"Put a boot floppy in A: and press a key.\r\n";

static void put16(uint8_t *p, uint32_t v)
{
	p[0] = v;
	p[1] = v >> 8;
}

static void put32(uint8_t *p, uint32_t v)
{
	put16(p, v);
	put16(p + 2, v >> 16);
}

/* a partition table entry's cylinder/head/sector bytes */
static void put_chs(uint8_t *p, uint32_t lba)
{
	uint32_t c = lba / (HEADS * SPT);
	uint32_t h = lba / SPT % HEADS;
	uint32_t s = lba % SPT + 1;
	if (c > 1023) {     /* out of reach by CHS: the last one there is */
		c = 1023;
		h = HEADS - 1;
		s = SPT;
	}
	p[0] = h;
	p[1] = s | ((c >> 8) << 6);
	p[2] = c;
}

static uint8_t sec[512];    /* (one job at a time: diskmgr.c) */

/* the master boot record, and the rest of the first track zeroed */
static int write_mbr(uint32_t part, uint8_t type, uint32_t volume_id, mkfat_write_fn wr, void *ctx)
{
	memset(sec, 0, 512);
	memcpy(sec, mbr_code, sizeof(mbr_code));
	put32(sec + 0x1B8, volume_id ^ 0x5A5A1234);     /* disk signature */
	uint8_t *e = sec + 0x1BE;
	e[0] = 0x80;
	put_chs(e + 1, MKFAT_PART_START);
	e[4] = type;
	put_chs(e + 5, MKFAT_PART_START + part - 1);
	put32(e + 8, MKFAT_PART_START);
	put32(e + 12, part);
	sec[510] = 0x55;
	sec[511] = 0xAA;
	if (wr(ctx, 0, sec, 1) != 0)
		return -1;
	memset(sec, 0, 512);
	for (uint32_t i = 1; i < MKFAT_PART_START; i++)
		if (wr(ctx, i, sec, 1) != 0)
			return -1;
	return 0;
}

int mkfat16(uint32_t total_sectors, uint32_t volume_id, mkfat_write_fn wr, void *ctx)
{
	uint32_t cyl = total_sectors / (HEADS * SPT);
	uint32_t part = cyl * HEADS * SPT - MKFAT_PART_START;
	uint32_t root_secs = ROOT_ENTRIES * 32 / 512;
	uint32_t spc, fatsz, clusters;

	if (cyl < 4)
		return -1;
	/* the smallest cluster, from 2 KB up, that keeps the count a FAT16 one */
	for (spc = 4; ; spc *= 2) {
		fatsz = 1;
		for (;;) {
			clusters = (part - 1 - root_secs - 2 * fatsz) / spc;
			uint32_t need = ((clusters + 2) * 2 + 511) / 512;
			if (need <= fatsz)
				break;
			fatsz = need;
		}
		if (clusters <= 65524)
			break;
		if (spc == 64) {
			/* 2 GB is just over what FAT16 holds: the partition
			   stops a few clusters short of the end of the disk */
			if (clusters > 65524 + 64)
				return -1;
			clusters = 65524;
			part = 1 + root_secs + 2 * fatsz + clusters * spc;
			break;
		}
	}
	if (clusters < 4085)
		return -1;          /* that would be FAT12 */

	if (write_mbr(part, part < 65536 ? 0x04 :
		      MKFAT_PART_START + part > 1024u * HEADS * SPT ? 0x0E : 0x06,
		      volume_id, wr, ctx) != 0)
		return -1;

	/* boot sector (sec is all zeros here) */
	sec[0] = 0xEB;
	sec[1] = 0x3C;
	sec[2] = 0x90;
	memcpy(sec + 3, "TINY386 ", 8);
	put16(sec + 11, 512);
	sec[13] = spc;
	put16(sec + 14, 1);                 /* reserved sectors */
	sec[16] = 2;                        /* FATs */
	put16(sec + 17, ROOT_ENTRIES);
	put16(sec + 19, part < 65536 ? part : 0);
	sec[21] = 0xF8;
	put16(sec + 22, fatsz);
	put16(sec + 24, SPT);
	put16(sec + 26, HEADS);
	put32(sec + 28, MKFAT_PART_START);  /* hidden sectors */
	put32(sec + 32, part < 65536 ? 0 : part);
	sec[36] = 0x80;                     /* drive */
	sec[38] = 0x29;
	put32(sec + 39, volume_id);
	memcpy(sec + 43, "NO NAME    ", 11);
	memcpy(sec + 54, "FAT16   ", 8);
	memcpy(sec + 0x3E, noboot_code, sizeof(noboot_code));
	memcpy(sec + 0x60, noboot_msg, sizeof(noboot_msg));
	sec[510] = 0x55;
	sec[511] = 0xAA;
	if (wr(ctx, MKFAT_PART_START, sec, 1) != 0)
		return -1;

	/* two FATs and the root directory */
	uint32_t lba = MKFAT_PART_START + 1;
	for (int f = 0; f < 2; f++) {
		for (uint32_t i = 0; i < fatsz; i++) {
			memset(sec, 0, 512);
			if (i == 0) {
				put16(sec, 0xFFF8);
				put16(sec + 2, 0xFFFF);
			}
			if (wr(ctx, lba++, sec, 1) != 0)
				return -1;
		}
	}
	memset(sec, 0, 512);
	for (uint32_t i = 0; i < root_secs; i++)
		if (wr(ctx, lba++, sec, 1) != 0)
			return -1;
	return 0;
}

/*
 * What FreeDOS's SYS does to make a FAT16 volume boot: the volume keeps its
 * own name and BPB (bytes 03h..3Dh of its boot sector), everything else comes from
 * FreeDOS's boot sector, which finds and loads KERNEL.SYS from the root
 * directory.
 */
int mkfat16_bootsect(const uint8_t *current, const uint8_t *bootsect, uint8_t *out)
{
	if (bootsect[510] != 0x55 || bootsect[511] != 0xAA ||
	    memcmp(bootsect + 54, "FAT16", 5) != 0)
		return -1;
	memcpy(out, bootsect, 512);
	memcpy(out + 0x03, current + 0x03, 0x3E - 0x03);
	return 0;
}

/*
 * FAT32.  32 reserved sectors with the boot sector at 0, the FSINFO sector
 * at 1 and their copies at 6 and 7, two FATs, the root directory in cluster
 * 2.  The clusters are bigger than Windows would make them (4 KB to 4 GB,
 * then doubling with the size, 32 KB at 32 GB): that keeps each FAT at about
 * 4 MB, which an emulated 486 reads in a bearable time when DOS counts the
 * free space.
 *
 * work is a buffer of work_sectors sectors (the FATs are written through
 * it, a sector at a time would take minutes on an SD card); progress, if
 * not NULL, is called with the sectors written so far and in all.
 */
int mkfat32(uint32_t total_sectors, uint32_t volume_id, mkfat_write_fn wr, void *ctx,
	    uint8_t *work, uint32_t work_sectors,
	    void (*progress)(uint32_t done, uint32_t total))
{
	const uint32_t reserved = 32;
	uint32_t cyl = total_sectors / (HEADS * SPT);
	uint32_t spc, fatsz, clusters;

	if (cyl < 4 || work_sectors < 1)
		return -1;
	uint32_t part = cyl * HEADS * SPT - MKFAT_PART_START;
	for (spc = 8; ; spc *= 2) {
		fatsz = 1;
		for (;;) {
			if (part < reserved + 2 * fatsz + spc)
				return -1;
			clusters = (part - reserved - 2 * fatsz) / spc;
			uint32_t need = ((clusters + 2) * 4 + 511) / 512;
			if (need <= fatsz)
				break;
			fatsz = need;
		}
		if (clusters <= 0x108000 || spc == 64)
			break;
	}
	if (clusters < 65525 || clusters > 0x0FFFFFF5)
		return -1;          /* that would not be FAT32 */

	if (write_mbr(part, MKFAT_PART_START + part > 1024u * HEADS * SPT ? 0x0C : 0x0B,
		      volume_id, wr, ctx) != 0)
		return -1;

	/* boot sector (sec is all zeros here) */
	sec[0] = 0xEB;
	sec[1] = 0x58;
	sec[2] = 0x90;
	memcpy(sec + 3, "TINY386 ", 8);
	put16(sec + 11, 512);
	sec[13] = spc;
	put16(sec + 14, reserved);
	sec[16] = 2;                        /* FATs */
	sec[21] = 0xF8;
	put16(sec + 24, SPT);
	put16(sec + 26, HEADS);
	put32(sec + 28, MKFAT_PART_START);  /* hidden sectors */
	put32(sec + 32, part);
	put32(sec + 36, fatsz);
	put32(sec + 44, 2);                 /* the root directory's cluster */
	put16(sec + 48, 1);                 /* FSINFO */
	put16(sec + 50, 6);                 /* copy of the boot sector */
	sec[64] = 0x80;                     /* drive */
	sec[66] = 0x29;
	put32(sec + 67, volume_id);
	memcpy(sec + 71, "NO NAME    ", 11);
	memcpy(sec + 82, "FAT32   ", 8);
	/* the same code as on FAT16, at 5Ah with its message at 80h */
	memcpy(sec + 0x5A, noboot_code, sizeof(noboot_code));
	sec[0x5A + 5] = 0x80;
	memcpy(sec + 0x80, noboot_msg, sizeof(noboot_msg));
	sec[510] = 0x55;
	sec[511] = 0xAA;
	if (wr(ctx, MKFAT_PART_START, sec, 1) != 0 ||
	    wr(ctx, MKFAT_PART_START + 6, sec, 1) != 0)
		return -1;
	/* FSINFO: all clusters free but the root directory's */
	memset(sec, 0, 512);
	put32(sec, 0x41615252);
	put32(sec + 484, 0x61417272);
	put32(sec + 488, clusters - 1);
	put32(sec + 492, 3);
	sec[510] = 0x55;
	sec[511] = 0xAA;
	if (wr(ctx, MKFAT_PART_START + 1, sec, 1) != 0 ||
	    wr(ctx, MKFAT_PART_START + 7, sec, 1) != 0)
		return -1;
	/* the other reserved sectors: zeros, the third boot sector's signature */
	for (uint32_t i = 2; i < reserved; i++) {
		if (i == 6 || i == 7)
			continue;
		memset(sec, 0, 512);
		if (i == 2 || i == 8) {
			sec[510] = 0x55;
			sec[511] = 0xAA;
		}
		if (wr(ctx, MKFAT_PART_START + i, sec, 1) != 0)
			return -1;
	}

	/* two FATs and the root directory's cluster */
	uint32_t lba = MKFAT_PART_START + reserved;
	uint32_t all = 2 * fatsz + spc, done = 0;
	for (int f = 0; f < 3; f++) {
		uint32_t left = f < 2 ? fatsz : spc;
		int first = f < 2;
		while (left) {
			uint32_t n = left < work_sectors ? left : work_sectors;
			memset(work, 0, (size_t) n * 512);
			if (first) {
				put32(work, 0x0FFFFFF8);
				put32(work + 4, 0x0FFFFFFF);
				put32(work + 8, 0x0FFFFFFF);    /* the root directory ends here */
				first = 0;
			}
			if (wr(ctx, lba, work, n) != 0)
				return -1;
			lba += n;
			left -= n;
			done += n;
			if (progress)
				progress(done, all);
		}
	}
	return 0;
}

/*
 * The same for FAT32: the volume's BPB is bytes 03h..59h, and the boot
 * sector has a copy (sector 6 of the partition) that gets the same.
 */
int mkfat32_bootsect(const uint8_t *current, const uint8_t *bootsect, uint8_t *out)
{
	if (bootsect[510] != 0x55 || bootsect[511] != 0xAA ||
	    memcmp(bootsect + 82, "FAT32", 5) != 0)
		return -1;
	memcpy(out, bootsect, 512);
	memcpy(out + 0x03, current + 0x03, 0x5A - 0x03);
	return 0;
}
