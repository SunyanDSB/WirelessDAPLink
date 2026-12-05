#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* WiFi / ESP-NOW layer: init, peers, send, receive dispatch. */

void radio_init(void);

int radio_add_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt);
int radio_mod_peer(const uint8_t mac[6], const uint8_t *lmk, bool encrypt);
int radio_del_peer(const uint8_t mac[6]);

int radio_send(const uint8_t mac[6], const void *data, size_t len);

/* Like radio_send, but waits for a free ESP-NOW TX buffer (up to timeout_ms)
 * instead of dropping the frame when the driver reports NO_MEM. */
int radio_send_wait(const uint8_t mac[6], const void *data, size_t len,
                    uint32_t timeout_ms);

/* Serialize all ESP-NOW sends (route task and heartbeats). */
void radio_begin_send(void);
void radio_end_send(void);

/* Completion signalling: clear before a send, wait after it. */
void radio_prepare_send(void);
bool radio_wait_send(uint32_t timeout_ms);

void radio_local_mac(uint8_t mac[6]);

uint8_t radio_channel(void);
