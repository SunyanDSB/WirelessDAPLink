#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SWD bit-bang layer.
 *
 * SWCLK and nRESET are driven through a dedicated GPIO bundle (fast, no GPIO
 * matrix round-trip). SWDIO is bidirectional: on ESP32-S3 the dedicated GPIO
 * output is auto-enabled by hardware, so the line is driven through the GPIO
 * driver instead and its direction is switched explicitly for turnaround
 * phases (see docs/plan-node.md P3.5 for the deviation note).
 *
 * All timing is cycle-based so the average clock rate stays exact even when
 * slow operations (function calls, interrupts) eat into a phase.
 */

#define SWD_ACK_OK 0
#define SWD_ACK_WAIT 1
#define SWD_ACK_FAULT 2
#define SWD_XFER_ERROR (-1)

/* Allocate the pins and start the clock at the Kconfig default. */
void swd_bitbang_init(void);

void swd_bitbang_set_clock(uint32_t hz);
uint32_t swd_bitbang_clock(void);

/* >= 50 clocks with SWDIO high, then 2 idle clocks. */
void swd_line_reset(void);
/* ARM JTAG-to-SWD sequence (0xE79E). */
void swd_jtag_to_swd(void);

/* Bring-up: choose how the switch sequence is sent.
 * 0 = LSB first (default), 1 = MSB first, 2 = skip the switch. */
void swd_bitbang_set_switch_order(int order);

/* Turnaround clock cycles between the request and the ACK (1..8). */
void swd_bitbang_set_turnaround(int cycles);
int swd_bitbang_turnaround(void);
void swd_idle_clocks(int clocks);
void swd_idle_clocks_high(int clocks);

/* Shift `nbits` bits LSB-first out on SWDIO, one per SWCLK cycle
 * (CMSIS-DAP SWJ_Sequence / SWD_Sequence output). */
void swd_bitbang_write_bits(const uint8_t *data, uint32_t nbits);

/* Clock `nbits` bits in from SWDIO, packed LSB-first
 * (SWD_Sequence input). SWDIO is released first. */
void swd_bitbang_read_bits(uint8_t *data, uint32_t nbits);

/* Connection sequence variant (see swd_bitbang.c). */
void swd_bitbang_set_sequence(int variant);
int swd_bitbang_sequence(void);

/* Clock the dummy data phase on a FAULT response (default on). */
void swd_bitbang_set_fault_phase(int on);
int swd_bitbang_fault_phase(void);

/* Bring-up knobs (diagnostics only; defaults match CMSIS-DAP).
 *
 * sample_phase selects where a read bit is latched:
 *   0 = at the end of the low phase, just before the rising edge (default)
 *   1 = right after the falling edge
 *   2 = right after the rising edge
 * drive is the pad drive capability (0 = 5 mA .. 3 = 40 mA, -1 = SDK
 * default). Default 0: the stronger settings ring on long wires.
 * idle_clocks are extra clocks after each OK transfer, SWDIO driven low
 * (CMSIS-DAP DAP_TransferConfigure idle cycles). */
void swd_bitbang_set_sample_phase(int phase);
int swd_bitbang_sample_phase(void);
void swd_bitbang_set_drive(int cap);
int swd_bitbang_drive(void);
void swd_bitbang_set_idle_clocks(int clocks);
int swd_bitbang_idle_clocks(void);

/* Pulse nRESET low for 10 ms, release, wait 50 ms for the target to boot. */
void swd_target_reset(void);

/* Drive nRESET low (asserted = true) or high without any delay. Clocking the
 * line keeps the current reset state, so a probe can run under reset. */
void swd_bitbang_set_reset(bool asserted);
bool swd_bitbang_reset_asserted(void);

/* Leave the nRESET pin as a high-impedance input (true) or drive it again
 * (false). Useful when the wire is not connected or the target shares NRST
 * with another debugger. */
void swd_bitbang_set_nrst_float(bool floating);
bool swd_bitbang_nrst_floating(void);

/* Actual pad level of the nRESET pin (readback of what we drive). A driven
 * high that reads back 0 means the target side is holding the line low or
 * the target is unpowered and clamping through its protection diode. */
uint32_t swd_bitbang_nrst_read(void);

