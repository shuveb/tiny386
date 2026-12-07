/*
 * Web server of the disk manager and the settings: the API in esp/web/API.md and the web UI
 * (esp/web/, built into www/ and embedded here gzip-compressed).
 *
 * One request is served at a time (esp_http_server's own task), so the
 * buffers below are shared.  File data is streamed in IO_BUF pieces; JSON
 * is small and written by hand.  No login: the server is for a home LAN.
 */
#if defined(USE_ETH) && defined(USE_DISKMGR)
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdarg.h>
#include <ctype.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <sys/time.h>
#include <sys/stat.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "ff.h"

#include "diskmgr.h"
#include "imgio.h"
#include "settings.h"
#include "hostclock.h"
#ifdef AUDIO_DEBUG
#include "audiodbg.h"
#endif

#define IO_BUF   (32 * 1024)
#define JSON_BUF (64 * 1024)
#define FS_PATH_MAX 200

static const char *TAG = "web";

static char *io_buf;
static char *json;
static size_t json_len;
static dm_image_t *images;
static dm_folder_t *folders;

#ifdef WEB_UI_EMBEDDED
extern const uint8_t index_html_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_gz_end");
extern const uint8_t app_js_start[] asm("_binary_app_js_gz_start");
extern const uint8_t app_js_end[] asm("_binary_app_js_gz_end");
extern const uint8_t app_css_start[] asm("_binary_app_css_gz_start");
extern const uint8_t app_css_end[] asm("_binary_app_css_gz_end");
#endif

/* ---- small helpers ---- */

/* code: NULL, or a word a program can tell the error by ("exists") */
static esp_err_t send_error_code(httpd_req_t *req, int status, const char *msg, const char *code)
{
	const char *line =
		status == 400 ? "400 Bad Request" :
		status == 404 ? "404 Not Found" :
		status == 409 ? "409 Conflict" :
		status == 413 ? "413 Content Too Large" :
		status == 507 ? "507 Insufficient Storage" : "500 Internal Server Error";
	char body[280];
	/* An upload is read to its end first: a browser that is still sending
	   reports a broken connection instead of showing the answer. */
	if (req->method == HTTP_PUT && io_buf)
		while (httpd_req_recv(req, io_buf, IO_BUF) > 0)
			;
	if (code)
		snprintf(body, sizeof(body), "{\"error\":\"%s\",\"code\":\"%s\"}", msg, code);
	else
		snprintf(body, sizeof(body), "{\"error\":\"%s\"}", msg);
	httpd_resp_set_status(req, line);
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	return httpd_resp_sendstr(req, body);
}

static esp_err_t send_error(httpd_req_t *req, int status, const char *msg)
{
	return send_error_code(req, status, msg, NULL);
}

static esp_err_t send_dm_error(httpd_req_t *req, int err)
{
	int status = 500;
	switch (err) {
	case DM_ERR_INUSE: case DM_ERR_BUSY: case DM_ERR_EXISTS: case DM_ERR_SDREADABLE:
	case DM_ERR_NOTEMPTY: case DM_ERR_FOREIGN:
		status = 409;
		break;
	case DM_ERR_NOTFOUND: case DM_ERR_NOFOLDER: status = 404; break;
	case DM_ERR_KIND: case DM_ERR_FIXED: case DM_ERR_NAME: case DM_ERR_ARG: case DM_ERR_NOFS:
	case DM_ERR_NOSD: case DM_ERR_READONLY: case DM_ERR_FOLDERNAME:
	case DM_ERR_DEPTH: case DM_ERR_CROSS: case DM_ERR_FOLDERS: status = 400; break;
	case DM_ERR_TOOBIG: case DM_ERR_FAT32CARD: status = 413; break;
	case DM_ERR_NOSPACE: status = 507; break;
	}
	/* (409 is also "in a drive" and "busy": a page that offers to replace
	   an image must know which) */
	return send_error_code(req, status, diskmgr_strerror(err),
			       err == DM_ERR_EXISTS ? "exists" : NULL);
}

static esp_err_t send_ok(httpd_req_t *req)
{
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static void jreset(void)
{
	json_len = 0;
	json[0] = 0;
}

static void jprintf(const char *fmt, ...)
{
	va_list ap;
	if (json_len >= JSON_BUF - 1)
		return;
	va_start(ap, fmt);
	int n = vsnprintf(json + json_len, JSON_BUF - json_len, fmt, ap);
	va_end(ap);
	if (n > 0)
		json_len += (size_t) n < JSON_BUF - json_len ? (size_t) n : JSON_BUF - json_len - 1;
}

/* a JSON string; bytes that are not plain ASCII become '?' (names are 8.3) */
static void jstr(const char *s)
{
	jprintf("\"");
	for (; *s; s++) {
		unsigned char c = *s;
		if (c == '"' || c == '\\')
			jprintf("\\%c", c);
		else if (c < 0x20 || c >= 0x7f)
			jprintf("?");
		else
			jprintf("%c", c);
	}
	jprintf("\"");
}

static esp_err_t jsend(httpd_req_t *req)
{
	httpd_resp_set_type(req, "application/json");
	httpd_resp_set_hdr(req, "Cache-Control", "no-store");
	return httpd_resp_send(req, json, json_len);
}

static void url_decode(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s == '%' && isxdigit((unsigned char) s[1]) && isxdigit((unsigned char) s[2])) {
			char h[3] = { s[1], s[2], 0 };
			*o++ = (char) strtol(h, NULL, 16);
			s += 2;
		} else if (*s == '+') {
			*o++ = ' ';
		} else {
			*o++ = *s;
		}
	}
	*o = 0;
}

/* what follows prefix in the request's path (no query), decoded */
static int uri_tail(httpd_req_t *req, const char *prefix, char *out, size_t size)
{
	const char *p = req->uri + strlen(prefix);
	size_t n = strcspn(p, "?");
	if (n == 0 || n >= size)
		return -1;
	memcpy(out, p, n);
	out[n] = 0;
	url_decode(out);
	return 0;
}

static int query_get(httpd_req_t *req, const char *key, char *out, size_t size)
{
	static char q[720];     /* (two paths inside an image, URL-encoded) */
	out[0] = 0;
	if (httpd_req_get_url_query_str(req, q, sizeof(q)) != ESP_OK ||
	    httpd_query_key_value(q, key, out, size) != ESP_OK)
		return -1;
	url_decode(out);
	return 0;
}

/* a small JSON body into buf */
static int read_body(httpd_req_t *req, char *buf, size_t size)
{
	size_t len = req->content_len, got = 0;
	int timeouts = 0;
	if (len >= size)
		return -1;
	while (got < len) {
		int n = httpd_req_recv(req, buf + got, len - got);
		/* (a client that stops sending must not hold the only server task) */
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3)
			continue;
		if (n <= 0)
			return -1;
		got += n;
	}
	buf[got] = 0;
	return 0;
}

/* "key": "value" | null | number, in a flat JSON object.
   1: a string in out; 2: null; 3: a whole number in out; 0: no such key;
   -1: the key is there with something else (true, 1.5, 1e3, a list) */
