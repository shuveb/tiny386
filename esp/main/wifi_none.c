#ifdef NO_WIFI
/* Boards without WiFi: keep the symbols the rest of the port expects. */
#include <stdint.h>
#include <stdio.h>

void (*_Atomic esp32_send_packet)(uint8_t *buf, int size);

void wifi_main(const char *ssid, const char *pass)
{
	(void)ssid; (void)pass;
	fprintf(stderr, "wifi: not available on this board\n");
}
#endif
