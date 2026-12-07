/*
 * The board's clock (USE_HOSTCLOCK).  The emulated PC has no clock of its
 * own: its CMOS clock gives the board's time whenever it is read (misc.c,
 * cmos_update_time()), and the board has no battery, so its time starts at
 * 1970 with every power-up until something sets it:
 *
 *  - network time (SNTP) once the Ethernet has an address: the server the
 *    DHCP server names, then "ntp" of [esp] in tiny386.ini, pool.ntp.org
 *    when that is not there ("ntp = 0": no network time);
 *  - the web page, which sends the browser's time when it loads
 *    (POST /api/time); taken only while network time has not arrived;
 *  - the time last stored (NVS), so that a start without either has at
 *    least a recent date.
 *
 * The board's clock runs in local time: no time zone is set in the C
 * library, DOS and Windows 9x expect local time in the CMOS clock, and
 * FatFs dates files with it.  Network time is UTC, so the offset is kept
 * here (minutes east of UTC, NVS): the web page sends the browser's with
 * the time, also when network time rules, and "dm time zone" sets it.
 * Nothing here knows of daylight saving: the offset is the last one told.
 */
#ifdef USE_HOSTCLOCK
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "nvs.h"

#include "hostclock.h"

static const char *TAG = "clock";

/* 2026-01-01: a time before it is no time */
#define HC_SANE 1767225600

static SemaphoreHandle_t lock;
static volatile int source = HC_NONE;
static volatile int offset_min;
static char ntp_name[64];
static int sntp_ready, sntp_started;

static void set_clock(time_t t)
{
	struct timeval tv = { .tv_sec = t };
	settimeofday(&tv, NULL);
}

int hostclock_save(void)
{
	nvs_handle_t h;
	esp_err_t err = nvs_open("clock", NVS_READWRITE, &h);
	if (err == ESP_OK) {
		time_t now = time(NULL);
		err = nvs_set_i32(h, "offset", offset_min);
		if (err == ESP_OK && now >= HC_SANE)
			err = nvs_set_i64(h, "last", now);
		if (err == ESP_OK)
			err = nvs_commit(h);
		nvs_close(h);
	}
	if (err != ESP_OK)
		ESP_LOGW(TAG, "not stored: %s", esp_err_to_name(err));
	return err == ESP_OK ? 0 : -1;
}

void hostclock_init(void)
{
	nvs_handle_t h;
	int32_t off = 0;
	int64_t last = 0;
	lock = xSemaphoreCreateMutex();
	if (nvs_open("clock", NVS_READONLY, &h) == ESP_OK) {
		nvs_get_i32(h, "offset", &off);
		nvs_get_i64(h, "last", &last);
		nvs_close(h);
	}
	if (hostclock_offset_ok(off))
		offset_min = off;
	/* (the board's time goes on over a reset that is not a power-up) */
	if (time(NULL) >= HC_SANE) {
		source = HC_STORED;
	} else if (last >= HC_SANE) {
		set_clock((time_t) last);
		source = HC_STORED;
	}
	char text[24];
	hostclock_text(text, sizeof(text));
	ESP_LOGI(TAG, "%s (%s), UTC%+d min", text, hostclock_source_name(), offset_min);
}

/* lwIP's own is weak (IDF, lwip/apps/sntp/sntp.c): network time has arrived,
   UTC.  This is the TCP/IP task with little stack: no log line, no flash. */
void sntp_sync_time(struct timeval *tv)
{
	struct timeval local = *tv;
	xSemaphoreTake(lock, portMAX_DELAY);
	local.tv_sec += offset_min * 60;
	settimeofday(&local, NULL);
	source = HC_SNTP;
	xSemaphoreGive(lock);
	sntp_set_sync_status(SNTP_SYNC_STATUS_COMPLETED);
	hostclock_changed();
}

void hostclock_net_init(const char *server)
{
	if (strcmp(server, "0") == 0) {
		ESP_LOGI(TAG, "no network time (ntp = 0)");
		return;
	}
	strlcpy(ntp_name, server[0] ? server : "pool.ntp.org", sizeof(ntp_name));
	/* server 0 is the one DHCP names, when it names one */
	esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(1, ESP_SNTP_SERVER_LIST(ntp_name));
	config.start = false;
	config.wait_for_sync = false;
	config.server_from_dhcp = true;
	config.renew_servers_after_new_IP = true;
	config.index_of_first_server = 1;
	config.ip_event_to_renew = IP_EVENT_ETH_GOT_IP;
	esp_err_t err = esp_netif_sntp_init(&config);
	if (err != ESP_OK) {
		ESP_LOGW(TAG, "network time did not start: %s", esp_err_to_name(err));
		return;
	}
	sntp_ready = 1;
}

void hostclock_net_up(void)
{
	if (!sntp_ready)
		return;
	if (!sntp_started) {
		sntp_started = esp_netif_sntp_start() == ESP_OK;
		ESP_LOGI(TAG, "asking %s for the time", ntp_name);
	} else {
		/* an address again: ask now, not at the next hour */
		sntp_restart();
	}
}

int hostclock_offset_ok(int minutes)
{
	return minutes >= -12 * 60 && minutes <= 14 * 60;
}

int hostclock_set(time_t local, int has_offset, int minutes, int force)
{
	if (has_offset && !hostclock_offset_ok(minutes))
		return -1;
	if (local && local < HC_SANE)
		return -1;
	xSemaphoreTake(lock, portMAX_DELAY);
	int moved = has_offset ? minutes - offset_min : 0;
	if (has_offset)
		offset_min = minutes;
	if (local && (force || source != HC_SNTP)) {
		set_clock(local);
		source = HC_BROWSER;
	} else if (moved && source == HC_SNTP) {
		/* network time stays: the same moment in the other zone */
		struct timeval tv;
		gettimeofday(&tv, NULL);
		tv.tv_sec += moved * 60;
		settimeofday(&tv, NULL);
	}
	xSemaphoreGive(lock);
	return hostclock_save();
}

int hostclock_source(void)
{
	return source;
}

const char *hostclock_source_name(void)
{
	static const char *const names[] = { "none", "stored", "browser", "sntp" };
	return names[source];
}

int hostclock_offset(void)
{
	return offset_min;
}

void hostclock_text(char *out, size_t size)
{
	time_t now = time(NULL);
	struct tm tm;
	gmtime_r(&now, &tm);   /* (the clock is local time already) */
	strftime(out, size, "%Y-%m-%dT%H:%M:%S", &tm);
}

int hostclock_parse(const char *text, time_t *out)
{
	struct tm tm = { 0 };
	if (sscanf(text, "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
		   &tm.tm_min, &tm.tm_sec) < 5)
		return -1;
	tm.tm_year -= 1900;
	tm.tm_mon -= 1;
	*out = mktime(&tm);
	return *out >= HC_SANE ? 0 : -1;
}
#endif /* USE_HOSTCLOCK */