static int json_get(const char *body, const char *key, char *out, size_t size)
{
	char pat[40];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	const char *p = strstr(body, pat);
	if (!p)
		return 0;
	p += strlen(pat);
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	if (*p++ != ':')
		return 0;
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	if (strncmp(p, "null", 4) == 0)
		return 2;
	size_t n = 0;
	if (*p == '"') {
		for (p++; *p && *p != '"'; p++) {
			if (*p == '\\' && p[1])
				p++;
			if (n + 1 < size)
				out[n++] = *p;
		}
		out[n] = 0;
		return *p == '"' ? 1 : 0;
	}
	while ((isdigit((unsigned char) *p) || *p == '-') && n + 1 < size)
		out[n++] = *p++;
	out[n] = 0;
	/* a whole number ends at a comma, the brace or white space */
	return n && (*p == ',' || *p == '}' || *p == 0 || isspace((unsigned char) *p)) ? 3 : -1;
}

/* ---- state ---- */

static const char *const kind_names[] = { "floppy", "hd", "cd" };   /* DM_FLOPPY, ... */

static esp_err_t state_get(httpd_req_t *req)
{
	char path[DM_PATH_MAX], id[DM_ID_MAX], ip[16];
	int nfolders = 0;
	uint64_t total = 0, free_bytes = 0;
	dm_job_t job;

	jreset();
	jprintf("{\"drives\":{");
	for (int i = 0; i < DM_NDRIVES; i++) {
		diskmgr_drive_path(i, path);
		jprintf("%s\"%c\":{\"image\":", i ? "," : "", 'a' + i);
		if (path[0] && diskmgr_path_to_id(path, id) == DM_OK)
			jstr(id);
		else
			jprintf("null");
		jprintf(",\"path\":");
		if (path[0])
			jstr(path);
		else
			jprintf("null");
		jprintf(",\"fixed\":%s,\"kind\":\"%s\"}", diskmgr_drive_fixed(i) ? "true" : "false",
			kind_names[diskmgr_drive_kind(i)]);
	}
	jprintf("},\"images\":[");
	int cut = 0;
	int n = diskmgr_list(images, DM_MAX_IMAGES, folders, &nfolders, &cut);
	for (int i = 0; i < n; i++) {
		dm_image_t *im = &images[i];
		jprintf("%s{\"id\":", i ? "," : "");
		jstr(im->id);
		jprintf(",\"name\":");
		jstr(im->name);
		/* the folder it is in: its id without the name */
		strlcpy(id, im->id, sizeof(id));
		*strrchr(id, '/') = 0;
		jprintf(",\"folder\":");
		jstr(id);
		jprintf(",\"dir\":\"%.*s\",\"kind\":\"%s\",\"size\":%lld,\"builtin\":%s,",
			(int) strcspn(im->id, "/"), im->id,
			kind_names[im->kind], (long long) im->size,
			im->builtin ? "true" : "false");
		if (im->in_use)
			jprintf("\"in_use\":\"%c\",", im->in_use);
		else
			jprintf("\"in_use\":null,");
		jprintf("\"busy\":%s}", im->busy ? "true" : "false");
	}
	jprintf("],\"folders\":[");
	for (int i = 0; i < nfolders; i++) {
		jprintf(i ? "," : "");
		jstr(folders[i].id);
	}
	jprintf("],\"folder_depth\":%d,\"truncated\":%s", DM_MAX_DEPTH, cut ? "true" : "false");
	int sd = diskmgr_sd_present();
	const char *sd_error = diskmgr_sd_error();
	if (sd && diskmgr_sd_space(&total, &free_bytes) != 0 && !sd_error[0])
		sd_error = "The SD card's free space could not be read";
	static const char *const sd_states[] = { "none", "ok", "unreadable", "formatting" };
	jprintf(",\"sd\":{\"present\":%s,\"state\":\"%s\",\"error\":", sd ? "true" : "false",
		sd_states[diskmgr_sd_state()]);
	if (sd_error[0])
		jstr(sd_error);
	else
		jprintf("null");
	static const char *const fs_names[] = { "null", "\"fat16\"", "\"fat32\"", "\"exfat\"" };
	jprintf(",\"fs\":%s,\"max_image\":%lld,\"total\":%llu,\"free\":%llu},\"hd_sizes_mb\":[",
		fs_names[diskmgr_sd_fs()], (long long) diskmgr_max_image(),
		(unsigned long long) total, (unsigned long long) free_bytes);
	for (int i = 0; diskmgr_hd_sizes_mb[i]; i++)
		jprintf("%s%d", i ? "," : "", diskmgr_hd_sizes_mb[i]);
	jprintf("],");
	diskmgr_job(&job);
	if (job.active || job.finished) {
		jprintf("\"job\":{\"kind\":\"create\",\"name\":");
		jstr(job.name);
		jprintf(",\"done\":%lld,\"total\":%lld,\"error\":", (long long) job.done,
			(long long) job.total);
		if (job.error[0])
			jstr(job.error);
		else
			jprintf("null");
		jprintf(",\"finished\":%s},", job.finished ? "true" : "false");
	} else {
		jprintf("\"job\":null,");
	}
	eth_get_ip(ip);
	jprintf("\"net\":{\"ip\":\"%s\",\"hostname\":", ip);
	jstr(eth_hostname());
#ifdef USE_HOSTCLOCK
	hostclock_text(path, 24);
	jprintf("},\"clock\":{\"local\":\"%s\",\"source\":\"%s\",\"utc_offset\":%d", path,
		hostclock_source_name(), hostclock_offset());
#endif
	jprintf("},\"paused\":%s}", overlay_is_open() ? "true" : "false");
	return jsend(req);
}

/* ---- drives ---- */

static esp_err_t drive_put(httpd_req_t *req)
{
	char body[256], id[DM_ID_MAX], path[DM_PATH_MAX];
	const char *p = req->uri + strlen("/api/drive/");
	int drive = tolower((unsigned char) p[0]) - 'a';
	if (drive < 0 || drive >= DM_NDRIVES || (p[1] && p[1] != '?'))
		return send_error(req, 404, "No such drive");
	if (read_body(req, body, sizeof(body)) != 0)
		return send_error(req, 400, "Bad request");
	int t = json_get(body, "image", id, sizeof(id));
	int err;
	if (t == 2) {
		err = diskmgr_set(drive, NULL);
	} else if (t == 1) {
		err = diskmgr_id_to_path(id, path);
		if (!err)
			err = diskmgr_set(drive, path);
	} else {
		return send_error(req, 400, "Bad request");
	}
	return err ? send_dm_error(req, err) : send_ok(req);
}

static esp_err_t reset_post(httpd_req_t *req)
{
	int err = diskmgr_reset();
	return err ? send_dm_error(req, err) : send_ok(req);
}

static esp_err_t defaults_post(httpd_req_t *req)
{
	int err = diskmgr_defaults();
	return err ? send_dm_error(req, err) : send_ok(req);
}

#ifdef USE_HOSTCLOCK
/* {"local": "2026-12-07T07:15:00", "utc_offset": 330}: the browser's time and
   zone, either or both (hostclock.c: the time is not taken once network time
   has arrived, the offset always is) */
