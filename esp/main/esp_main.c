/*
 * SPDX-FileCopyrightText: 2010-2022 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <stdio.h>
#include <inttypes.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_psram.h"
#include "esp_partition.h"
#include "driver/uart.h"
#include "esp_vfs.h"
#include "esp_vfs_fat.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"

#include "../../ini.h"
#include "../../pc.h"
#include "common.h"

//
#include "esp_private/system_internal.h"
#ifdef USE_DISKMGR
#include "diskmgr.h"
#include "settings.h"
#include "hostclock.h"
/* time the PC stood still with the disk menu open: not on its clock */
static uint32_t clock_skipped;
void emu_clock_skip(uint32_t us)
{
	clock_skipped += us;
}

uint32_t get_uticks()
{
	return (uint32_t) esp_system_get_time() - clock_skipped;
}
#else
uint32_t get_uticks()
{
	return esp_system_get_time();
}
#endif

void *psmalloc(long size);
void *fbmalloc(long size);
void *bigmalloc(size_t size)
{
	return psmalloc(size);
}

static char *pcram;
static long pcram_off;
static long pcram_len;
void *pcmalloc(long size)
{
	void *ret = pcram + pcram_off;

	size = (size + 31) / 32 * 32;
	if (pcram_off + size > pcram_len) {
		fprintf(stderr, "pcram error %ld %ld %ld\n", size, pcram_off, pcram_len);
		abort();
	}
	pcram_off += size;
	return ret;
}

void pcmalloc_init(void *ptr, long len)
{
	pcram = ptr;
	pcram_len = len;
}

int load_rom(void *phys_mem, const char *file, uword addr, int backward)
{
	if (file && file[0] == '/') {
		FILE *fp = fopen(file, "rb");
		assert(fp);
		fseek(fp, 0, SEEK_END);
		int len = ftell(fp);
		fprintf(stderr, "%s len %d\n", file, len);
		rewind(fp);
		if (backward)
			fread(phys_mem + addr - len, 1, len, fp);
		else
			fread(phys_mem + addr, 1, len, fp);
		fclose(fp);
		return len;
	}
	const esp_partition_t *part =
		esp_partition_find_first(ESP_PARTITION_TYPE_ANY,
					 ESP_PARTITION_SUBTYPE_ANY,
					 file);
	assert(part);
	int len = part->size;
	fprintf(stderr, "%s len %d\n", file, len);
	if (backward)
		esp_partition_read(part, 0, phys_mem + addr - len, len);
	else
		esp_partition_read(part, 0, phys_mem + addr, len);
	return len;
}

#define EXTMEM_FROM 4096
/* once the PC is made: the network and the web server allocate from here on */
#define EXTMEM_FROM_RUNNING 256

//
EventGroupHandle_t global_event_group;
struct Globals globals;

typedef struct {
	PC *pc;
	u8 *fb1;
	u8 *fb;
} Console;

#define NN 32
Console *console_init(int width, int height)
{
	Console *c = malloc(sizeof(Console));
#ifndef REDRAW_DIRECT
	c->fb1 = fbmalloc(LCD_WIDTH * LCD_HEIGHT / NN * 2);
#endif
	if (globals.panel_fb) {
		/* Zero-copy: VGA renders directly into the RGB DMA frame buffer */
		c->fb = globals.panel_fb;
	} else {
		c->fb = bigmalloc(LCD_WIDTH * LCD_HEIGHT * 2);
	}
	return c;
}

void lcd_draw(int x_start, int y_start, int x_end, int y_end, void *src);
#ifdef REDRAW_DIRECT
void lcd_draw_lines(const void *fb, int x, int y, int w, int h);
/* lines between two steps of the retrace state, about a slice */
#define REDRAW_DIRECT_LINES (LCD_HEIGHT / NN)
#endif
static void redraw(void *opaque,
		   int x, int y, int w, int h)
{
	Console *s = opaque;
#ifdef REDRAW_DIRECT
	/* the display driver reads the changed part of lines y .. y + h - 1
	   from the picture itself: no copy and no slices */
	while (h > 0) {
		int n = h < REDRAW_DIRECT_LINES ? h : REDRAW_DIRECT_LINES;
		lcd_draw_lines(s->fb, x, y, w, n);
		vga_step(s->pc->vga);
		y += n;
		h -= n;
	}
	return;
#endif
	for (int i = 0; i < NN; i++) {
#ifdef REDRAW_PARTIAL
		/* leave out the slices with no line of y .. y + h - 1 in them */
		int p0 = LCD_WIDTH * LCD_HEIGHT / NN * i;
		int p1 = LCD_WIDTH * LCD_HEIGHT / NN * (i + 1) - 1;
		if (p1 / LCD_WIDTH < y || p0 / LCD_WIDTH >= y + h)
			continue;
#endif
		uint16_t *src = (uint16_t *) s->fb;
		src += LCD_WIDTH * LCD_HEIGHT / NN * i;
		memcpy(s->fb1, src, LCD_WIDTH * LCD_HEIGHT / NN * 2);
		lcd_draw(0, LCD_WIDTH / NN * i,
			 LCD_HEIGHT, LCD_WIDTH / NN * (i + 1),
			 s->fb1);
		vga_step(s->pc->vga);
#ifndef REDRAW_NO_SLICE_DELAY
		usleep(900);
#endif
	}
}

