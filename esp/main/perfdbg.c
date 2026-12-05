/*
 * Where the emulator's time goes (PERF_DEBUG in the board header; off).
 *
 * - A timer interrupt on core 1, the emulator's, notes where it interrupted
 *   (program counter and return address) PERF_HZ times a second.
 * - The cache's own counters (hits and misses of the L1 caches of both cores
 *   and of the L2 cache in front of flash and PSRAM), and the core's cycle
 *   and instruction counters.
 * - "dm perf cal": what a read and a write cost in memory that is in the L1
 *   cache, in the L2 cache only, and in neither (PSRAM).
 * - "dm perf hdmi off|on": the read-out of the HDMI frame buffer from PSRAM
 *   (166 MB/s, all the time) stopped and started again.  The link stays up:
 *   the DSI host sends colour bars of its own meanwhile.
 *
 * Sampling starts by itself the first time the PC goes into a graphics mode
 * and stops when it leaves it (perfdbg_mode(), called by vga.c), which is
 * dos/doombench.sh's timed part; also "dm perf start" and "dm perf stop".
 * With PERF_HDMI_OFF the read-out is stopped for that time as well.  At the
 * stop everything is printed on the console, between "perf: begin" and
 * "perf: end"; dos/tools/perfreport.py turns that into names.
 */
#ifdef PERF_DEBUG
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "driver/gptimer.h"
#include "riscv/rvruntime-frames.h"
#include "riscv/csr.h"
#include "soc/soc.h"
#include "soc/cache_reg.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "common.h"
#include "../../pc.h"
#include "perfdbg.h"

/* not a divisor of the 10 ms tick, so that the samples do not keep step with it */
#define PERF_PERIOD_US 487
#define PERF_MAX (160 * 1024)	/* samples: 78 s */

struct sample {
	uint32_t pc, ra;
};
static struct sample *samples;
static volatile uint32_t nsamples;
static volatile int running, prime;
static gptimer_handle_t timer;
static TaskHandle_t dump_task_h;
static int64_t t_start, t_stop;

/*
 * The cache's counters: 36 for the L1 caches from offset 0x180, 36 for the L2
 * cache from 0x300.  In each block: buses 0 to 3 of the instruction side
 * (hits, misses, conflicts, reads of the next level), then buses 0 to 3 of
 * the data side (the same and writes to the next level).  Bus 0 is core 0,
 * bus 1 core 1.  They are 32 bits wide and the hit counters wrap in under a
 * minute, so the interrupt adds them up twice a second.
 */
#define NCNT 72
static uint64_t cnt[NCNT];
static uint32_t cnt_last[NCNT];
static uint64_t cycles, instret, guest;
static uint32_t cyc_last, ins_last, guest_last;
static CPUI386 *guest_cpu;

static inline uint32_t cnt_reg(int i)
{
	return DR_REG_CACHE_BASE + (i < 36 ? 0x180 + 4 * i : 0x300 + 4 * (i - 36));
}

static void IRAM_ATTR cnt_read(int add)
{
	for (int i = 0; i < NCNT; i++) {
		uint32_t v = REG_READ(cnt_reg(i));
		if (add)
			cnt[i] += (uint32_t) (v - cnt_last[i]);
		cnt_last[i] = v;
	}
}

static bool IRAM_ATTR on_alarm(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *ctx)
{
	if (!running)
		return false;
	/* the interrupted task's registers are on its stack, and the kernel
	   has put the address in the first word of its control block */
	const RvExcFrame *f = *(RvExcFrame **) xTaskGetCurrentTaskHandle();
	uint32_t n = nsamples;
	uint32_t c = RV_READ_CSR(mcycle), i = RV_READ_CSR(minstret);
	/* the emulator adds to its count at the end of a run of instructions */
	uint32_t g = (uint32_t) cpui386_get_cycle(guest_cpu);
	if (prime) {
		cnt_read(0);
		prime = 0;
	} else {
		cycles += (uint32_t) (c - cyc_last);
		instret += (uint32_t) (i - ins_last);
		guest += (uint32_t) (g - guest_last);
		if ((n & 1023) == 0)
			cnt_read(1);
	}
	cyc_last = c;
	ins_last = i;
	guest_last = g;
	if (n < PERF_MAX) {
		samples[n].pc = f->mepc;
		samples[n].ra = f->ra;
		nsamples = n + 1;
	}
	return false;
}