static esp_err_t time_post(httpd_req_t *req)
{
	char body[128], v[32];
	time_t local = 0;
	int has_offset = 0, minutes = 0;
	if (read_body(req, body, sizeof(body)) != 0)
		return send_error(req, 400, "Bad request");
	int kl = json_get(body, "local", v, sizeof(v));
	if (kl && (kl != 1 || hostclock_parse(v, &local) != 0))
		return send_error(req, 400, "Bad time");
	int ko = json_get(body, "utc_offset", v, sizeof(v));
	if (ko) {
		minutes = atoi(v);
		if (ko != 3 || !hostclock_offset_ok(minutes))
			return send_error(req, 400, "utc_offset is minutes east of UTC, -720 to 840");
		has_offset = 1;
	}
	if (!kl && !ko)
		return send_error(req, 400, "Bad request");
	if (hostclock_set(local, has_offset, minutes, 0) != 0)
		return send_error(req, 500, "The clock is set, but the board could not store it");
	return send_ok(req);
}

static esp_timer_handle_t clock_timer;
static httpd_handle_t web_server;

static void clock_work(void *arg)
{
	char text[24];
	(void) arg;
	hostclock_text(text, sizeof(text));
	ESP_LOGI(TAG, "network time: %s (UTC%+d min)", text, hostclock_offset());
	hostclock_save();
}

static void clock_timer_cb(void *arg)
{
	(void) arg;
	httpd_queue_work(web_server, clock_work, NULL);
}

void hostclock_changed(void)
{
	/* (the TCP/IP task cannot queue the work itself: that is a socket call) */
	if (clock_timer)
		esp_timer_start_once(clock_timer, 500000);
}
#else
static esp_err_t time_post(httpd_req_t *req)
{
	char body[128], v[32];
	struct tm tm = { 0 };
	if (read_body(req, body, sizeof(body)) != 0 || json_get(body, "local", v, sizeof(v)) != 1 ||
	    sscanf(v, "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour,
		   &tm.tm_min, &tm.tm_sec) < 5)
		return send_error(req, 400, "Bad request");
	tm.tm_year -= 1900;
	tm.tm_mon -= 1;
	/* the board's clock runs in "local time": no time zone is set */
	struct timeval tv = { .tv_sec = mktime(&tm) };
	settimeofday(&tv, NULL);
	return send_ok(req);
}
#endif

/* ---- settings ---- */

static esp_err_t settings_send(httpd_req_t *req)
{
	char text[64];
	jreset();
	jprintf("{\"settings\":[");
	for (int i = 0; i < SET_COUNT; i++) {
		const setting_info_t *in = settings_info(i);
		int v = settings_get(i);
		jprintf("%s{\"key\":\"%s\",\"label\":", i ? "," : "", in->key);
		jstr(in->label);
		/* the help is in lines for the on-screen menu: one paragraph here */
		jprintf(",\"help\":\"");
		for (const char *p = in->help; *p; p++)
			jprintf("%c", *p == '\n' ? ' ' : *p);
		jprintf("\"");
		if (in->values) {
			jprintf(",\"type\":\"choice\",\"value\":\"%s\",\"default\":\"%s\",\"choices\":[",
				in->values[v], in->values[in->def]);
			for (int k = 0; in->values[k]; k++) {
				jprintf("%s{\"value\":\"%s\",\"label\":", k ? "," : "", in->values[k]);
				jstr(in->names[k]);
				jprintf("}");
			}
			jprintf("]}");
		} else {
			jprintf(",\"type\":\"number\",\"value\":%d,\"default\":%d,\"min\":%d,"
				"\"max\":%d,\"step\":%d,\"unit\":", v, in->def, in->min, in->max, in->step);
			jstr(in->unit);
			jprintf(",\"zero\":");
			if (in->zero)
				jstr(in->zero);
			else
				jprintf("null");
			jprintf("}");
		}
	}
#ifdef USE_LCD_HDMI_LT8912B
	lcd_view_describe(text, sizeof(text));
#else
	text[0] = 0;
#endif
	jprintf("],\"picture\":");
	jstr(text);
	jprintf("}");
	return jsend(req);
}

#ifdef AUDIO_DEBUG
/* the recording made with "dm audio rec": audiodbg.c */
static esp_err_t audio_debug_get(httpd_req_t *req)
{
	size_t len;
	if (!audiodbg_part(0, &len))
		return send_error(req, 409, "No recording");
	httpd_resp_set_type(req, "application/octet-stream");
	for (int part = 0; part < 4; part++) {
		const char *p = audiodbg_part(part, &len);
		while (p && len) {
			size_t n = len > 8192 ? 8192 : len;
			if (httpd_resp_send_chunk(req, p, n) != ESP_OK)
				return ESP_FAIL;
			p += n;
			len -= n;
		}
	}
	return httpd_resp_send_chunk(req, NULL, 0);
}
#endif

static esp_err_t settings_get_h(httpd_req_t *req)
{
	return settings_send(req);
}

/* {"scale": "4:3", "volume": 60}: any of the settings; all of them are
   looked at before one is changed */
static esp_err_t settings_post(httpd_req_t *req)
{
	char body[256], v[32], msg[80];
	int value[SET_COUNT], given[SET_COUNT], n = 0;
	if (read_body(req, body, sizeof(body)) != 0)
		return send_error(req, 400, "Bad request");
	for (int i = 0; i < SET_COUNT; i++) {
		const setting_info_t *in = settings_info(i);
		int t = json_get(body, in->key, v, sizeof(v));
		given[i] = t != 0;
		if (!t)
			continue;
		/* a named value comes as a string, a number as a number */
		if (t != (in->values ? 1 : 3) || settings_parse(i, v, &value[i]) != SET_OK) {
			snprintf(msg, sizeof(msg), "Not a value for %s", in->key);
			return send_error(req, 400, msg);
		}
		n++;
	}
	if (!n)
		return send_error(req, 400, "No setting in the request");
	/* (the values are good: what can still go wrong is the sound chip) */
	int err = SET_OK;
	for (int i = 0; i < SET_COUNT; i++) {
		if (given[i]) {
			int e = settings_set(i, value[i]);
			if (!err)
				err = e;
		}
	}
	int saved = settings_save();
	if (err || saved)
		return send_error(req, 500, settings_strerror(err ? err : saved));
	return settings_send(req);
}

static esp_err_t settings_defaults_post(httpd_req_t *req)
{
	int err = settings_defaults();
	if (err)
		return send_error(req, 500, settings_strerror(err));
	return settings_send(req);
}

/* Erases the card: the body has to say so, so that a stray POST does nothing.
   "fs": "exfat" (also when it is left out) or "fat32". */
static esp_err_t sd_format_post(httpd_req_t *req)
{
	char body[96], v[16];
	int fs = DM_FS_EXFAT;
	if (read_body(req, body, sizeof(body)) != 0 ||
	    json_get(body, "confirm", v, sizeof(v)) != 1 || strcmp(v, "erase") != 0)
		return send_error(req, 400, "Bad request");
	int t = json_get(body, "fs", v, sizeof(v));
	if (t == 1 && strcmp(v, "fat32") == 0)
		fs = DM_FS_FAT32;
	else if (t != 0 && !(t == 1 && strcmp(v, "exfat") == 0))
		return send_error(req, 400, "The file system is exfat or fat32");
	int err = diskmgr_sd_format(fs);
	if (err)
		return send_dm_error(req, err);
	httpd_resp_set_status(req, "202 Accepted");
	return send_ok(req);
}

/* ---- images ---- */

