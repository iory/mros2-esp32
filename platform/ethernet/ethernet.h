/*
 * Ethernet bring-up for mros2-esp32 (CONFIG_MROS2_NETWORK_ETHERNET).
 * Licensed under the Apache License, Version 2.0.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start Ethernet and wait, up to CONFIG_MROS2_ETH_INITIAL_CONNECT_TIMEOUT_MS,
 * for a DHCP address. On a timeout get_mros2_ip_addr() returns 0. */
void init_ethernet(void);
uint32_t get_mros2_ip_addr(void);

#ifdef __cplusplus
}
#endif
