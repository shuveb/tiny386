/*
 * Audio measurements (AUDIO_DEBUG in the board header): figures of the
 * audio task's timing, and a recording of what the mixer made together
 * with every OPL register write and its time, to be taken off the board
 * (GET /api/debug/audio) and looked at on a computer.
 *
 *   dm audio            the figures since the last time, and the recording's state
 *   dm audio rec <s>    record s seconds (1 to 60)
 */
#ifdef AUDIO_DEBUG
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2s_std.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_attr.h"
#include "audiodbg.h"

#define RATE 44100
#define MAX_OPL 131072

typedef struct { uint32_t us; uint8_t a, v; uint16_t zero; } opl_ev_t;
typedef struct { uint32_t start, mixed, written; } chunk_ev_t;

static struct {
	/* figures, since the last "dm audio" */
	uint32_t chunks, mix_sum, mix_max, write_min, write_max, write_fast;
	uint32_t gap_max, last_start;
	volatile uint32_t sent, ovf;
	uint32_t opl_writes;
	int32_t peak;
	/* recording */
	volatile int rec;               /* 0 idle, 1 recording, 2 done */
	int16_t *pcm;
	opl_ev_t *opl;
	chunk_ev_t *chunk;
	uint32_t pcm_cap, chunk_cap;
	volatile uint32_t n_pcm, n_opl, n_chunk;
	uint32_t opl_lost;
} d;

/* who ran while a buffer took long: run-time counters of every task,
   read before the mixer and after it */
#define MAX_TASKS 40
#define MAX_STALLS 48
static TaskStatus_t tasks[MAX_TASKS];
static int n_tasks;
static uint32_t before[MAX_TASKS];
static struct { uint32_t at, mix, us[3]; uint8_t who[3]; } stalls[MAX_STALLS];
static int n_stalls;

static uint32_t run_time(TaskHandle_t h)
{
	TaskStatus_t st;
	vTaskGetInfo(h, &st, pdFALSE, eRunning);
	return st.ulRunTimeCounter;
}

void audiodbg_begin(void)
{
	for (int i = 0; i < n_tasks; i++)
		before[i] = run_time(tasks[i].xHandle);
}

static void stall(uint32_t at, uint32_t mix)
{
	if (n_stalls >= MAX_STALLS)
		return;
	uint32_t best[3] = { 0, 0, 0 };
	uint8_t who[3] = { 255, 255, 255 };
	for (int i = 0; i < n_tasks; i++) {
		uint32_t dt = run_time(tasks[i].xHandle) - before[i];
		for (int k = 0; k < 3; k++) {
			if (dt > best[k]) {
				for (int j = 2; j > k; j--) {
					best[j] = best[j - 1];
					who[j] = who[j - 1];
				}
				best[k] = dt;
				who[k] = i;
				break;
			}
		}
	}
	stalls[n_stalls].at = at;
	stalls[n_stalls].mix = mix;
	memcpy(stalls[n_stalls].us, best, sizeof(best));
	memcpy(stalls[n_stalls].who, who, sizeof(who));
	n_stalls++;
}

static bool IRAM_ATTR on_sent(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
	d.sent++;
	return false;
}

static bool IRAM_ATTR on_ovf(i2s_chan_handle_t h, i2s_event_data_t *e, void *ctx)
{
	d.ovf++;
	return false;
}

void audiodbg_attach(void *tx_chan)
{
	i2s_event_callbacks_t cb = { .on_sent = on_sent, .on_send_q_ovf = on_ovf };
	esp_err_t err = i2s_channel_register_event_callback(tx_chan, &cb, NULL);
	if (err != ESP_OK)
		printf("audiodbg: no I2S callbacks (%d)\n", err);
}

/* the emulator's task: an OPL register port write */
void audiodbg_opl(int a, int v)
{
	d.opl_writes++;
	if (d.rec != 1)
		return;
	uint32_t n = d.n_opl;
	if (n >= MAX_OPL) {
		d.opl_lost++;
		return;
	}
	d.opl[n] = (opl_ev_t) { (uint32_t) esp_timer_get_time(), a, v, 0 };
	d.n_opl = n + 1;
}

/* the audio task, around one buffer: t0 before the mixer, t1 after it, t2
   after the I2S driver took it.  buf: stereo, before the volume division. */
