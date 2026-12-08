#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* WiFi / ESP-NOW for the node. */

void node_radio_init(uint8_t channel);

int radio_add_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt);
int radio_mod_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt);
int radio_del_peer(const uint8_t mac[6]);
int radio_send(const uint8_t mac[6], const void *data, size_t len);
bool radio_wait_send(uint32_t timeout_ms);

/* Non-blocking: true once the completion callback has fired since the last
 * clear. Safe to call from the receive callback. */
bool radio_last_send_done(void);

void radio_local_mac(uint8_t mac[6]);
uint8_t radio_channel(void);
int radio_set_channel(uint8_t channel);

/* ESP-NOW send callbacks that reported failure. */
uint32_t radio_tx_fail_count(void);
