#pragma once

#include <stddef.h>
#include <stdint.h>

/*
 * CMSIS-DAP command layer for the node (P5).
 *
 * The caller hands over one request packet (no length prefix, exactly what
 * the host put in a WinUSB bulk OUT transfer) and gets the response packet
 * back. The transport (WMP DAP_DATA) is handled elsewhere; this module only
 * implements the command set and keeps the small amount of state CMSIS-DAP
 * requires (TAR for block transfers, retry configuration).
 *
 * Supported: ID_DAP_Info, HostStatus, Connect, Disconnect, TransferConfigure,
 * Transfer, TransferBlock, TransferAbort, WriteABORT, Delay, ResetTarget,
 * SWJ_Pins, SWJ_Clock, SWJ_Sequence, SWD_Configure, SWD_Sequence.
 * JTAG/SWO commands answer 0xFF (unsupported).
 */

/* One request per packet; the size is reported to the host in Info. */
#define DAP_PACKET_SIZE 256u
#define DAP_PACKET_COUNT 8u

/* Response status byte used by TransferBlock and friends. */
#define DAP_TRANSFER_OK 1u
#define DAP_TRANSFER_WAIT 2u
#define DAP_TRANSFER_FAULT 4u
#define DAP_TRANSFER_ERROR 8u
#define DAP_TRANSFER_MISMATCH 0x10u

/* Largest response this layer can produce (one packet sized buffer). */
#define DAP_RSP_MAX 256u

/* Execute one request. Returns the response length in bytes, or 0 when the
 * request is malformed (nothing to send back). Never writes past rsp_max. */
size_t dap_cmd_execute(const uint8_t *req, size_t req_len, uint8_t *rsp,
                       size_t rsp_max);

/* Clear per-session state. Called when the host starts a DAP session. */
void dap_cmd_reset(void);
