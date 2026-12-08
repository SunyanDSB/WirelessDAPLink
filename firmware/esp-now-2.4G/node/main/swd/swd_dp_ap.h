#pragma once

#include <stddef.h>
#include <stdint.h>

/* SWD target access: DP/AP transactions and word memory access.
 * The engine is initialized lazily; every entry point is safe to call from a
 * single task (the console REPL task, or the P5 DAP task). */

/* Line reset + JTAG-to-SWD + read IDCODE. Returns 0 and fills *idcode. */
int swd_connect(uint32_t *idcode);

/* Power up the debug domain, select AP0 and set CSW to 32-bit auto-increment.
 * The DAP command layer calls this on DAP_Connect: some targets reject the
 * first AP write (or lock up after it) until CDBGPWRUPREQ has been asserted
 * and acknowledged. Idempotent; safe to call from a single task. */
int swd_ap_init(void);

/* Connect-under-reset: hold nRESET, release it and probe immediately, before
 * the target firmware can repurpose the debug pins. */
int swd_connect_under_reset(uint32_t *idcode);

int swd_dp_read(uint8_t addr, uint32_t *val);
int swd_dp_write(uint8_t addr, uint32_t val);
int swd_ap_read(uint8_t addr, uint32_t *val);
int swd_ap_write(uint8_t addr, uint32_t val);

/* addr and len must be 4-byte aligned. Return 0 on success. */
int swd_mem_read(uint32_t addr, void *buf, size_t len);
int swd_mem_write(uint32_t addr, const void *buf, size_t len);

/* Pulse the target's nRESET and reconnect. Returns 0 with *idcode. */
int swd_reset_target(uint32_t *idcode);

/* WAIT retries per transfer (CMSIS-DAP TransferConfigure semantics). */
void swd_set_retries(uint32_t retries);
uint32_t swd_get_retries(void);

/* Diagnostics: number of WAIT/FAULT responses seen since the last reset. */
void swd_reset_ack_stats(void);
uint32_t swd_wait_count(void);
uint32_t swd_fault_count(void);

/* Gap between consecutive DRW transfers inside a block read (us). */
void swd_set_word_gap_us(uint32_t us);
uint32_t swd_get_word_gap_us(void);

/* SWD clock, clamped to 100 kHz..10 MHz. */
void swd_set_clock_hz(uint32_t hz);
uint32_t swd_get_clock_hz(void);
