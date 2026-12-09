#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "wl_wmp.h"

/*
 * DAP session on the RP2040 (P5).
 *
 * The session is started from the configuration port (DAP_SELECT) and drives
 * the module's mode arbitration with DAP_CTL. While it runs, the CMSIS-DAP
 * endpoint and the wireless DAP_DATA path are bridged with a window of
 * WL_DAP_WINDOW_DEPTH outstanding packets; responses reach the host in the
 * order it sent the requests. Serial traffic is held back for the whole
 * session.
 */

void dap_session_init(void);

/* Timers, retransmission and idle timeout; call from the main loop. */
void dap_session_poll(void);

/* Configuration port entry points. Return a WL_CFG_ACK_* status. */
uint8_t dap_session_select(uint8_t channel);
uint8_t dap_session_release(void);

/* Snapshot for GET_INFO / DAP_STATUS_RPT. */
uint8_t dap_session_state(void);
uint8_t dap_session_channel(void);

/* True while serial traffic must be paused (starting, active or stopping). */
bool dap_session_blocks_serial(void);

/* One OUT packet from the CMSIS-DAP interface. */
void dap_session_on_usb_packet(const uint8_t *data, uint16_t len);

/* The USB host went away (bus reset, replug, reconnect). Ends the running
 * session so the next host does not inherit its state. */
void dap_session_on_host_reset(void);

/* DAP_DATA / DAP_ACK / DAP_CTL frame from the module. */
void dap_session_on_wmp(const wl_frame_t *f);