static esp_err_t images_post(httpd_req_t *req)
{
	char body[256], name[DM_NAME_MAX], num[16], kind[16], folder[DM_ID_MAX];
	if (read_body(req, body, sizeof(body)) != 0 ||
	    json_get(body, "name", name, sizeof(name)) != 1 ||
	    json_get(body, "size_mb", num, sizeof(num)) != 3 ||
	    json_get(body, "kind", kind, sizeof(kind)) != 1 ||
	    (strcmp(kind, "empty") != 0 && strcmp(kind, "freedos") != 0))
		return send_error(req, 400, "Bad request");
	if (!diskmgr_hd_size_ok(atoi(num)))
		return send_error(req, 400, "Not one of the sizes on offer");
	/* "folder": "hdd/DOS"; left out: "hdd" */
	int t = json_get(body, "folder", folder, sizeof(folder));
	if (t != 0 && t != 1)
		return send_error(req, 400, "Bad request");
	int err = diskmgr_create_hd(t ? folder : NULL, name, atoi(num), strcmp(kind, "freedos") == 0);
	if (err)
		return send_dm_error(req, err);
	httpd_resp_set_status(req, "202 Accepted");
	return send_ok(req);
}

/* the path of the image the request's URL names (DM_OK, or why not) */
static int image_arg(httpd_req_t *req, const char *prefix, char *path)
{
	char id[DM_ID_MAX];
	if (uri_tail(req, prefix, id, sizeof(id)) != 0)
		return DM_ERR_ARG;
	return diskmgr_id_to_path(id, path);
}

/* ---- folders on the card ---- */

static esp_err_t folders_post(httpd_req_t *req)
{
	char body[160], id[DM_ID_MAX];
	if (read_body(req, body, sizeof(body)) != 0 || json_get(body, "path", id, sizeof(id)) != 1)
		return send_error(req, 400, "Bad request");
	int err = diskmgr_mkdir(id);
	return err ? send_dm_error(req, err) : send_ok(req);
}

static esp_err_t folder_delete(httpd_req_t *req)
{
	char id[DM_ID_MAX], v[8];
	if (uri_tail(req, "/api/folders/", id, sizeof(id)) != 0)
		return send_dm_error(req, DM_ERR_ARG);
	int recursive = query_get(req, "recursive", v, sizeof(v)) == 0 && v[0] == '1';
	int err = diskmgr_rmdir(id, recursive);
	return err ? send_dm_error(req, err) : send_ok(req);
}

/* an image or a folder gets another name, another folder, or both */
static esp_err_t move_post(httpd_req_t *req)
{
	char body[256], from[DM_ID_MAX], to[DM_ID_MAX];
	if (read_body(req, body, sizeof(body)) != 0 ||
	    json_get(body, "from", from, sizeof(from)) != 1 ||
	    json_get(body, "to", to, sizeof(to)) != 1)
		return send_error(req, 400, "Bad request");
	int err = diskmgr_move(from, to);
	return err ? send_dm_error(req, err) : send_ok(req);
}

/* download an image file, in chunks */
static esp_err_t image_get(httpd_req_t *req)
{
	char path[DM_PATH_MAX], hdr[80];
	int err = image_arg(req, "/api/images/", path);
	if (err)
		return send_dm_error(req, err);
	if (imgio_stat(path, NULL) != 0)
		return send_dm_error(req, DM_ERR_NOTFOUND);
	imgfs_drop(path);
	err = diskmgr_acquire(path);
	if (err)
		return send_dm_error(req, err);
	imgio_t *f = imgio_open(path, IMGIO_READ);
	if (!f) {
		ESP_LOGE(TAG, "open %s: %s", path, strerror(errno));
		diskmgr_release(path);
		return send_dm_error(req, DM_ERR_IO);   /* (it was there a moment ago) */
	}
	httpd_resp_set_type(req, "application/octet-stream");
	snprintf(hdr, sizeof(hdr), "attachment; filename=\"%s\"", strrchr(path, '/') + 1);
	httpd_resp_set_hdr(req, "Content-Disposition", hdr);
	esp_err_t ret = ESP_OK;
	for (int64_t off = 0; ; ) {
		int n = imgio_read(f, off, io_buf, IO_BUF);
		if (n < 0) {
			ESP_LOGE(TAG, "read %s: %s", path, strerror(errno));
			ret = ESP_FAIL;     /* the connection is cut: the length is not known */
		}
		if (n <= 0)
			break;
		ret = httpd_resp_send_chunk(req, io_buf, n);
		if (ret != ESP_OK)
			break;
		off += n;
	}
	imgio_close(f);
	diskmgr_release(path);
	if (ret == ESP_OK)
		httpd_resp_send_chunk(req, NULL, 0);
	return ret;
}

/* An upload in parts between two of its parts: the image it will be, its
   size, and how much of it is in UPLOAD.TMP.  path "" when there is none. */
static struct {
	char path[DM_PATH_MAX];
	int64_t total, next;
	int64_t stamp;          /* esp_timer time of the last part */
} parts;
/* An upload nobody continues (the page was closed) holds UPLOAD.TMP, which
   can be most of the card: it is dropped after this long without a part. */
#define PARTS_IDLE_US (15 * 60 * 1000000LL)
static httpd_handle_t web_server;

static void upload_names(const char *path, char *tmp, char *bak)
{
	const char *dir = diskmgr_kind_dir(diskmgr_path_kind(path));
	snprintf(tmp, DM_PATH_MAX, "%s/UPLOAD.TMP", dir);
	if (bak)
		snprintf(bak, DM_PATH_MAX, "%s/UPLOAD.BAK", dir);
}

/* what an upload in parts that will not be finished left on the card */
static void parts_drop(void)
{
	char tmp[DM_PATH_MAX];
	if (!parts.path[0])
		return;
	upload_names(parts.path, tmp, NULL);
	if (unlink(tmp) != 0 && errno != ENOENT)
		ESP_LOGE(TAG, "unlink %s: %s", tmp, strerror(errno));
	ESP_LOGI(TAG, "upload of %s dropped at %lld of %lld bytes", parts.path,
		 (long long) parts.next, (long long) parts.total);
	parts.path[0] = 0;
}

/* (on the server's task, like every request: nothing else touches `parts`) */
static void parts_idle_work(void *arg)
{
	(void) arg;
	if (parts.path[0] && esp_timer_get_time() - parts.stamp > PARTS_IDLE_US) {
		ESP_LOGW(TAG, "no part of the upload of %s for 15 minutes", parts.path);
		parts_drop();
	}
}

static void parts_idle_timer(void *arg)
{
	(void) arg;
	if (parts.path[0] && esp_timer_get_time() - parts.stamp > PARTS_IDLE_US)
		httpd_queue_work(web_server, parts_idle_work, NULL);
}

/* The request body onto the end of f, which has `at` bytes; 0, or -1
   connection lost, -2 write error, -3 the card is full.  The card is written IO_BUF at a time,
   whatever sizes the network delivers. */
static int recv_to_img(httpd_req_t *req, imgio_t *f, int64_t at)
{
	size_t left = req->content_len, have = 0;
	int timeouts = 0;
	while (left > 0) {
		size_t want = left < IO_BUF - have ? left : IO_BUF - have;
		int n = httpd_req_recv(req, io_buf + have, want);
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 6)
			continue;
		if (n <= 0)
			return -1;
		timeouts = 0;
		have += n;
		left -= n;
		if (have < IO_BUF && left > 0)
			continue;
		if (imgio_write(f, at, io_buf, have) != 0) {
			ESP_LOGE(TAG, "upload: write: %s", strerror(errno));
			return errno == ENOSPC ? -3 : -2;
		}
		at += have;
		have = 0;
	}
	return 0;
}

