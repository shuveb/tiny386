/*
 * On-board Ethernet for the disk manager's web server (USE_ETH): the P4's
 * EMAC with an IP101 PHY over RMII.  Pins are in the board header.  The
 * guest PC gets no network from this.
 *
 * DHCP; with no answer after ETH_DHCP_WAIT_S the board takes a link-local
 * address (169.254.x.y from its MAC address), so a cable straight to a
 * computer works.  A static address can be set in tiny386.ini ([esp] ip,
 * netmask, gateway).  The name is announced by mDNS: http://<hostname>.local
 */
#ifdef USE_ETH
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "lwip/ip4_addr.h"
#include "mdns.h"

#include "diskmgr.h"
#include "hostclock.h"

#define ETH_DHCP_WAIT_S 15

static const char *TAG = "eth";

static esp_netif_t *netif;
static eth_config_t cfg;
static volatile int link_up, have_ip;
static int failed;
static esp_timer_handle_t fallback_timer;
static uint8_t mac[6];

const char *eth_hostname(void)
{
	return cfg.hostname;
}

int eth_failed(void)
{
	return failed;
}

int eth_link_up(void)
{
	return link_up;
}

void eth_get_ip(char *out)
{
	esp_netif_ip_info_t info;
	out[0] = 0;
	if (netif && link_up && have_ip && esp_netif_get_ip_info(netif, &info) == ESP_OK &&
	    info.ip.addr)
		snprintf(out, 16, IPSTR, IP2STR(&info.ip));
}

static void set_static(const char *ip, const char *mask, const char *gw)
{
	esp_netif_ip_info_t info = { 0 };
	info.ip.addr = ipaddr_addr(ip);
	info.netmask.addr = ipaddr_addr(mask[0] ? mask : "255.255.255.0");
	info.gw.addr = gw[0] ? ipaddr_addr(gw) : 0;
	esp_netif_dhcpc_stop(netif);
	esp_err_t err = esp_netif_set_ip_info(netif, &info);
	if (err == ESP_OK)
		have_ip = 1;
	else
		ESP_LOGE(TAG, "address %s not set: %s", ip, esp_err_to_name(err));
}

/* a dotted address, and not 0.0.0.0 or 255.255.255.255 */
static int addr_ok(const char *a)
{
	ip4_addr_t ip;
	return ip4addr_aton(a, &ip) && ip.addr != IPADDR_ANY && ip.addr != IPADDR_NONE;
}

/* no DHCP answer: a link-local address */
static void fallback_cb(void *arg)
{
	char ip[16];
	if (!link_up || have_ip)
		return;
	/* 169.254.1.0 .. 169.254.254.255 */
	snprintf(ip, sizeof(ip), "169.254.%d.%d", 1 + mac[4] % 254, mac[5]);
	ESP_LOGW(TAG, "no DHCP answer, using %s", ip);
	set_static(ip, "255.255.0.0", "");
}

static void on_eth(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	switch (id) {
	case ETHERNET_EVENT_CONNECTED:
		link_up = 1;
		have_ip = 0;
		ESP_LOGI(TAG, "link up");
		if (cfg.ip[0]) {
			set_static(cfg.ip, cfg.netmask, cfg.gateway);
		} else {
			esp_netif_dhcpc_stop(netif);
			esp_netif_dhcpc_start(netif);
			esp_timer_stop(fallback_timer);
			esp_timer_start_once(fallback_timer, ETH_DHCP_WAIT_S * 1000000LL);
		}
		break;
	case ETHERNET_EVENT_DISCONNECTED:
		link_up = 0;
		have_ip = 0;
		esp_timer_stop(fallback_timer);
		ESP_LOGI(TAG, "link down");
		break;
	}
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
	ip_event_got_ip_t *e = data;
	have_ip = 1;
	ESP_LOGI(TAG, "address " IPSTR "  http://%s.local/", IP2STR(&e->ip_info.ip), cfg.hostname);
#ifdef USE_HOSTCLOCK
	hostclock_net_up();
#endif
}

