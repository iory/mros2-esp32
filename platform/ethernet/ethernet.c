/*
 * Ethernet bring-up for mros2-esp32 (CONFIG_MROS2_NETWORK_ETHERNET).
 *
 * The driver setup follows ESP-IDF's examples/common_components/
 * protocol_examples_common/eth_connect.c. The address comes from DHCP.
 * Licensed under the Apache License, Version 2.0.
 */
#include "sdkconfig.h"

#if CONFIG_MROS2_NETWORK_ETHERNET

#include "ethernet.h"

#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"

#define ETH_GOT_IP_BIT BIT0

static const char *TAG = "ethernet";
static EventGroupHandle_t s_eth_event_group;
/* Set once the first address is taken; RTPS keeps using that one. */
static bool s_got_ip_once = false;
/* Set by init_ethernet() on a timeout, so a late address cannot turn the
 * failure into a success. */
static volatile bool s_startup_failed = false;
static volatile uint32_t s_mros2_ip_addr = 0;

static void on_eth_event(void *arg, esp_event_base_t event_base,
                         int32_t event_id, void *event_data)
{
    switch (event_id)
    {
    case ETHERNET_EVENT_CONNECTED:
        ESP_LOGI(TAG, "link up");
        break;
    case ETHERNET_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "link down");
        break;
    default:
        break;
    }
}

static void on_got_ip(void *arg, esp_event_base_t event_base,
                      int32_t event_id, void *event_data)
{
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
    if (s_startup_failed)
    {
        return;
    }
    if (s_got_ip_once)
    {
        /* RTPS copies the address once at startup and builds its locators
         * from it. A different address needs a restart of the node. */
        if (event->ip_info.ip.addr != s_mros2_ip_addr)
        {
            ESP_LOGW(TAG, "IP address changed; RTPS still uses the old one, restart the node");
        }
        return;
    }
    /* Store the address before the bit wakes the waiting task. */
    s_mros2_ip_addr = event->ip_info.ip.addr;
    s_got_ip_once = true;
    xEventGroupSetBits(s_eth_event_group, ETH_GOT_IP_BIT);
}

static esp_eth_handle_t eth_driver_install(void)
{
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    esp_eth_mac_t *mac = NULL;
    esp_eth_phy_t *phy = NULL;

#if CONFIG_MROS2_ETH_MAC_INTERNAL
    phy_config.phy_addr = CONFIG_MROS2_ETH_PHY_ADDR;
    phy_config.reset_gpio_num = CONFIG_MROS2_ETH_PHY_RST_GPIO;
    /* The RMII data and clock pins stay at the target's defaults. */
    eth_esp32_emac_config_t emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_config.smi_gpio.mdc_num = CONFIG_MROS2_ETH_MDC_GPIO;
    emac_config.smi_gpio.mdio_num = CONFIG_MROS2_ETH_MDIO_GPIO;
    mac = esp_eth_mac_new_esp32(&emac_config, &mac_config);
#if CONFIG_MROS2_ETH_PHY_IP101
    phy = esp_eth_phy_new_ip101(&phy_config);
#elif CONFIG_MROS2_ETH_PHY_LAN87XX
    phy = esp_eth_phy_new_lan87xx(&phy_config);
#elif CONFIG_MROS2_ETH_PHY_RTL8201
    phy = esp_eth_phy_new_rtl8201(&phy_config);
#elif CONFIG_MROS2_ETH_PHY_DP83848
    phy = esp_eth_phy_new_dp83848(&phy_config);
#elif CONFIG_MROS2_ETH_PHY_KSZ80XX
    phy = esp_eth_phy_new_ksz80xx(&phy_config);
#elif CONFIG_MROS2_ETH_PHY_GENERIC
    phy = esp_eth_phy_new_generic(&phy_config);
#endif
#elif CONFIG_MROS2_ETH_MAC_OPENETH
    /* QEMU's open_eth comes with an emulated DP83848 that negotiates at
     * once. */
    phy_config.autonego_timeout_ms = 100;
    mac = esp_eth_mac_new_openeth(&mac_config);
    phy = esp_eth_phy_new_dp83848(&phy_config);
#endif
    if (mac == NULL || phy == NULL)
    {
        ESP_LOGE(TAG, "could not create the Ethernet MAC or PHY driver");
        abort();
    }

    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t handle = NULL;
    ESP_ERROR_CHECK(esp_eth_driver_install(&config, &handle));
    return handle;
}

void init_ethernet(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    s_eth_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&netif_config);
    if (netif == NULL)
    {
        ESP_LOGE(TAG, "could not create the Ethernet netif");
        abort();
    }

    esp_eth_handle_t handle = eth_driver_install();
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(handle)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID,
                                               &on_eth_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                               &on_got_ip, NULL));
    ESP_ERROR_CHECK(esp_eth_start(handle));

    ESP_LOGI(TAG, "waiting up to %d ms for a link and a DHCP address",
             CONFIG_MROS2_ETH_INITIAL_CONNECT_TIMEOUT_MS);
    EventBits_t bits = xEventGroupWaitBits(s_eth_event_group, ETH_GOT_IP_BIT,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(CONFIG_MROS2_ETH_INITIAL_CONNECT_TIMEOUT_MS));
    if (bits & ETH_GOT_IP_BIT)
    {
        return;
    }

    /* Fail closed: report no address so mros2_platform_network_connect()
     * fails, and stop the interface so a late address cannot be used. */
    s_startup_failed = true;
    esp_eth_stop(handle);
    s_mros2_ip_addr = 0;
    ESP_LOGE(TAG, "no IP address within %d ms",
             CONFIG_MROS2_ETH_INITIAL_CONNECT_TIMEOUT_MS);
}

uint32_t get_mros2_ip_addr(void)
{
    return s_startup_failed ? 0 : s_mros2_ip_addr;
}

#endif /* CONFIG_MROS2_NETWORK_ETHERNET */