static esp_err_t image_put(httpd_req_t *req)
{
	char path[DM_PATH_MAX], tmp[DM_PATH_MAX], bak[DM_PATH_MAX], v[24], body[64];
	uint64_t card_total, free_bytes;
	int err = image_arg(req, "/api/images/", path);
	if (err)
		return send_dm_error(req, err);
	if (diskmgr_is_builtin(path))
		return send_dm_error(req, DM_ERR_READONLY);
	if (!diskmgr_sd_present())
		return send_dm_error(req, DM_ERR_NOSD);
	int kind = diskmgr_path_kind(path);
	/* The whole image in this request, or (offset and total given) a part of
	   it: one request carries less than 4 GB (the server's content length
	   is 32 bits). */
	int64_t len = req->content_len, offset = 0, total = len;
	int has_total = query_get(req, "total", v, sizeof(v)) == 0;
	if (has_total)
		total = strtoll(v, NULL, 10);
	int has_offset = query_get(req, "offset", v, sizeof(v)) == 0;
	/* (one without the other must not be taken for a whole image) */
	if (has_total != has_offset)
		return send_error(req, 400, "An upload in parts needs offset and total");
	if (has_total) {
		offset = strtoll(v, NULL, 10);
		if (offset < 0 || total <= 0 || len == 0 || offset + len > total)
			return send_error(req, 400, "This part does not fit in the upload");
	}
	if (total == 0)
		return send_error(req, 400, "Empty upload (Content-Length is needed)");
	if (kind == DM_FLOPPY && !diskmgr_floppy_size(total))
		return send_error(req, 400, "Not the size of a floppy disk image");
	if (kind == DM_HD && (total < 4 * 1008 * 512 || total % 512))
		return send_error(req, 400, "Not the size of a hard disk image");
	if (kind == DM_CD && !diskmgr_cd_size(total))
		return send_error(req, 400, "Not the size of a CD image");
	if ((err = diskmgr_size_err(total)) != 0)
		return send_dm_error(req, err);
	/* (asked before the bytes arrive, not when they are to take their name) */
	if ((err = diskmgr_image_folder_ok(path)) != 0)
		return send_dm_error(req, err);
	int exists = imgio_stat(path, NULL) == 0;
	int overwrite = query_get(req, "overwrite", v, sizeof(v)) == 0 && v[0] == '1';
	if (exists && !overwrite)
		return send_dm_error(req, DM_ERR_EXISTS);
	upload_names(path, tmp, bak);
	if (offset == 0) {
		parts_drop();
		if (diskmgr_sd_space(&card_total, &free_bytes) != 0)
			return send_dm_error(req, DM_ERR_IO);
		/* (the image it replaces is still there while the new one arrives) */
		if (free_bytes < (uint64_t) total + 1024 * 1024)
			return send_dm_error(req, DM_ERR_NOSPACE);
	} else if (!parts.path[0] || strcmp(parts.path, path) != 0 || parts.total != total ||
		   parts.next != offset) {
		/* (what is there of another upload stays: this request may be the stray one) */
		return send_error(req, 409, "This part does not continue the upload in progress: "
				  "start again from the beginning");
	}
	parts.path[0] = 0;      /* (set again when this part is in) */
	imgfs_drop(path);
	err = diskmgr_acquire(path);
	if (err) {
		if (offset)
			unlink(tmp);
		return send_dm_error(req, err);
	}
	int r = 0;
	imgio_t *f = imgio_open(tmp, offset == 0 ? IMGIO_CREATE : IMGIO_APPEND);
	if (!f) {
		ESP_LOGE(TAG, "open %s: %s", tmp, strerror(errno));
		r = -2;
	} else if (imgio_size(f) != offset) {
		ESP_LOGE(TAG, "%s has %lld bytes, not %lld", tmp, (long long) imgio_size(f),
			 (long long) offset);
		r = -2;
	}
	if (r == 0)
		r = recv_to_img(req, f, offset);
	if (f && imgio_close(f) != 0 && r == 0) {
		ESP_LOGE(TAG, "close %s: %s", tmp, strerror(errno));
		r = -2;
	}
	if (r == 0 && offset + len < total) {
		/* more parts to come */
		strlcpy(parts.path, path, sizeof(parts.path));
		parts.total = total;
		parts.next = offset + len;
		parts.stamp = esp_timer_get_time();
		diskmgr_release(path);
		snprintf(body, sizeof(body), "{\"ok\":true,\"received\":%lld}", (long long) parts.next);
		httpd_resp_set_type(req, "application/json");
		httpd_resp_set_hdr(req, "Cache-Control", "no-store");
		return httpd_resp_sendstr(req, body);
	}
	if (r == 0 && exists) {
		/* FAT cannot rename onto a file.  The old image steps aside and comes
		   back if the new one cannot take its name, so one of them is always
		   there.  Power lost in between leaves the old one as UPLOAD.BAK,
		   which comes back as RESCUEn.IMG (.ISO) at the next start; one that is
		   here now is such an image, not ours to delete. */
		if (diskmgr_rescue_bak(diskmgr_kind_dir(kind)) != 0) {
			r = -2;
		} else if (rename(path, bak) != 0) {
			ESP_LOGE(TAG, "rename %s: %s", path, strerror(errno));
			r = -2;
		} else if (rename(tmp, path) != 0) {
			ESP_LOGE(TAG, "rename %s: %s", tmp, strerror(errno));
			r = -2;
			if (rename(bak, path) != 0) {
				ESP_LOGE(TAG, "%s is now %s: %s", path, bak, strerror(errno));
				r = -4;
			}
		} else if (unlink(bak) != 0) {
			ESP_LOGW(TAG, "unlink %s: %s", bak, strerror(errno));
		}
	} else if (r == 0 && rename(tmp, path) != 0) {
		ESP_LOGE(TAG, "rename %s: %s", tmp, strerror(errno));
		r = -2;
	}
	if (r != 0 && unlink(tmp) != 0 && errno != ENOENT)
		ESP_LOGE(TAG, "unlink %s: %s", tmp, strerror(errno));
	diskmgr_release(path);
	ESP_LOGI(TAG, "upload %s: %lld bytes, %s", path, (long long) total,
		 r == 0 ? "done" : r == -1 ? "connection lost" : r == -3 ? "card full" :
		 "write error");
	if (r == -1)
		return ESP_FAIL;
	if (r == -4)
		return send_error(req, 500, "The upload failed, and the image it was to replace "
				  "could not be given its name back: it is on the card as "
				  "UPLOAD.BAK and is listed as RESCUE0.IMG (a CD image: "
				  "RESCUE0.ISO) after a restart");
	if (r == -3)
		return send_dm_error(req, DM_ERR_NOSPACE);
	return r ? send_dm_error(req, DM_ERR_IO) : send_ok(req);
}

/* an upload in parts is given up */
static esp_err_t upload_delete(httpd_req_t *req)
{
	parts_drop();
	return send_ok(req);
}