void audiodbg_chunk(const int16_t *buf, int samples, int64_t t0, int64_t t1, int64_t t2)
{
	uint32_t mix = t1 - t0, wr = t2 - t1;
	if (d.chunks) {
		uint32_t gap = (uint32_t) t0 - d.last_start;
		if (gap > d.gap_max)
			d.gap_max = gap;
	}
	d.last_start = t0;
	if (mix > 10000)
		stall(t0 / 1000, mix);
	d.chunks++;
	d.mix_sum += mix;
	if (mix > d.mix_max)
		d.mix_max = mix;
	if (wr > d.write_max)
		d.write_max = wr;
	if (wr < d.write_min || d.chunks == 1)
		d.write_min = wr;
	if (wr < 300)
		d.write_fast++;         /* the driver had room at once */
	for (int i = 0; i < samples; i += 2) {
		int s = buf[i] < 0 ? -buf[i] : buf[i];
		if (s > d.peak)
			d.peak = s;
	}
	if (d.rec != 1)
		return;
	uint32_t n = d.n_pcm, frames = samples / 2;
	if (n + frames > d.pcm_cap || d.n_chunk >= d.chunk_cap) {
		d.rec = 2;
		return;
	}
	for (uint32_t i = 0; i < frames; i++)
		d.pcm[n + i] = buf[i * 2];
	d.n_pcm = n + frames;
	d.chunk[d.n_chunk] = (chunk_ev_t) { (uint32_t) t0, (uint32_t) t1, (uint32_t) t2 };
	d.n_chunk++;
}

int audiodbg_rec(int seconds)
{
	if (seconds < 1 || seconds > 60 || d.rec == 1)
		return -1;
	d.rec = 0;
	vTaskDelay(pdMS_TO_TICKS(50));          /* a chunk in flight */
	heap_caps_free(d.pcm);
	heap_caps_free(d.opl);
	heap_caps_free(d.chunk);
	d.pcm_cap = seconds * RATE;
	d.chunk_cap = d.pcm_cap / 32 + 16;
	d.pcm = heap_caps_malloc(d.pcm_cap * sizeof(int16_t), MALLOC_CAP_SPIRAM);
	d.opl = heap_caps_malloc(MAX_OPL * sizeof(opl_ev_t), MALLOC_CAP_SPIRAM);
	d.chunk = heap_caps_malloc(d.chunk_cap * sizeof(chunk_ev_t), MALLOC_CAP_SPIRAM);
	if (!d.pcm || !d.opl || !d.chunk) {
		printf("audiodbg: no memory\n");
		return -1;
	}
	d.n_pcm = d.n_opl = d.n_chunk = d.opl_lost = 0;
	/* (a walk of all tasks under the kernel lock: may cost an HDMI frame) */
	n_stalls = 0;
	int n = uxTaskGetSystemState(tasks, MAX_TASKS, NULL);
	audiodbg_begin();
	n_tasks = n;
	d.rec = 1;
	return 0;
}

void audiodbg_print(void)
{
	uint32_t c = d.chunks ? d.chunks : 1;
	printf("audio: %u buffers, mixer %u us mean %u max, write %u to %u us (%u without waiting), "
	       "longest %u us between two, i2s %u sent %u overflows, %u opl writes, peak %d\n",
	       (unsigned) d.chunks, (unsigned) (d.mix_sum / c), (unsigned) d.mix_max,
	       (unsigned) d.write_min, (unsigned) d.write_max, (unsigned) d.write_fast,
	       (unsigned) d.gap_max, (unsigned) d.sent, (unsigned) d.ovf,
	       (unsigned) d.opl_writes, (int) d.peak);
	printf("audio: recording %s, %u samples, %u opl writes (%u lost), %u buffers\n",
	       d.rec == 1 ? "running" : d.rec == 2 ? "done" : "none",
	       (unsigned) d.n_pcm, (unsigned) d.n_opl, (unsigned) d.opl_lost, (unsigned) d.n_chunk);
	for (int i = 0; i < n_stalls; i++) {
		printf("audio: stall at %u ms, %u us:", (unsigned) stalls[i].at, (unsigned) stalls[i].mix);
		for (int k = 0; k < 3; k++)
			if (stalls[i].who[k] != 255 && stalls[i].us[k])
				printf(" %s(core %d, prio %u) %u us", tasks[stalls[i].who[k]].pcTaskName,
				       (int) tasks[stalls[i].who[k]].xCoreID,
				       (unsigned) tasks[stalls[i].who[k]].uxCurrentPriority,
				       (unsigned) stalls[i].us[k]);
		printf("\n");
	}
	n_stalls = 0;
	d.chunks = d.mix_sum = d.mix_max = d.write_max = d.write_fast = d.gap_max = 0;
	d.sent = d.ovf = d.opl_writes = 0;
	d.peak = 0;
}

/* the recording in pieces for the web server: 0 the header, 1 samples, 2
   OPL writes, 3 buffers.  NULL when there is none (or it still runs). */
const void *audiodbg_part(int part, size_t *len)
{
	static uint32_t head[8];
	if (d.rec != 2)
		return NULL;
	switch (part) {
	case 0:
		memcpy(head, "ADBG", 4);
		head[1] = 1;
		head[2] = RATE;
		head[3] = d.n_pcm;
		head[4] = d.n_opl;
		head[5] = d.n_chunk;
		head[6] = d.opl_lost;
		head[7] = 0;
		*len = sizeof(head);
		return head;
	case 1:
		*len = d.n_pcm * sizeof(int16_t);
		return d.pcm;
	case 2:
		*len = d.n_opl * sizeof(opl_ev_t);
		return d.opl;
	case 3:
		*len = d.n_chunk * sizeof(chunk_ev_t);
		return d.chunk;
	}
	return NULL;
}
#endif
