// Periodic FreeRTOS-level resource log: CPU time per task, idle time per core,
// stack headroom and heap usage.  Enabled by SYSMON_PERIOD_MS in the board
// header; needs CONFIG_FREERTOS_USE_TRACE_FACILITY, GENERATE_RUN_TIME_STATS and
// VTASKLIST_INCLUDE_COREID.
//
// CPU figures are percent of one core over the last period.  Time spent in
// interrupt handlers is charged to whichever task was interrupted.  Hardware
// that works without the CPU (the DSI controller reading the HDMI frame buffer
// by DMA) does not show up here at all.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "freertos/freertos_debug.h"
#include "esp_heap_caps.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(SYSMON_PERIOD_MS) && configGENERATE_RUN_TIME_STATS && configUSE_TRACE_FACILITY

#define SYSMON_MAX_TASKS 40

static struct {
	UBaseType_t num;
	configRUN_TIME_COUNTER_TYPE runtime;
} prev[SYSMON_MAX_TASKS];
static int nprev;

static int by_runtime(const void *a, const void *b)
{
	const TaskStatus_t *x = a, *y = b;
	// ulRunTimeCounter holds this period's delta at this point
	return (y->ulRunTimeCounter > x->ulRunTimeCounter) -
		(y->ulRunTimeCounter < x->ulRunTimeCounter);
}

/*
 * What uxTaskGetSystemState() gives, without its lock.  On two cores that
 * call keeps interrupts off while it reads every task's stack for the
 * high-water mark; with stacks in RTC RAM, which is slow, that took several
 * milliseconds, the HDMI driver's frame interrupt came late and the screen
 * flashed blue.  Here only the scheduler of this core is held, and the
 * stacks are read with interrupts on.  A task that changes list on the other
 * core meanwhile can be missed in one report.
 */
static int sysmon_snapshot(TaskStatus_t *st, int max, configRUN_TIME_COUNTER_TYPE *total)
{
	TaskIterator_t it = { 0 };
	int n = 0;

	vTaskSuspendAll();
	while (n < max && xTaskGetNext(&it) != -1) {
		if (!it.pxTaskHandle)
			continue;
		vTaskGetInfo(it.pxTaskHandle, &st[n], pdFALSE, eInvalid);
		/* a task woken while the scheduler is held is in two lists */
		int i;
		for (i = 0; i < n && st[i].xHandle != st[n].xHandle; i++)
			;
		if (i < n)
			continue;
		st[n].usStackHighWaterMark = uxTaskGetStackHighWaterMark(it.pxTaskHandle);
		n++;
	}
	*total = portGET_RUN_TIME_COUNTER_VALUE();
	xTaskResumeAll();
	return n;
}