static esp_err_t image_delete(httpd_req_t *req)
{
	char path[DM_PATH_MAX];
	int err = image_arg(req, "/api/images/", path);
	if (err)
		return send_dm_error(req, err);
	if (diskmgr_is_builtin(path))
		return send_dm_error(req, DM_ERR_READONLY);
	if (imgio_stat(path, NULL) != 0)
		return send_dm_error(req, DM_ERR_NOTFOUND);
	imgfs_drop(path);
	err = diskmgr_acquire(path);
	if (err)
		return send_dm_error(req, err);
	int r = unlink(path);
	if (r != 0)
		ESP_LOGE(TAG, "unlink %s: %s", path, strerror(errno));
	diskmgr_release(path);
	return r ? send_dm_error(req, DM_ERR_IO) : send_ok(req);
}

/* ---- files inside an image ---- */

static struct {
	char drv[4];
	char path[FS_PATH_MAX + 8];   /* "2:/GAMES/KEEN" */
	char tmp[FS_PATH_MAX + 8];    /* file_put() */
	int readonly;
} fsr;

static const char *last_part(const char *path)
{
	const char *p = strrchr(path, '/');
	return p ? p + 1 : path;
}

/*
 * Common start of the fs/file/mkdir requests: the image is mounted and
 * locked (imgfs_close(0) ends that) and fsr.path is the FatFs path the
 * request names.  Returns 0, or -1 after an error response has been sent.
 */
static int fs_begin(httpd_req_t *req, const char *prefix, int writing, int new_name)
{
	char image[DM_PATH_MAX], sub[FS_PATH_MAX];
	int err = image_arg(req, prefix, image);
	if (err) {
		send_dm_error(req, err);
		return -1;
	}
	if (diskmgr_path_kind(image) == DM_CD) {
		send_dm_error(req, DM_ERR_NOFS);
		return -1;
	}
	if (query_get(req, "path", sub, sizeof(sub)) != 0 || sub[0] != '/')
		strcpy(sub, "/");
	if (strstr(sub, "..") || strchr(sub, '\\') || strchr(sub, ':')) {
		send_error(req, 400, "Bad path");
		return -1;
	}
	size_t n = strlen(sub);
	while (n > 1 && sub[n - 1] == '/')
		sub[--n] = 0;
	if (new_name && !diskmgr_name_ok(last_part(sub))) {
		send_error(req, 400, "Names inside an image are upper-case 8.3 (like GAME.EXE)");
		return -1;
	}
	fsr.readonly = diskmgr_is_builtin(image);
	if (writing && fsr.readonly) {
		send_dm_error(req, DM_ERR_READONLY);
		return -1;
	}
	if (diskmgr_in_use(image)) {
		send_dm_error(req, DM_ERR_INUSE);
		return -1;
	}
	err = imgfs_open(0, image, fsr.readonly, fsr.drv);
	if (err) {
		if (err == DM_ERR_KIND)
			send_error(req, 400, "No FAT file system found in this image");
		else
			send_dm_error(req, err);
		return -1;
	}
	snprintf(fsr.path, sizeof(fsr.path), "%s%s", fsr.drv, sub);
	return 0;
}

static esp_err_t send_fr_error(httpd_req_t *req, FRESULT fr)
{
	switch (fr) {
	case FR_NO_FILE: case FR_NO_PATH:
		return send_error(req, 404, "No such file or folder");
	case FR_DENIED:
		return send_error(req, 409, "Refused: the folder is not empty, the name is taken by a folder, or the image is full");
	case FR_EXIST:
		return send_error(req, 409, "The name is already taken");
	case FR_INVALID_NAME:
		return send_error(req, 400, "Bad name");
	case FR_WRITE_PROTECTED:
		return send_dm_error(req, DM_ERR_READONLY);
	case FR_NOT_ENOUGH_CORE:
		return send_dm_error(req, DM_ERR_NOMEM);
	default:
		ESP_LOGW(TAG, "FatFs error %d on %s", fr, fsr.path);
		return send_error(req, 500, "Read or write error in the image");
	}
}

static esp_err_t fs_get(httpd_req_t *req)
{
	FF_DIR dir;
	FILINFO fno;
	FATFS *fs;
	DWORD nclst = 0;
	if (fs_begin(req, "/api/fs/", 0, 0) != 0)
		return ESP_OK;
	FRESULT fr = f_opendir(&dir, fsr.path);
	if (fr != FR_OK) {
		imgfs_close(0);
		return send_fr_error(req, fr);
	}
	jreset();
	jprintf("{\"path\":");
	jstr(fsr.path + 2);
	jprintf(",\"readonly\":%s,\"entries\":[", fsr.readonly ? "true" : "false");
	int first = 1, truncated = 0;
	for (;;) {
		fr = f_readdir(&dir, &fno);
		if (fr != FR_OK) {
			f_closedir(&dir);
			imgfs_close(0);
			return send_fr_error(req, fr);
		}
		if (!fno.fname[0])
			break;
		if (json_len > JSON_BUF - 200) {
			truncated = 1;   /* (some 400 entries fit) */
			break;
		}
		if (fno.fattrib & AM_HID && fno.fattrib & AM_SYS && fno.fattrib & AM_DIR)
			continue;   /* (System Volume Information and the like) */
		jprintf("%s{\"name\":", first ? "" : ",");
		first = 0;
		jstr(fno.altname[0] ? fno.altname : fno.fname);
		jprintf(",\"dir\":%s,\"size\":%llu,\"mtime\":\"%04d-%02d-%02dT%02d:%02d:%02d\"}",
			fno.fattrib & AM_DIR ? "true" : "false", (unsigned long long) fno.fsize,
			1980 + (fno.fdate >> 9), (fno.fdate >> 5) & 15, fno.fdate & 31,
			fno.ftime >> 11, (fno.ftime >> 5) & 63, (fno.ftime & 31) * 2);
	}
	f_closedir(&dir);
	fr = f_getfree(fsr.drv, &nclst, &fs);
	uint64_t csize = fr == FR_OK ? (uint64_t) fs->csize * 512 : 0;
	if (fr != FR_OK)
		ESP_LOGW(TAG, "FatFs error %d reading the free space of %s", fr, fsr.path);
	jprintf("],\"truncated\":%s,\"free\":%llu,\"total\":%llu}", truncated ? "true" : "false",
		(unsigned long long) (nclst * csize),
		(unsigned long long) (fr == FR_OK ? (fs->n_fatent - 2) * csize : 0));
	imgfs_close(0);
	return jsend(req);
}

static FIL *fil;

static esp_err_t file_get(httpd_req_t *req)
{
	char hdr[64];
	UINT br;
	if (fs_begin(req, "/api/file/", 0, 0) != 0)
		return ESP_OK;
	FRESULT fr = f_open(fil, fsr.path, FA_READ);
	if (fr != FR_OK) {
		imgfs_close(0);
		return send_fr_error(req, fr);
	}
	httpd_resp_set_type(req, "application/octet-stream");
	snprintf(hdr, sizeof(hdr), "attachment; filename=\"%.40s\"", last_part(fsr.path));
	httpd_resp_set_hdr(req, "Content-Disposition", hdr);
	esp_err_t ret = ESP_OK;
	for (;;) {
		if (f_read(fil, io_buf, IO_BUF, &br) != FR_OK)
			ret = ESP_FAIL;
		if (ret != ESP_OK || br == 0)
			break;
		ret = httpd_resp_send_chunk(req, io_buf, br);
		if (ret != ESP_OK)
			break;
	}
	f_close(fil);
	imgfs_close(0);
	if (ret == ESP_OK)
		httpd_resp_send_chunk(req, NULL, 0);
	return ret;
}

