/*
 * The board's clock, which is the emulated PC's: hostclock.c.
 */
#ifndef HOSTCLOCK_H
#define HOSTCLOCK_H

#include <stddef.h>
#include <time.h>

enum {
	HC_NONE,      /* never set: 1970 */
	HC_STORED,    /* from before the restart, or the time last stored */
	HC_BROWSER,   /* the web page's (or the console's) */
	HC_SNTP,      /* network time */
};

/* After NVS is up: the stored offset, and the stored time if the clock has none. */
void hostclock_init(void);
/* eth.c: before the link is up, with "ntp" of the ini ("" the default, "0" none);
   and at every address the board gets. */
void hostclock_net_init(const char *server);
void hostclock_net_up(void);
/* A local time (0: none) and, with has_offset, minutes east of UTC.  The
   time is taken unless network time has arrived (force: also then); the
   offset always, and network time moves with it.  Stored.  0, or -1 for a
   value that is none or when NVS did not take it (in force all the same). */
int hostclock_set(time_t local, int has_offset, int minutes, int force);
int hostclock_offset_ok(int minutes);
int hostclock_save(void);
int hostclock_source(void);
const char *hostclock_source_name(void);   /* "none", "stored", "browser", "sntp" */
int hostclock_offset(void);
/* "2026-12-07T07:15:00", the board's (local) time; and back: 0 or -1 */
void hostclock_text(char *out, size_t size);
int hostclock_parse(const char *text, time_t *out);

/* web.c: network time has arrived (called in the TCP/IP task): has it stored
   by a task with the stack for it.  Nothing is stored without the web server. */
void hostclock_changed(void);

#endif /* HOSTCLOCK_H */