/* on core 1, above the emulator: the timer's interrupt goes to the core
   that registers the callback */
static void setup_task(void *arg)
{
	const gptimer_config_t cfg = {
		.clk_src = GPTIMER_CLK_SRC_DEFAULT,
		.direction = GPTIMER_COUNT_UP,
		.resolution_hz = 1000000,
	};
	const gptimer_event_callbacks_t cbs = { .on_alarm = on_alarm };
	const gptimer_alarm_config_t alarm = {
		.alarm_count = PERF_PERIOD_US,
		.reload_count = 0,
		.flags.auto_reload_on_alarm = true,
	};
	if (gptimer_new_timer(&cfg, &timer) != ESP_OK ||
	    gptimer_register_event_callbacks(timer, &cbs, NULL) != ESP_OK ||
	    gptimer_enable(timer) != ESP_OK ||
	    gptimer_set_alarm_action(timer, &alarm) != ESP_OK) {
		printf("perf: no timer\n");
		timer = NULL;
	}
	xTaskNotifyGive((TaskHandle_t) arg);
	/* not deleted: core 1's idle task, which would free it, never runs */
	vTaskSuspend(NULL);
}

void perfdbg_hdmi(int on)
{
	esp_err_t err = esp_lcd_dpi_panel_set_pattern(globals.panel,
		on ? MIPI_DSI_PATTERN_NONE : MIPI_DSI_PATTERN_BAR_VERTICAL);
	printf("perf: hdmi read-out %s%s\n", on ? "on" : "off", err == ESP_OK ? "" : " FAILED");
}

void perfdbg_start(void)
{
	if (!timer || !samples || running || !globals.pc)
		return;
	guest_cpu = (CPUI386 *) ((PC *) globals.pc)->cpu;
	nsamples = 0;
	memset(cnt, 0, sizeof(cnt));
	cycles = instret = guest = 0;
	prime = 1;
	t_start = esp_timer_get_time();
	running = 1;
	gptimer_set_raw_count(timer, 0);
	gptimer_start(timer);
	printf("perf: started\n");
}

void perfdbg_stop(void)
{
	if (!running)
		return;
	running = 0;
	t_stop = esp_timer_get_time();
	gptimer_stop(timer);
	xTaskNotifyGive(dump_task_h);
}

void perfdbg_mode(int mode)
{
	static int state;	/* 0 no graphics yet, 1 in it, 2 done */
	if (state == 0 && mode == 2) {
		state = 1;
#ifdef PERF_HDMI_OFF
		perfdbg_hdmi(0);
#endif
		perfdbg_start();
	} else if (state == 1 && mode != 2) {
		state = 2;
		perfdbg_stop();
#ifdef PERF_HDMI_OFF
		perfdbg_hdmi(1);
#endif
	}
}

static int by_pc(const void *a, const void *b)
{
	uint32_t x = ((const struct sample *) a)->pc, y = ((const struct sample *) b)->pc;
	return (x > y) - (x < y);
}

static int by_ra(const void *a, const void *b)
{
	uint32_t x = ((const struct sample *) a)->ra, y = ((const struct sample *) b)->ra;
	return (x > y) - (x < y);
}

/* "perf: <tag> address:count ..." for every address, eight a line */
static void histogram(const char *tag, int ra)
{
	uint32_t n = nsamples, col = 0;
	qsort(samples, n, sizeof(samples[0]), ra ? by_ra : by_pc);
	for (uint32_t i = 0; i < n; ) {
		uint32_t v = ra ? samples[i].ra : samples[i].pc, j = i;
		while (j < n && (ra ? samples[j].ra : samples[j].pc) == v)
			j++;
		if (col == 0)
			printf("perf: %s", tag);
		printf(" %lx:%lu", (unsigned long) v, (unsigned long) (j - i));
		if (++col == 8) {
			printf("\n");
			col = 0;
		}
		i = j;
	}
	if (col)
		printf("\n");
}