static int pc_main(const char *file)
{
	PCConfig conf;
	memset(&conf, 0, sizeof(conf));
	conf.mem_size = 8 * 1024 * 1024;
	conf.vga_mem_size = 256 * 1024;
	conf.cpu_gen = 4;
	conf.fpu = 0;

	int err = ini_parse(file, parse_conf_ini, &conf);
	if (err) {
		fprintf(stderr, "error %d\n", err);
		return err;
	}

	if (conf.width != LCD_WIDTH || conf.height != LCD_HEIGHT) {
		fprintf(stderr, "fixing width/height mismatch %dx%d => %dx%d\n",
			conf.width, conf.height, LCD_WIDTH, LCD_HEIGHT);
		conf.width = LCD_WIDTH;
		conf.height = LCD_HEIGHT;
	}

#ifdef USE_DISKMGR
	/* the drive choices made in the disk menu or the web UI win over the ini's */
	diskmgr_boot_config(&conf);
#endif
#if CONFIG_SPIRAM_USE_MALLOC
	/* the emulator's own state stays in internal RAM (see app_main()) */
	heap_caps_malloc_extmem_enable(131072);
#endif
	Console *console = console_init(conf.width, conf.height);
	PC *pc = pc_new(redraw, console, console->fb, &conf);
#if CONFIG_SPIRAM_USE_MALLOC
	heap_caps_malloc_extmem_enable(EXTMEM_FROM_RUNNING);
#endif
#ifdef USE_DISKMGR
	diskmgr_start(pc, console->fb);
#endif
#if CONFIG_SPIRAM_USE_MALLOC
	/* malloc() falls back to PSRAM when internal RAM is used up; the
	   emulator's own state must not be what ends up there */
	if (esp_ptr_external_ram(pc) || esp_ptr_external_ram(pc->cpu) ||
	    esp_ptr_external_ram(pc->pic) || esp_ptr_external_ram(pc->i8042))
		fprintf(stderr, "WARNING: emulator state is in PSRAM (internal RAM ran out): slower\n");
	fprintf(stderr, "internal RAM free after pc_new: %u\n",
		(unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
#endif
	console->pc = pc;
	globals.pc = pc;
	globals.kbd = pc->kbd;
	globals.mouse = pc->mouse;
	xEventGroupSetBits(global_event_group, BIT0);

	load_bios_and_reset(pc);
#ifdef USE_ETH
	xEventGroupSetBits(global_event_group, BIT2);   /* app_main(): network may start */
#endif

	pc->boot_start_time = get_uticks();
	for (; pc->shutdown_state != 8;) {
#ifdef USE_DISKMGR
		/* a drive change from another task, or the disk menu */
		if (diskmgr_pending)
			diskmgr_poll();
#endif
		pc_step(pc);
	}
	return 0;
}

//

void *esp_psram_get(size_t *size);
void vga_task(void *arg);
void i2s_main();
void wifi_main(const char *, const char *);
void storage_init(void);
void usb_setup(void);
void sysmon_start(void);
#ifdef PERF_DEBUG
#include "perfdbg.h"
#endif

struct esp_ini_config {
	const char *filename;
	char ssid[16];
	char pass[32];
	int enable_usb;
#ifdef USE_ETH
	eth_config_t eth;
#endif
};

static void i386_task(void *arg)
{
	struct esp_ini_config *config = arg;
	int core_id = esp_cpu_get_core_id();
	fprintf(stderr, "main runs on core %d\n", core_id);
	/* Wait for LCD panel (and panel_fb) to be ready before starting the
	 * PC emulator.  console_init() uses globals.panel_fb if set. */
	xEventGroupWaitBits(global_event_group,
	                    BIT1,
	                    pdFALSE,
	                    pdFALSE,
	                    portMAX_DELAY);
	pc_main(config->filename);
	vTaskDelete(NULL);
}

static char *psram;
static long psram_off;
static long psram_len;
void *psmalloc(long size)
{
	void *ret = psram + psram_off;

	size = (size + 4095) / 4096 * 4096;
	if (psram_off + size > psram_len) {
		fprintf(stderr, "psram error %ld %ld %ld\n", size, psram_off, psram_len);
		abort();
	}
	psram_off += size;
	return ret;
}

void *fbmalloc(long size)
{
	void *fb = (uint8_t *) heap_caps_calloc(1, size, MALLOC_CAP_DMA);
	if (!fb) {
		fprintf(stderr, "fbmalloc error %ld\n", size);
		abort();
	}
	return fb;
}

static int parse_ini(void* user, const char* section,
		     const char* name, const char* value)
{
	struct esp_ini_config *conf = user;
#define SEC(a) (strcmp(section, a) == 0)
#define NAME(a) (strcmp(name, a) == 0)
	if (SEC("esp")) {
		if (NAME("ssid")) {
			if (strlen(value) < 32)
				strcpy(conf->ssid, value);
		} else if (NAME("pass")) {
			if (strlen(value) < 64)
				strcpy(conf->pass, value);
		} else if (NAME("enable_usb")) {
			conf->enable_usb = atoi(value);
#ifdef USE_ETH
		} else if (NAME("hostname")) {
			strlcpy(conf->eth.hostname, value, sizeof(conf->eth.hostname));
		} else if (NAME("ip")) {
			strlcpy(conf->eth.ip, value, sizeof(conf->eth.ip));
		} else if (NAME("netmask")) {
			strlcpy(conf->eth.netmask, value, sizeof(conf->eth.netmask));
		} else if (NAME("gateway")) {
			strlcpy(conf->eth.gateway, value, sizeof(conf->eth.gateway));
		} else if (NAME("web")) {
			conf->eth.web = atoi(value);
		} else if (NAME("ntp")) {
			strlcpy(conf->eth.ntp, value, sizeof(conf->eth.ntp));
#endif
		}
	}
#undef SEC
#undef NAME
	return 1;
}

void app_main(void)
{
	global_event_group = xEventGroupCreate();
#if CONFIG_SPIRAM_USE_MALLOC
	/*
	 * Internal RAM is short: the 512 KB L2 cache leaves 256 KB of it, and
	 * what can be used for DMA (drivers need that) is about 100 KB of
	 * heap.  So malloc() puts blocks of EXTMEM_FROM bytes and more in
	 * PSRAM (the file caches of the FAT mounts are the big ones), except
	 * while the emulator makes its own structures in pc_main().
	 */
	heap_caps_malloc_extmem_enable(EXTMEM_FROM);
#endif

#ifdef ESPDEBUG
	uart_config_t uart_config = {
		.baud_rate = 115200,
		.data_bits = UART_DATA_8_BITS,
		.parity	= UART_PARITY_DISABLE,
		.stop_bits = UART_STOP_BITS_1,
		.flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
		.source_clk = UART_SCLK_DEFAULT,
	};

	uart_param_config(UART_NUM_0, &uart_config);
	if (uart_driver_install(UART_NUM_0, 2 * 1024, 0, 0, NULL, 0) != ESP_OK) {
		assert(false);
	}
#endif

	i2s_main();
	storage_init();
#ifdef USE_DISKMGR
	diskmgr_init();
	/* (NVS is up: picture size, volume ... as the user left them) */
	settings_init();
#endif
#ifdef USE_HOSTCLOCK
	/* (before the PC starts: it reads its clock from the board's) */
	hostclock_init();
#endif

	esp_psram_init();
#ifndef PSRAM_ALLOC_LEN
	// use the whole psram
	size_t len;
	psram = esp_psram_get(&len);
	psram_len = len;
#else
	psram_len = PSRAM_ALLOC_LEN;
	psram = heap_caps_calloc(1, psram_len, MALLOC_CAP_SPIRAM);
#endif

	const static char *files[] = {
		"/sdcard/tiny386.ini",
		"/spiflash/tiny386.ini",
		NULL,
	};
	static struct esp_ini_config config;
#ifdef USE_ETH
	config.eth.web = 1;
#endif
	for (int i = 0; files[i]; i++) {
		if (ini_parse(files[i], parse_ini, &config) == 0) {
			config.filename = files[i];
			break;
		}
	}

	if (config.enable_usb) {
		vTaskDelay(2000 / portTICK_PERIOD_MS);
		usb_setup();
	}

	if (config.ssid[0]) {
		wifi_main(config.ssid, config.pass);
	}

#if defined(USE_DISKMGR) && defined(DISKMGR_CONSOLE)
	dmconsole_start();
#endif

	if (psram) {
#ifdef USE_DISKMGR
		/* the disk menu runs on this task and makes file calls (long names
		   are put together on the stack) */
		xTaskCreatePinnedToCore(i386_task, "i386_main", 6144, &config, 3, NULL, 1);
#else
		xTaskCreatePinnedToCore(i386_task, "i386_main", 4096, &config, 3, NULL, 1);
#endif
		xTaskCreatePinnedToCore(vga_task, "vga_task", 4096, NULL, 0, NULL, 0);
	}
#ifdef USE_ETH
	/* The network starts once the PC has its memory and its BIOS is
	   loaded.  What is left of the internal RAM is little: the
	   emulator's own structures must not end up in PSRAM (malloc() goes
	   there when internal RAM runs out), and reading the BIOS from flash
	   borrows about 16 KB of the heap the Ethernet MAC needs its buffers
	   from; started at the same moment, the MAC failed on some boots. */
	xEventGroupWaitBits(global_event_group, BIT2, pdFALSE, pdFALSE,
			    psram ? portMAX_DELAY : 0);
	eth_start(&config.eth);
#endif
	sysmon_start();
#ifdef PERF_DEBUG
	perfdbg_init();
#endif
}