#define PUT_TMP "~UPLOAD~.TMP"

static esp_err_t file_put(httpd_req_t *req)
{
	FATFS *fs;
	FILINFO fno;
	DWORD nclst;
	UINT bw;
	if (fs_begin(req, "/api/file/", 1, 1) != 0)
		return ESP_OK;
	if (strcmp(last_part(fsr.path), PUT_TMP) == 0) {
		imgfs_close(0);
		return send_error(req, 400, "That name is used for uploads in progress");
	}
	size_t left = req->content_len;
	uint64_t have;
	FRESULT fr = f_getfree(fsr.drv, &nclst, &fs);
	if (fr != FR_OK) {
		imgfs_close(0);
		return send_fr_error(req, fr);
	}
	have = (uint64_t) nclst * fs->csize * 512;
	fr = f_stat(fsr.path, &fno);
	int exists = fr == FR_OK;
	if (exists && (fno.fattrib & AM_DIR)) {
		imgfs_close(0);
		return send_error(req, 409, "A folder has that name");
	}
	if (fr != FR_OK && fr != FR_NO_FILE) {
		imgfs_close(0);
		return send_fr_error(req, fr);
	}
	/*
	 * The new file arrives under another name in the same folder and takes
	 * the old one's place when it is complete: a broken upload leaves the
	 * old file as it was.  Only when the image has no room for both is the
	 * old one overwritten in place (and lost with a broken upload).
	 */
	int in_place = exists && left > have && left <= have + fno.fsize;
	if (left > have + (in_place ? fno.fsize : 0)) {
		imgfs_close(0);
		return send_error(req, 507, "Not enough space in the image");
	}
	const char *target = fsr.path;
	if (!in_place) {
		size_t dir = last_part(fsr.path) - fsr.path;
		snprintf(fsr.tmp, sizeof(fsr.tmp), "%.*s%s", (int) dir, fsr.path, PUT_TMP);
		target = fsr.tmp;
	}
	fr = f_open(fil, target, FA_CREATE_ALWAYS | FA_WRITE);
	if (fr != FR_OK) {
		imgfs_close(0);
		return send_fr_error(req, fr);
	}
	int r = 0, timeouts = 0;   /* -1 connection lost, -2 write error, -3 full */
	while (left > 0) {
		int n = httpd_req_recv(req, io_buf, left < IO_BUF ? left : IO_BUF);
		if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 6)
			continue;
		if (n <= 0) {
			r = -1;
			break;
		}
		timeouts = 0;
		fr = f_write(fil, io_buf, n, &bw);
		if (fr != FR_OK || bw != (UINT) n) {
			r = fr == FR_OK ? -3 : -2;   /* (a short write: no cluster left) */
			break;
		}
		left -= n;
	}
	FRESULT fc = f_close(fil);
	if (fc != FR_OK && r == 0) {
		fr = fc;
		r = -2;
	}
	if (r == 0 && !in_place) {
		if (exists && (fr = f_unlink(fsr.path)) != FR_OK)
			r = -4;     /* (a read-only file: FR_DENIED) */
		else if ((fr = f_rename(fsr.tmp, fsr.path)) != FR_OK)
			r = -2;
	}
	if (r != 0) {
		if (r != -1)
			ESP_LOGE(TAG, "upload to %s failed (FatFs %d)", fsr.path, fr);
		f_unlink(target);     /* no half files */
	}
	imgfs_close(0);
	switch (r) {
	case 0: return send_ok(req);
	case -1: return ESP_FAIL;
	case -3: return send_error(req, 507, "The image is full");
	case -4: return fr == FR_DENIED ?
		send_error(req, 409, "The file that is there is read-only") : send_fr_error(req, fr);
	}
	return send_error(req, 500, "Write error in the image");
}

/*
 * fsr.path names a folder: everything in it, then the folder.  The directory
 * objects are not on the stack (some 600 bytes a level, on a task with 8 KB).
 */
static FRESULT delete_tree(int depth)
{
	struct { FF_DIR dir; FILINFO fno; } *d;
	size_t len = strlen(fsr.path);
	if (depth > 16)
		return FR_INVALID_NAME;
	d = heap_caps_calloc(1, sizeof(*d), MALLOC_CAP_SPIRAM);
	if (!d)
		return FR_NOT_ENOUGH_CORE;
	FRESULT fr = f_opendir(&d->dir, fsr.path);
	if (fr != FR_OK) {
		free(d);
		return fr;
	}
	while (fr == FR_OK && (fr = f_readdir(&d->dir, &d->fno)) == FR_OK && d->fno.fname[0]) {
		if (len + strlen(d->fno.fname) + 2 > sizeof(fsr.path)) {
			fr = FR_INVALID_NAME;
			break;
		}
		fsr.path[len] = '/';
		strcpy(fsr.path + len + 1, d->fno.fname);   /* (it fits: checked above) */
		if (d->fno.fattrib & AM_DIR) {
			fr = delete_tree(depth + 1);
		} else {
			if (d->fno.fattrib & AM_RDO)
				f_chmod(fsr.path, 0, AM_RDO);
			fr = f_unlink(fsr.path);
		}
		fsr.path[len] = 0;
	}
	f_closedir(&d->dir);
	free(d);
	return fr == FR_OK ? f_unlink(fsr.path) : fr;
}

static esp_err_t file_delete(httpd_req_t *req)
{
	char v[8];
	FILINFO fno;
	if (fs_begin(req, "/api/file/", 1, 0) != 0)
		return ESP_OK;
	if (strlen(fsr.path) <= 3) {
		imgfs_close(0);
		return send_error(req, 400, "Bad path");
	}
	int recursive = query_get(req, "recursive", v, sizeof(v)) == 0 && v[0] == '1';
	FRESULT fr = f_stat(fsr.path, &fno);
	if (fr == FR_OK) {
		if ((fno.fattrib & AM_DIR) && recursive) {
			fr = delete_tree(0);
		} else {
			if (fno.fattrib & AM_RDO)
				f_chmod(fsr.path, 0, AM_RDO);
			fr = f_unlink(fsr.path);
		}
	}
	imgfs_close(0);
	if (fr == FR_DENIED)
		return send_error(req, 409, "The folder is not empty");
	if (fr == FR_INVALID_NAME && recursive)
		return send_error(req, 400, "The folders in there are too deep, or a path is too long, to delete in one go");
	return fr == FR_OK ? send_ok(req) : send_fr_error(req, fr);
}

static esp_err_t mkdir_post(httpd_req_t *req)
{
	if (fs_begin(req, "/api/mkdir/", 1, 1) != 0)
		return ESP_OK;
	FRESULT fr = f_mkdir(fsr.path);
	imgfs_close(0);
	return fr == FR_OK ? send_ok(req) : send_fr_error(req, fr);
}

/* A file or folder inside an image gets another name, another folder, or
   both: ?path=/GAMES/OLD.TXT&to=/DOCS/NEW.TXT */