static void dump_task(void *arg)
{
	for (;;) {
		ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
		vTaskDelay(pdMS_TO_TICKS(20));	/* an interrupt on its way has gone by */
		cnt_read(1);
		printf("perf: begin %lu samples, %d us apart, %lu ms\n", (unsigned long) nsamples,
		       PERF_PERIOD_US, (unsigned long) ((t_stop - t_start) / 1000));
		printf("perf: cycles %llu instructions %llu guest %llu\n", cycles, instret, guest);
		for (int i = 0; i < NCNT; i += 4)
			printf("perf: c %d %llu %llu %llu %llu\n", i, cnt[i], cnt[i + 1], cnt[i + 2], cnt[i + 3]);
		histogram("p", 0);
		histogram("r", 1);
		printf("perf: end\n");
	}
}

/* a pseudo-random walk over a buffer (words: a power of two): ns a read
   (or write) of one word */
static unsigned walk(uint32_t *buf, uint32_t words, int n, int write, uint32_t *sum)
{
	uint32_t x = 12345, s = 0;
	int64_t t = esp_timer_get_time();
	for (int i = 0; i < n; i++) {
		x = x * 1664525 + 1013904223;
		uint32_t at = (x >> 8) & (words - 1);
		if (write)
			buf[at] = x;
		else
			s += buf[at];
	}
	t = esp_timer_get_time() - t;
	*sum += s;
	return (unsigned) (t * 1000 / n);
}

/*
 * What memory costs.  This task's core is core 0: the data counters to
 * look at are bus 0's (the lines "perf: c 16" of L1 and "perf: c 52" of L2).
 */
void perfdbg_cal(void)
{
	static const struct { const char *what; uint32_t bytes; } sizes[] = {
		{ "in the L1 cache (16 KB)", 16 << 10 },
		{ "in the L2 cache (256 KB)", 256 << 10 },
		{ "in PSRAM (4 MB)", 4 << 20 },
	};
	const int n = 200000;
	uint32_t sum = 0;
	for (int k = 0; k < 3; k++) {
		uint32_t words = sizes[k].bytes / 4;
		uint32_t *buf = heap_caps_malloc(sizes[k].bytes, MALLOC_CAP_SPIRAM);
		if (!buf) {
			printf("perf: no memory\n");
			return;
		}
		memset(buf, 1, sizes[k].bytes);
		walk(buf, words, n, 0, &sum);	/* into the cache, if it fits */
		for (int w = 0; w < 2; w++) {
			uint32_t m1 = REG_READ(CACHE_L1_DBUS0_ACS_MISS_CNT_REG);
			uint32_t m2 = REG_READ(CACHE_L2_DBUS0_ACS_MISS_CNT_REG);
			unsigned ns = walk(buf, words, n, w, &sum);
			m1 = REG_READ(CACHE_L1_DBUS0_ACS_MISS_CNT_REG) - m1;
			m2 = REG_READ(CACHE_L2_DBUS0_ACS_MISS_CNT_REG) - m2;
			printf("perf: %s %s: %u ns each; %d of them, %lu L1 misses, %lu L2 misses\n",
			       w ? "write" : "read", sizes[k].what, ns, n,
			       (unsigned long) m1, (unsigned long) m2);
		}
		free(buf);
	}
	printf("perf: cal done (%lu)\n", (unsigned long) sum);
}

void perfdbg_init(void)
{
	/* the counters of both cores' buses, L1 and L2, on and at zero */
	REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, 0x00330033);
	REG_WRITE(CACHE_L1_CACHE_ACS_CNT_CTRL_REG, 0x00000033);
	REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, 0x33003300);
	REG_WRITE(CACHE_L2_CACHE_ACS_CNT_CTRL_REG, 0x00003300);

	samples = heap_caps_malloc(PERF_MAX * sizeof(samples[0]), MALLOC_CAP_SPIRAM);
	if (!samples) {
		printf("perf: no memory\n");
		return;
	}
	/* stacks in PSRAM: the internal RAM has none to spare, and neither
	   task touches flash or the SD card */
	if (xTaskCreatePinnedToCoreWithCaps(dump_task, "perfdump", 4096, NULL, 1, &dump_task_h, 0,
					    MALLOC_CAP_SPIRAM) != pdPASS ||
	    xTaskCreatePinnedToCoreWithCaps(setup_task, "perfsetup", 4096, xTaskGetCurrentTaskHandle(),
					    configMAX_PRIORITIES - 2, NULL, 1, MALLOC_CAP_SPIRAM) != pdPASS) {
		printf("perf: no task\n");
		return;
	}
	ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
	printf("perf: ready, %d samples a second\n", 1000000 / PERF_PERIOD_US);
}
#endif