/* One request/response transfer.
 *
 * `req` is the full 8-bit request (start and park bits included).
 * `write` selects the data phase direction; for a write `*data` is the value
 * shifted out, for a read it receives the value shifted in.
 * Returns SWD_ACK_* or SWD_XFER_ERROR on a protocol violation (bad ACK).
 */
int swd_xfer(uint8_t req, uint32_t *data, bool write);

/* Run `count` consecutive read transfers with the same request while holding
 * the timing-critical section only once. WAIT responses are retried inline.
 * On OK every value is filled; on an error the transfer stops and *done is
 * the number of completed words. Returns SWD_ACK_* or SWD_XFER_ERROR. */
int swd_xfer_read_block(uint8_t req, uint32_t *values, size_t count,
                        size_t *done);

/* Run `count` consecutive write transfers with the same request while
 * holding the timing-critical section only once. WAIT responses are retried
 * inline. Returns SWD_ACK_* or SWD_XFER_ERROR; *done is the number of
 * completed words. */
int swd_xfer_write_block(uint8_t req, const uint32_t *values, size_t count,
                         size_t *done);

/* WAIT responses retried inside swd_xfer_read_block() (diagnostics). */
uint32_t swd_bitbang_block_waits(void);
void swd_bitbang_reset_block_waits(void);

/* Send `req` and capture SWDIO after the turnaround, one sample per clock.
 * Writes a '0'/'1' string into `out` (NUL terminated) and returns its
 * length. Used to see whether a target drives anything at all. */
int swd_bitbang_capture(uint8_t req, char *out, int count);

/* Drive `req` LSB-first on SWDIO through the same path a transfer uses
 * (io_output + sw_write_bit) and read each driven bit back from the pad.
 * Verifies that the output driver and data latch really reach the pin. */
int swd_bitbang_tx_check(uint8_t req, char *out, int count);

/* Read back the SWDIO output-enable bit after io_output(). */
uint32_t swd_bitbang_output_enable_set(void);

/* Raw 3-bit ACK sampled by the last transfer (diagnostics). */
uint32_t swd_last_ack(void);

/* Bring-up diagnostics.
 *
 * swd_bitbang_diag() releases SWDIO and reports its level with the internal
 * pull-up and pull-down enabled:
 *   1/0: floating or not connected
 *   1/1: externally pulled/driven high (a target is attached)
 *   0/0: held low (short, or the target is driving it low)
 *
 * swd_bitbang_clock_out() drives SWCLK at `hz` for `duration_ms` so the pin
 * can be checked with a meter.
 */
void swd_bitbang_diag(uint32_t *pullup_level, uint32_t *pulldown_level);
void swd_bitbang_clock_out(uint32_t hz, uint32_t duration_ms);
/* Same idea on SWDIO: drive a square wave so the pin can be measured. */
void swd_bitbang_io_out(uint32_t hz, uint32_t duration_ms);

/* Drive SWDIO low/high and read the pad back to prove the output path. */
void swd_bitbang_drive_test(uint32_t *low_level, uint32_t *high_level);

/* Release SWDIO and report whether the pad output driver is really off
 * (reads the GPIO output-enable bit). */
uint32_t swd_bitbang_output_enable(void);

/* Average time of one output->input->output direction switch pair, in ns. */
uint32_t swd_bitbang_dir_ns(void);

/* Toggle SWCLK and read the pin back through the input path (no wiring
 * needed). Returns the number of samples that did not follow the drive. */
int swd_bitbang_clk_check(int cycles);

/* Pin path self-test: with SWDIO wired to SWCLK, every clock edge must show
 * up on the input. Returns the number of mismatched samples (0 = pass). */
int swd_bitbang_loopback(int cycles);

/* Voltage check of the two signal wires (both pins must be ADC1 pins).
 *
 * SWDIO is measured with the internal pull-down and SWCLK with the internal
 * pull-up. A wire that reaches a powered target shows roughly half the
 * supply voltage (the target's own pull resistor forms a divider); an
 * unconnected wire sits at 0 mV / VCC. Returns -1 when the pin has no ADC.
 */
void swd_bitbang_voltage(int *swdio_mv, int *swclk_mv);

/* nRESET line voltage with the pin floating and no internal pull. A wire
 * that reaches the target's NRST reads about VDD (its pull-up); an open wire
 * floats near 0 or reads unstable. */
int swd_bitbang_nrst_mv(void);