void eth_start(const eth_config_t *conf)
{
	cfg = *conf;
	if (!cfg.hostname[0])
		strcpy(cfg.hostname, "espc386");
	/* a mistyped address in the ini file: better DHCP than no way in */
	if (cfg.ip[0] && (!addr_ok(cfg.ip) || (cfg.netmask[0] && !addr_ok(cfg.netmask)) ||
			  (cfg.gateway[0] && !addr_ok(cfg.gateway)))) {
		ESP_LOGE(TAG, "ip/netmask/gateway in tiny386.ini are not addresses (%s %s %s): using DHCP",
			 cfg.ip, cfg.netmask, cfg.gateway);
		cfg.ip[0] = 0;
	}

	ESP_ERROR_CHECK(esp_netif_init());
	esp_err_t err = esp_event_loop_create_default();
	if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
		ESP_ERROR_CHECK(err);

	/* what the MAC's buffers are allocated with */
	ESP_LOGI(TAG, "for the MAC (DMA, internal, 8-bit): %u free, largest %u",
		 (unsigned) heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
		 (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
	eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
	eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
	phy_config.phy_addr = ETH_PHY_ADDR;
	phy_config.reset_gpio_num = ETH_PHY_RST_GPIO;
	eth_esp32_emac_config_t emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
	emac_config.smi_gpio.mdc_num = ETH_MDC_GPIO;
	emac_config.smi_gpio.mdio_num = ETH_MDIO_GPIO;
	emac_config.interface = EMAC_DATA_INTERFACE_RMII;
	emac_config.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
	emac_config.clock_config.rmii.clock_gpio = ETH_RMII_CLK_GPIO;
	esp_eth_mac_t *emac = esp_eth_mac_new_esp32(&emac_config, &mac_config);
	/* the IP101 does what the web server needs through the standard registers */
	esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_config);
	esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(emac, phy);
	esp_eth_handle_t eth = NULL;
	if (!emac || !phy || esp_eth_driver_install(&eth_config, &eth) != ESP_OK) {
		ESP_LOGE(TAG, "Ethernet driver did not start; no network");
		failed = 1;
		return;
	}
	esp_eth_ioctl(eth, ETH_CMD_G_MAC_ADDR, mac);

	esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
	netif = esp_netif_new(&netif_cfg);
	const esp_timer_create_args_t targs = { .callback = fallback_cb, .name = "eth_fallback" };
	if (!netif || (err = esp_netif_attach(netif, esp_eth_new_netif_glue(eth))) != ESP_OK ||
	    (err = esp_timer_create(&targs, &fallback_timer)) != ESP_OK ||
	    (err = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth, NULL)) != ESP_OK ||
	    (err = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, NULL)) != ESP_OK) {
		ESP_LOGE(TAG, "network set-up failed (%s); no network",
			 netif ? esp_err_to_name(err) : "no memory");
		failed = 1;
		return;
	}
	esp_netif_set_hostname(netif, cfg.hostname);
#ifdef USE_HOSTCLOCK
	hostclock_net_init(cfg.ntp);
#endif

	if (mdns_init() == ESP_OK) {
		mdns_hostname_set(cfg.hostname);
		mdns_instance_name_set("ESPC386 disk manager");
		mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
	} else {
		ESP_LOGW(TAG, "mDNS did not start: the board has no name on the network");
	}
	err = esp_eth_start(eth);
	if (err != ESP_OK) {
		ESP_LOGE(TAG, "Ethernet did not start: %s; no network", esp_err_to_name(err));
		failed = 1;
		return;
	}
	ESP_LOGI(TAG, "started, MAC %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2],
		 mac[3], mac[4], mac[5]);
	if (cfg.web)
		web_start();
}
#endif /* USE_ETH */