static void sysmon_task(void *arg)
{
	static TaskStatus_t st[SYSMON_MAX_TASKS];
	static char line[160];
	configRUN_TIME_COUNTER_TYPE total, prev_total = 0;

	for (;;) {
		vTaskDelay(pdMS_TO_TICKS(SYSMON_PERIOD_MS));
		int n = sysmon_snapshot(st, SYSMON_MAX_TASKS, &total);
		configRUN_TIME_COUNTER_TYPE dt = total - prev_total;
		prev_total = total;
		if (n == 0 || dt == 0)
			continue;

		// replace each task's total run time with the delta for this period
		static typeof(prev) cur;
		for (int i = 0; i < n; i++) {
			configRUN_TIME_COUNTER_TYPE old = 0;
			for (int j = 0; j < nprev; j++) {
				if (prev[j].num == st[i].xTaskNumber) {
					old = prev[j].runtime;
					break;
				}
			}
			cur[i].num = st[i].xTaskNumber;
			cur[i].runtime = st[i].ulRunTimeCounter;
			st[i].ulRunTimeCounter -= old;
		}
		memcpy(prev, cur, sizeof(prev));
		nprev = n;

		// The kernel adds to a task's counter only when the task is switched
		// out (vTaskSwitchContext), so one that never yields, like the
		// emulator, shows no time at all.  Credit the time nothing else on
		// a core accounts for to the highest-priority runnable task pinned
		// there, which is the one the scheduler keeps running.  (A task on
		// another core is reported as eReady, not eRunning.)
		for (int core = 0; core < portNUM_PROCESSORS; core++) {
			configRUN_TIME_COUNTER_TYPE used = 0;
			int top = -1;
			for (int i = 0; i < n; i++) {
				if (st[i].xCoreID != core)
					continue;
				used += st[i].ulRunTimeCounter;
				if (st[i].eCurrentState != eRunning && st[i].eCurrentState != eReady)
					continue;
				if (top < 0 || st[i].uxCurrentPriority > st[top].uxCurrentPriority)
					top = i;
			}
			if (top >= 0 && used < dt && dt - used > dt / 100)
				st[top].ulRunTimeCounter += dt - used;
		}
		qsort(st, n, sizeof(st[0]), by_runtime);

		fprintf(stderr, "sysmon: %u ms, heap internal %u free (min %u), psram %u free (min %u, largest %u)\n",
			(unsigned) (dt / 1000),
			(unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
			(unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
			(unsigned) heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
			(unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM),
			(unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
		/* what drivers can use for DMA (USB endpoints, Ethernet buffers):
		   a part of the internal RAM, and the first to run out */
		fprintf(stderr, "sysmon:   internal for DMA %u free (largest %u)\n",
			(unsigned) heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
			(unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
#ifdef USE_LCD_HDMI_LT8912B
		{
			// totals kept by lcd_hdmi_lt8912b.c
			extern uint32_t hdmi_stat_slices, hdmi_stat_us, hdmi_stat_step_us;
			static uint32_t n0, u0, r0;
			uint32_t ns = hdmi_stat_slices, u = hdmi_stat_us, r = hdmi_stat_step_us;
#ifdef REDRAW_DIRECT
			extern uint32_t hdmi_stat_lines, hdmi_stat_sync_us, hdmi_stat_pixels;
			static uint32_t hl0, hs0, hp0;
			uint32_t hl = hdmi_stat_lines, hs = hdmi_stat_sync_us, hp = hdmi_stat_pixels;
			fprintf(stderr, "sysmon:   video %u calls, %u lines, %u thousand pixels converted, %u ms in vga step (%u in the HDMI driver, %u of it cache flush)\n",
				(unsigned) (ns - n0), (unsigned) (hl - hl0), (unsigned) ((hp - hp0) / 1000),
				(unsigned) ((r - r0) / 1000), (unsigned) ((u - u0) / 1000),
				(unsigned) ((hs - hs0) / 1000));
			hl0 = hl; hs0 = hs; hp0 = hp;
#else
			extern uint32_t hdmi_stat_drawn;
			static uint32_t d0;
			uint32_t d = hdmi_stat_drawn;
			fprintf(stderr, "sysmon:   video %u slices pushed, %u converted, %u ms in vga step (%u in lcd_draw)\n",
				(unsigned) (ns - n0), (unsigned) (d - d0),
				(unsigned) ((r - r0) / 1000), (unsigned) ((u - u0) / 1000));
			d0 = d;
#endif
			n0 = ns; u0 = u; r0 = r;
		}
		{
			// lcd_hdmi_lt8912b.c: frames sent to the HDMI bridge (60 a
			// second), the time between two (16.7 ms), and the ones
			// that came late: each of those is a blue flash
			extern uint32_t hdmi_stat_frames, hdmi_stat_gap_max, hdmi_stat_gap_min;
			extern volatile uint32_t hdmi_late_at[8], hdmi_late_gap[8], hdmi_late_n;
			static uint32_t f0, late0;
			uint32_t f = hdmi_stat_frames, late = hdmi_late_n;
			fprintf(stderr, "sysmon:   hdmi %u frames sent, %u to %u us apart, %u late (%u since start)\n",
				(unsigned) (f - f0), (unsigned) hdmi_stat_gap_min,
				(unsigned) hdmi_stat_gap_max, (unsigned) (late - late0), (unsigned) late);
			if (late - late0 > 8)
				late0 = late - 8;
			for (; late0 != late; late0++)
				fprintf(stderr, "sysmon:   hdmi late frame at %u ms: %u us after the one before\n",
					(unsigned) hdmi_late_at[late0 & 7], (unsigned) hdmi_late_gap[late0 & 7]);
			f0 = f;
			hdmi_stat_gap_max = 0; hdmi_stat_gap_min = ~0u;
		}
#ifdef VGA_LINE_TRACK
		{
			// totals kept by vga.c, graphics modes only
			extern uint32_t vga_stat_frames, vga_stat_whole, vga_stat_lines;
			static uint32_t f0, w0, l0;
			uint32_t f = vga_stat_frames, w = vga_stat_whole, l = vga_stat_lines;
			fprintf(stderr, "sysmon:   graphics %u pictures looked at, %u drawn whole, %u lines drawn\n",
				(unsigned) (f - f0), (unsigned) (w - w0), (unsigned) (l - l0));
			f0 = f; w0 = w; l0 = l;
		}
#endif
#endif
#ifdef JIT_MON
		{
			// kept by ../../fast/fast_jit.h; the first three are for the period, the rest totals
			extern unsigned long jit_m_calls, jit_m_steps, jit_m_ids, jit_m_us, jit_n_compiled, jit_n_refused, jit_n_failed,
				jit_n_dropped, jit_n_full, jit_code_bytes;
			static unsigned long c0, s0, i0, u0;
			const unsigned long c = jit_m_calls, s = jit_m_steps, i = jit_m_ids, u = jit_m_us;
			fprintf(stderr, "sysmon:   jit %lu runs, %lu instructions in them, %lu id changes, %lu ms compiling; blocks: %lu compiled, %lu refused, %lu failed, %lu dropped, %lu times full, %lu KB of code\n",
				c - c0, s - s0, i - i0, (u - u0) / 1000, jit_n_compiled, jit_n_refused, jit_n_failed, jit_n_dropped, jit_n_full,
				jit_code_bytes >> 10);
			c0 = c; s0 = s; i0 = i; u0 = u;
		}
#endif
		for (int i = 0; i < n; i++) {
			// percent of one core, in tenths
			unsigned p = (unsigned) ((uint64_t) st[i].ulRunTimeCounter * 1000 / dt);
			if (p == 0 && strncmp(st[i].pcTaskName, "IDLE", 4) != 0)
				continue;
			int core = st[i].xCoreID;
			snprintf(line, sizeof(line), "sysmon:   %-16s core %c prio %2u cpu %3u.%u%% stack free %u\n",
				 st[i].pcTaskName,
				 core == tskNO_AFFINITY ? '*' : '0' + core,
				 (unsigned) st[i].uxCurrentPriority,
				 p / 10, p % 10,
				 (unsigned) st[i].usStackHighWaterMark);
			fputs(line, stderr);
		}
	}
}

void sysmon_start(void)
{
#ifdef SLOW_TASK_STACK_CAPS
	xTaskCreatePinnedToCoreWithCaps(sysmon_task, "sysmon", 3072, NULL, 1, NULL, 0,
					SLOW_TASK_STACK_CAPS);
#else
	xTaskCreatePinnedToCore(sysmon_task, "sysmon", 4096, NULL, 1, NULL, 0);
#endif
}

#else

void sysmon_start(void)
{
}

#endif
