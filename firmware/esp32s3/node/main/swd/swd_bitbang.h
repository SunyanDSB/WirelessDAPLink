#pragma once

#include <stdbool.h>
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

/* Bring-up: sample point for reads.
 * 0 = middle of the high phase (default), 1 = just before the rising edge,
 * 2 = right after the rising edge. */
void swd_bitbang_set_sample_mode(int mode);
void swd_idle_clocks(int clocks);

/* Pulse nRESET low for 10 ms, release, wait 50 ms for the target to boot. */
void swd_target_reset(void);

/* Drive nRESET low (asserted = true) or high without any delay. */
void swd_bitbang_set_reset(bool asserted);

/* One request/response transfer.
 *
 * `req` is the full 8-bit request (start and park bits included).
 * `write` selects the data phase direction; for a write `*data` is the value
 * shifted out, for a read it receives the value shifted in.
 * Returns SWD_ACK_* or SWD_XFER_ERROR on a protocol violation (bad ACK).
 */
int swd_xfer(uint8_t req, uint32_t *data, bool write);

/* Send `req` and capture SWDIO after the turnaround, one sample per clock.
 * Writes a '0'/'1' string into `out` (NUL terminated) and returns its
 * length. Used to see whether a target drives anything at all. */
int swd_bitbang_capture(uint8_t req, char *out, int count);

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

/* Drive SWDIO low/high and read the pad back to prove the output path. */
void swd_bitbang_drive_test(uint32_t *low_level, uint32_t *high_level);

/* Release SWDIO and report whether the pad output driver is really off
 * (reads the GPIO output-enable bit). */
uint32_t swd_bitbang_output_enable(void);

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