static esp_err_t rename_post(httpd_req_t *req)
{
	static char to[FS_PATH_MAX], dst[FS_PATH_MAX + 8];
	FILINFO fno;
	if (fs_begin(req, "/api/rename/", 1, 0) != 0)
		return ESP_OK;
	const char *problem = NULL;
	int status = 400;
	size_t n = strlen(fsr.path);
	if (query_get(req, "to", to, sizeof(to)) != 0 || to[0] != '/' || strstr(to, "..") ||
	    strchr(to, '\\') || strchr(to, ':') || n <= 3) {
		problem = "Bad path";
	} else {
		size_t m = strlen(to);
		while (m > 1 && to[m - 1] == '/')
			to[--m] = 0;
		snprintf(dst, sizeof(dst), "%s%s", fsr.drv, to);
		if (!diskmgr_name_ok(last_part(to)))
			problem = "Names inside an image are upper-case 8.3 (like GAME.EXE)";
		else if (strncasecmp(dst, fsr.path, n) == 0 && dst[n] == '/')
			problem = "A folder cannot be moved into itself";
	}
	if (problem) {
		imgfs_close(0);
		return send_error(req, status, problem);
	}
	FRESULT fr = FR_OK;
	if (strcasecmp(dst, fsr.path) != 0) {
		/* (FatFs would say FR_EXIST too, but not for every case of it) */
		fr = f_stat(dst, &fno) == FR_OK ? FR_EXIST : f_rename(fsr.path, dst);
	} else {
		fr = f_stat(fsr.path, &fno);
	}
	imgfs_close(0);
	if (fr == FR_EXIST)
		return send_error_code(req, 409, "The name is already taken", "exists");
	return fr == FR_OK ? send_ok(req) : send_fr_error(req, fr);
}

/* ---- the web UI ---- */

static esp_err_t static_get(httpd_req_t *req)
{
#ifdef WEB_UI_EMBEDDED
	const uint8_t *start = index_html_start, *end = index_html_end;
	const char *type = "text/html; charset=utf-8";
	if (strncmp(req->uri, "/app.js", 7) == 0) {
		start = app_js_start;
		end = app_js_end;
		type = "text/javascript; charset=utf-8";
	} else if (strncmp(req->uri, "/app.css", 8) == 0) {
		start = app_css_start;
		end = app_css_end;
		type = "text/css; charset=utf-8";
	}
	httpd_resp_set_type(req, type);
	httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
	httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
	return httpd_resp_send(req, (const char *) start, end - start);
#else
	httpd_resp_set_type(req, "text/plain");
	return httpd_resp_sendstr(req, "ESPC386 disk manager: this firmware was built without "
				  "the web UI (esp/main/www/). The API is at /api/state.\n");
#endif
}

static int web_up;

int web_running(void)
{
	return web_up;
}

void web_start(void)
{
	static const struct {
		const char *uri;
		httpd_method_t method;
		esp_err_t (*fn)(httpd_req_t *);
	} routes[] = {
		{ "/api/state", HTTP_GET, state_get },
#ifdef AUDIO_DEBUG
		{ "/api/debug/audio", HTTP_GET, audio_debug_get },
#endif
		{ "/api/drive/*", HTTP_PUT, drive_put },
		{ "/api/reset", HTTP_POST, reset_post },
		{ "/api/defaults", HTTP_POST, defaults_post },
		{ "/api/time", HTTP_POST, time_post },
		{ "/api/sd/format", HTTP_POST, sd_format_post },
		{ "/api/settings", HTTP_GET, settings_get_h },
		{ "/api/settings", HTTP_POST, settings_post },
		{ "/api/settings/defaults", HTTP_POST, settings_defaults_post },
		{ "/api/images", HTTP_POST, images_post },
		{ "/api/folders", HTTP_POST, folders_post },
		{ "/api/folders/*", HTTP_DELETE, folder_delete },
		{ "/api/move", HTTP_POST, move_post },
		{ "/api/images/*", HTTP_GET, image_get },
		{ "/api/images/*", HTTP_PUT, image_put },
		{ "/api/images/*", HTTP_DELETE, image_delete },
		{ "/api/upload", HTTP_DELETE, upload_delete },
		{ "/api/fs/*", HTTP_GET, fs_get },
		{ "/api/file/*", HTTP_GET, file_get },
		{ "/api/file/*", HTTP_PUT, file_put },
		{ "/api/file/*", HTTP_DELETE, file_delete },
		{ "/api/mkdir/*", HTTP_POST, mkdir_post },
		{ "/api/rename/*", HTTP_POST, rename_post },
		{ "/", HTTP_GET, static_get },
		{ "/index.html", HTTP_GET, static_get },
		{ "/app.js", HTTP_GET, static_get },
		{ "/app.css", HTTP_GET, static_get },
	};
	httpd_handle_t server = NULL;
	httpd_config_t config = HTTPD_DEFAULT_CONFIG();

	io_buf = heap_caps_malloc(IO_BUF, MALLOC_CAP_SPIRAM);
	json = heap_caps_malloc(JSON_BUF, MALLOC_CAP_SPIRAM);
	images = heap_caps_malloc(sizeof(dm_image_t) * DM_MAX_IMAGES, MALLOC_CAP_SPIRAM);
	folders = heap_caps_malloc(sizeof(dm_folder_t) * DM_MAX_FOLDERS, MALLOC_CAP_SPIRAM);
	/* zeroed: FatFs here allocates a FIL's sector buffer when its pointer is NULL */
	fil = heap_caps_calloc(1, sizeof(FIL), MALLOC_CAP_SPIRAM);
	if (!io_buf || !json || !images || !folders || !fil) {
		ESP_LOGE(TAG, "no memory for the web server");
		return;
	}
	config.stack_size = 8192;
	config.task_caps = SLOW_TASK_STACK_CAPS;
	config.core_id = 0;
	config.task_priority = 4;
	config.max_uri_handlers = sizeof(routes) / sizeof(routes[0]);
	config.uri_match_fn = httpd_uri_match_wildcard;
	config.lru_purge_enable = true;
	config.recv_wait_timeout = 10;
	config.send_wait_timeout = 10;
	if (httpd_start(&server, &config) != ESP_OK) {
		ESP_LOGE(TAG, "web server did not start");
		return;
	}
	for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
		httpd_uri_t u = { .uri = routes[i].uri, .method = routes[i].method,
				  .handler = routes[i].fn };
		esp_err_t err = httpd_register_uri_handler(server, &u);
		if (err != ESP_OK)
			ESP_LOGE(TAG, "%s is not served: %s", routes[i].uri, esp_err_to_name(err));
	}
	web_server = server;
	const esp_timer_create_args_t idle = { .callback = parts_idle_timer, .name = "upload_idle" };
	esp_timer_handle_t timer;
	if (esp_timer_create(&idle, &timer) != ESP_OK ||
	    esp_timer_start_periodic(timer, 60 * 1000000LL) != ESP_OK)
		ESP_LOGW(TAG, "no timer: an abandoned upload in parts stays until the next one");
#ifdef USE_HOSTCLOCK
	const esp_timer_create_args_t clk = { .callback = clock_timer_cb, .name = "clock_store" };
	if (esp_timer_create(&clk, &clock_timer) != ESP_OK)
		clock_timer = NULL;
#endif
	web_up = 1;
	ESP_LOGI(TAG, "web server on port 80");
}
#endif
