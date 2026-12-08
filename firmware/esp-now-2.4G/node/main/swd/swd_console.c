#include "swd/swd_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "swd/swd_bitbang.h"
#include "swd/swd_dp_ap.h"
#include "dap/dap_cmd.h"

#define TAG "swdcmd"

#define READ_MAX 4096u
#define BENCH_CHUNK (16u * 1024u)
#define BENCH_MAX_KB 1024u

/* The SWD engine drives dedicated GPIO channels, which belong to a single
 * core. Commands are therefore executed by a worker pinned to core1 instead
 * of the REPL task, which has no affinity. */
typedef int (*swd_cmd_fn)(int argc, char **argv);

typedef struct {
    swd_cmd_fn fn;
    int argc;
    char **argv;
    int *rc; /* lives on the caller's stack, valid while it blocks */
    TaskHandle_t waiter;
} swd_job_t;

static QueueHandle_t s_jobs;

static void swd_worker(void *arg)
{
    (void)arg;
    for (;;) {
        swd_job_t job;
        if (xQueueReceive(s_jobs, &job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        *job.rc = job.fn(job.argc, job.argv);
        xTaskNotifyGive(job.waiter);
    }
}

static int run_on_worker(swd_cmd_fn fn, int argc, char **argv)
{
    int rc = 1;
    swd_job_t job = {
        .fn = fn,
        .argc = argc,
        .argv = argv,
        .rc = &rc,
        .waiter = xTaskGetCurrentTaskHandle(),
    };
    if (xQueueSend(s_jobs, &job, pdMS_TO_TICKS(2000)) != pdTRUE) {
        printf("swd worker busy\n");
        return 1;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return rc;
}

static void usage(void)
{
    printf("usage: swd idcode [reset]\n"
           "       swd read <addr> [len]\n"
           "       swd write <addr> <val>\n"
           "       swd reset\n"
           "       swd bench <addr> [kb] [iters]\n"
           "       swd wbench <addr> [kb]\n"
           "       swd clock <hz>\n"
           "       swd clkout [hz] [sec]\n"
           "       swd ioout [hz] [sec]\n"
           "       swd loopback [cycles]\n"
           "       swd turnaround [cycles]\n"
           "       swd sample [0|1|2]\n"
           "       swd seq [0..3]\n"
           "       swd faultphase [0|1]\n"
           "       swd drive [-1|0..3]\n"
           "       swd idle [clocks]\n"
           "       swd gap [us]\n"
           "       swd nrst [0|1|z]\n"
           "       swd clkcheck [cycles]\n"
           "       swd probe [req] [order]\n"
           "       swd perf [n]\n"
           "       swd txcheck [req]\n"
           "       swd scan\n"
           "       swd selftest\n"
           "       swd dpw <addr> <val>\n"
           "       swd apw <addr> <val>\n"
           "       swd apr <addr>\n"
           "       swd apseq\n"
           "       swd diag\n"
           "       swd dap <hex bytes...>   (raw CMSIS-DAP request)\n"
           "addr/val accept 0x-prefixed hex\n");
}

static int do_diag(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint32_t up = 0;
    uint32_t down = 0;
    swd_bitbang_diag(&up, &down);

    uint32_t drive_low = 0;
    uint32_t drive_high = 1;
    swd_bitbang_drive_test(&drive_low, &drive_high);

    uint32_t swdio_en = swd_bitbang_output_enable();
    uint32_t swdio_en_set = swd_bitbang_output_enable_set();

    int io_mv = -1;
    int clk_mv = -1;
    swd_bitbang_voltage(&io_mv, &clk_mv);
    int nrst_mv = swd_bitbang_nrst_mv();

    int64_t t0 = esp_timer_get_time();
    swd_idle_clocks(2000);
    int64_t dt = esp_timer_get_time() - t0;
    uint32_t measured_hz =
        dt > 0 ? (uint32_t)((2000ULL * 1000000ULL) / (uint64_t)dt) : 0;

    uint32_t id = 0;
    int rc = swd_connect(&id);
    uint32_t ack = swd_last_ack();

    printf("SWDIO released: pull-up %lu, pull-down %lu\n"
           "  (1/0 floating or unconnected, 1/1 external high, 0/0 held low)\n",
           (unsigned long)up, (unsigned long)down);
    printf("SWDIO driven: low reads %lu, high reads %lu (expect 0/1)\n",
           (unsigned long)drive_low, (unsigned long)drive_high);
    printf("SWDIO output enable after release: %lu (expect 0)\n",
           (unsigned long)swdio_en);
    printf("SWDIO output enable after io_output: %lu (expect 1)\n",
           (unsigned long)swdio_en_set);
    printf("SWDIO direction switch: %lu ns per pair\n",
           (unsigned long)swd_bitbang_dir_ns());
    printf("SWDIO %d mV with pull-down (target pull-up -> ~1600)\n", io_mv);
    printf("SWCLK %d mV with pull-up   (target pull-down -> ~1600)\n", clk_mv);
    printf("nRESET %d mV floating       (target pull-up -> ~3300, open wire -> ~0)\n",
           nrst_mv);
    printf("SWCLK measured %lu Hz (2000 clocks in %lld us)\n",
           (unsigned long)measured_hz, (long long)dt);
    printf("idcode: rc %d, ack %lu of 7, clock %lu Hz\n", rc,
           (unsigned long)ack, (unsigned long)swd_get_clock_hz());
    printf("knobs: sample %d, drive %d, idle %d, gap %lu us, nrst %s (pad %lu)\n",
           swd_bitbang_sample_phase(), swd_bitbang_drive(),
           swd_bitbang_idle_clocks(),
           (unsigned long)swd_get_word_gap_us(),
           swd_bitbang_nrst_floating()
               ? "float"
               : (swd_bitbang_reset_asserted() ? "low" : "high"),
           (unsigned long)swd_bitbang_nrst_read());
    return rc == 0 ? 0 : 1;
}

static int do_clock(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    swd_set_clock_hz((uint32_t)strtoul(argv[2], NULL, 0));
    printf("SWD clock %lu Hz\n", (unsigned long)swd_get_clock_hz());
    return 0;
}

static int do_clkout(int argc, char **argv)
{
    uint32_t hz = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1000u;
    uint32_t sec = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 5u;
    if (sec == 0 || sec > 10) {
        printf("sec must be 1..10\n");
        return 1;
    }
    printf("driving SWCLK at %lu Hz for %lu s\n", (unsigned long)hz,
           (unsigned long)sec);
    swd_bitbang_clock_out(hz, sec * 1000u);
    printf("done\n");
    return 0;
}

static int do_ioout(int argc, char **argv)
{
    uint32_t hz = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 1000u;
    uint32_t sec = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 5u;
    if (sec == 0 || sec > 10) {
        printf("sec must be 1..10\n");
        return 1;
    }
    printf("driving SWDIO at %lu Hz for %lu s\n", (unsigned long)hz,
           (unsigned long)sec);
    swd_bitbang_io_out(hz, sec * 1000u);
    printf("done\n");
    return 0;
}

static int do_txcheck(int argc, char **argv)
{
    uint32_t req = argc > 2 ? strtoul(argv[2], NULL, 0) : 0xA5u;
    char bits[9];
    swd_bitbang_tx_check((uint8_t)req, bits, 8);
    printf("tx 0x%02lx driven %s (LSB first, read back from the pad)\n",
           (unsigned long)req, bits);
    return 0;
}

static int do_perf(int argc, char **argv)
{
    int n = argc > 2 ? (int)strtoul(argv[2], NULL, 0) : 2000;
    if (n < 1) {
        n = 1;
    }
    uint32_t id = 0;
    if (swd_connect(&id) != 0) {
        printf("no target\n");
        return 1;
    }

    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < n; i++) {
        (void)swd_dp_read(0x00, &id);
    }
    int64_t dt = esp_timer_get_time() - t0;
    printf("dp read : %d transfers in %lld us -> %.2f us each (clock %lu Hz)\n",
           n, (long long)dt, (double)dt / n,
           (unsigned long)swd_get_clock_hz());

    t0 = esp_timer_get_time();
    for (int i = 0; i < n; i++) {
        (void)swd_dp_write(0x04, 0x50000000u);
    }
    dt = esp_timer_get_time() - t0;
    printf("dp write: %d transfers in %lld us -> %.2f us each\n", n,
           (long long)dt, (double)dt / n);
    return 0;
}

static int do_probe(int argc, char **argv)
{
    uint32_t req = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 0xA5u;
    int order = argc > 3 ? (int)strtoul(argv[3], NULL, 0) : 0;
    swd_bitbang_set_switch_order(order);

    uint32_t id = 0;
    (void)swd_connect(&id); /* initializes the engine */

    if (order != 3) {
        /* Clean DP state before capturing. */
        swd_line_reset();
        swd_jtag_to_swd();
        swd_line_reset();
        swd_idle_clocks(4);
    }

    char bits[81];
    swd_bitbang_capture((uint8_t)req, bits, 80);
    printf("req 0x%02lx, switch order %d, captured 80 clocks:\n%s\n",
           (unsigned long)req, order, bits);
    return 0;
}

static int do_scan(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint32_t idcode = 0;
    (void)swd_connect(&idcode);

    int found = 0;
    for (int req = 0; req < 256; req++) {
        if ((req & 0x04) == 0) {
            continue; /* reads only */
        }
        swd_line_reset();
        swd_idle_clocks(4);
        uint32_t val = 0;
        int ack = swd_xfer((uint8_t)req, &val, false);
        if (ack == SWD_ACK_OK) {
            printf("req 0x%02x ACK OK, data 0x%08lx\n", req,
                   (unsigned long)val);
            found++;
        }
    }
    printf("scan done: %d acknowledged requests\n", found);
    return found > 0 ? 0 : 1;
}

static int do_apseq(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint32_t id = 0;
    int rc;
    uint32_t v = 0;

    rc = swd_connect(&id);
    printf("connect rc %d id 0x%08lx\n", rc, (unsigned long)id);

    rc = swd_ap_read(0x00, &v);
    printf("early csw read rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    v = 0;

    rc = swd_dp_write(0x00, 0x1Eu);
    printf("abort write rc %d\n", rc);
    rc = swd_ap_read(0x00, &v);
    printf("  csw read rc %d ack %lu\n", rc, (unsigned long)swd_last_ack());
    rc = swd_dp_write(0x04, 0x50000000u);
    printf("ctrl write rc %d\n", rc);
    v = 0;
    rc = swd_ap_read(0x00, &v);
    printf("  csw read rc %d ack %lu\n", rc, (unsigned long)swd_last_ack());
    rc = swd_dp_read(0x04, &v);
    printf("ctrl read rc %d val 0x%08lx\n", rc, (unsigned long)v);
    rc = swd_dp_write(0x08, 0x00000000u);
    printf("select write rc %d\n", rc);
    v = 0;
    rc = swd_ap_read(0x00, &v);
    printf("  csw read rc %d ack %lu\n", rc, (unsigned long)swd_last_ack());
    rc = swd_ap_write(0x00, 0x00000052u);
    printf("csw write 0x52 rc %d\n", rc);
    v = 0;
    rc = swd_dp_read(0x04, &v);
    printf("  ctrl read rc %d val 0x%08lx\n", rc, (unsigned long)v);
    v = 0;
    rc = swd_ap_read(0x00, &v);
    printf("  csw read rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    rc = swd_ap_write(0x04, 0x20000000u);
    printf("tar write rc %d\n", rc);
    v = 0;
    rc = swd_dp_read(0x00, &v);
    printf("  dp idcode read rc %d val 0x%08lx\n", rc, (unsigned long)v);
    v = 0;
    rc = swd_dp_read(0x04, &v);
    printf("  dp ctrl read rc %d val 0x%08lx\n", rc, (unsigned long)v);
    v = 0;
    rc = swd_ap_read(0x00, &v);
    printf("csw read rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    v = 0;
    rc = swd_ap_read(0x04, &v);
    printf("tar read rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    v = 0;
    rc = swd_ap_read(0x0C, &v);
    printf("drw read1 rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    rc = swd_ap_read(0x0C, &v);
    printf("drw read2 rc %d ack %lu val 0x%08lx\n", rc,
           (unsigned long)swd_last_ack(), (unsigned long)v);
    return 0;
}

static int do_aprw(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t id = 0;
    int rc = swd_connect(&id);
    printf("connect: rc %d, id 0x%08lx\n", rc, (unsigned long)id);
    if (rc != 0) {
        return 1;
    }
    (void)swd_dp_write(0x04, 0x50000000u); /* power up */
    (void)swd_dp_write(0x08, 0x00000000u); /* select AP0, bank 0 */

    if (strcmp(argv[1], "apw") == 0) {
        if (argc < 4) {
            usage();
            return 1;
        }
        uint32_t val = (uint32_t)strtoul(argv[3], NULL, 0);
        rc = swd_ap_write((uint8_t)addr, val);
        printf("ap write 0x%02lx <= 0x%08lx: rc %d\n", (unsigned long)addr,
               (unsigned long)val, rc);
        return rc == 0 ? 0 : 1;
    }

    uint32_t v = 0;
    rc = swd_ap_read((uint8_t)addr, &v);
    printf("ap read 0x%02lx: rc %d, val 0x%08lx\n", (unsigned long)addr, rc,
           (unsigned long)v);
    return rc == 0 ? 0 : 1;
}

static int do_dpw(int argc, char **argv)
{
    if (argc < 4) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t val = (uint32_t)strtoul(argv[3], NULL, 0);

    uint32_t id = 0;
    int rc = swd_connect(&id);
    printf("connect: rc %d, id 0x%08lx\n", rc, (unsigned long)id);

    rc = swd_dp_write((uint8_t)addr, val);
    printf("dp write 0x%02lx <= 0x%08lx: rc %d, ack %lu\n",
           (unsigned long)addr, (unsigned long)val, rc,
           (unsigned long)swd_last_ack());

    uint32_t v = 0;
    rc = swd_dp_read((uint8_t)addr, &v);
    printf("dp read 0x%02lx: rc %d, val 0x%08lx\n", (unsigned long)addr, rc,
           (unsigned long)v);
    return 0;
}

static int do_selftest(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    uint32_t id = 0;
    int rc = swd_connect(&id);
    printf("connect: rc %d, id 0x%08lx\n", rc, (unsigned long)id);

    uint32_t v = 0;
    rc = swd_dp_read(0x04, &v);
    printf("ctrl/stat read: rc %d, val 0x%08lx\n", rc, (unsigned long)v);

    rc = swd_dp_read(0x00, &v);
    printf("idcode again:   rc %d, val 0x%08lx\n", rc, (unsigned long)v);

    rc = swd_dp_read(0x04, &v);
    printf("ctrl/stat again: rc %d, val 0x%08lx\n", rc, (unsigned long)v);
    return 0;
}

static int do_turnaround(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_turnaround((int)strtoul(argv[2], NULL, 0));
    }
    printf("SWD turnaround %d cycles\n", swd_bitbang_turnaround());
    return 0;
}

static int do_wbench(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t kb = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 8u;
    if (kb == 0 || kb > BENCH_MAX_KB) {
        printf("kb must be 1..%u\n", (unsigned)BENCH_MAX_KB);
        return 1;
    }
    if ((addr & 3u) != 0) {
        printf("addr must be 4-byte aligned\n");
        return 1;
    }

    uint8_t *buf = heap_caps_malloc(BENCH_CHUNK, MALLOC_CAP_8BIT);
    uint8_t *chk = heap_caps_malloc(BENCH_CHUNK, MALLOC_CAP_8BIT);
    if (buf == NULL || chk == NULL) {
        printf("out of memory\n");
        free(buf);
        free(chk);
        return 1;
    }

    size_t total = (size_t)kb * 1024u;
    swd_reset_ack_stats();
    swd_bitbang_reset_block_waits();

    int64_t t0 = esp_timer_get_time();
    uint32_t errors = 0;
    size_t off = 0;
    while (off < total && errors == 0) {
        size_t n = total - off < BENCH_CHUNK ? total - off : BENCH_CHUNK;
        for (size_t i = 0; i < n; i++) {
            buf[i] = (uint8_t)((off + i) * 7u + 0x5Au);
        }
        if (swd_mem_write(addr + (uint32_t)off, buf, n) != 0) {
            errors++;
            break;
        }
        off += n;
    }
    int64_t t_write = esp_timer_get_time() - t0;

    t0 = esp_timer_get_time();
    off = 0;
    while (off < total && errors == 0) {
        size_t n = total - off < BENCH_CHUNK ? total - off : BENCH_CHUNK;
        if (swd_mem_read(addr + (uint32_t)off, chk, n) != 0) {
            errors++;
            break;
        }
        for (size_t i = 0; i < n; i++) {
            if (chk[i] != (uint8_t)((off + i) * 7u + 0x5Au)) {
                errors++;
                break;
            }
        }
        off += n;
    }
    int64_t t_read = esp_timer_get_time() - t0;

    double kbytes = (double)total / 1024.0;
    double wr = t_write > 0 ? kbytes / ((double)t_write / 1e6) : 0.0;
    double rd = t_read > 0 ? kbytes / ((double)t_read / 1e6) : 0.0;
    printf("write+verify %lu KB: write %ld ms (%.1f KB/s), verify %ld ms "
           "(%.1f KB/s), errors %lu, waits %lu, blk_waits %lu\n",
           (unsigned long)kb, (long)(t_write / 1000), wr,
           (long)(t_read / 1000), rd, (unsigned long)errors,
           (unsigned long)swd_wait_count(),
           (unsigned long)swd_bitbang_block_waits());
    free(buf);
    free(chk);
    return errors == 0 ? 0 : 1;
}

static int do_nrst(int argc, char **argv)
{
    if (argc > 2) {
        if (argv[2][0] == 'z' || argv[2][0] == 'Z') {
            swd_bitbang_set_nrst_float(true);
        } else {
            swd_bitbang_set_nrst_float(false);
            swd_bitbang_set_reset(strtoul(argv[2], NULL, 0) == 0);
        }
    }
    const char *state = swd_bitbang_nrst_floating()
                            ? "floating (input)"
                            : (swd_bitbang_reset_asserted() ? "low (asserted)"
                                                            : "high (released)");
    printf("nRESET line %s (0 = low/asserted, 1 = high/released, z = float), pad reads %lu\n",
           state, (unsigned long)swd_bitbang_nrst_read());
    return 0;
}

static int do_faultphase(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_fault_phase((int)strtoul(argv[2], NULL, 0) != 0);
    }
    printf("SWD FAULT data phase %d (1 = clock 33 dummy bits, 0 = skip)\n",
           swd_bitbang_fault_phase());
    return 0;
}

static int do_seq(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_sequence((int)strtoul(argv[2], NULL, 0));
    }
    printf("SWD sequence variant %d (0 reset+switch+reset+idleL, 1 no 2nd reset, 2 idleH, 3 no trailing idleL)\n",
           swd_bitbang_sequence());
    return 0;
}

static int do_sample(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_sample_phase((int)strtoul(argv[2], NULL, 0));
    }
    printf("SWD sample phase %d (0 before rising, 1 after falling, 2 after rising)\n",
           swd_bitbang_sample_phase());
    return 0;
}

static int do_drive(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_drive((int)strtoul(argv[2], NULL, 0));
    }
    printf("SWD drive capability %d (-1 default, 0 5mA, 1 10mA, 2 20mA, 3 40mA)\n",
           swd_bitbang_drive());
    return 0;
}

static int do_idle(int argc, char **argv)
{
    if (argc > 2) {
        swd_bitbang_set_idle_clocks((int)strtoul(argv[2], NULL, 0));
    }
    printf("SWD idle clocks %d\n", swd_bitbang_idle_clocks());
    return 0;
}

static int do_gap(int argc, char **argv)
{
    if (argc > 2) {
        swd_set_word_gap_us((uint32_t)strtoul(argv[2], NULL, 0));
    }
    printf("SWD word gap %lu us\n", (unsigned long)swd_get_word_gap_us());
    return 0;
}

static int do_clkcheck(int argc, char **argv)
{
    int cycles = argc > 2 ? (int)strtoul(argv[2], NULL, 0) : 100;
    if (cycles <= 0 || cycles > 10000) {
        cycles = 100;
    }
    int bad = swd_bitbang_clk_check(cycles);
    printf("SWCLK self-check: %d bad of %d samples (0 = pin follows drive)\n",
           bad, cycles * 2);
    return bad == 0 ? 0 : 1;
}

static int do_loopback(int argc, char **argv)
{
    int cycles = argc > 2 ? (int)strtoul(argv[2], NULL, 0) : 200;
    if (cycles <= 0 || cycles > 100000) {
        cycles = 200;
    }
    int bad = swd_bitbang_loopback(cycles);
    printf("loopback SWCLK(IO%d) -> SWDIO(IO%d): %d bad of %d samples\n",
           CONFIG_WL_SWD_SWCLK_GPIO, CONFIG_WL_SWD_SWDIO_GPIO, bad,
           cycles * 2);
    printf("  jumper the two pins and rerun; 0 bad means both pin paths work\n");
    return bad == 0 ? 0 : 1;
}

static int do_idcode(int argc, char **argv)
{
    int under_reset = (argc > 2 && strcmp(argv[2], "reset") == 0);
    uint32_t id = 0;
    int rc = under_reset ? swd_connect_under_reset(&id) : swd_connect(&id);
    if (rc != 0) {
        printf("no SWD response%s (rc %d)\n",
               under_reset ? " under reset" : "", rc);
        return 1;
    }
    printf("IDCODE 0x%08lx\n", (unsigned long)id);
    return 0;
}

static int do_reset(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint32_t id = 0;
    int rc = swd_reset_target(&id);
    if (rc != 0) {
        printf("target reset, no response (rc %d)\n", rc);
        return 1;
    }
    printf("target reset, IDCODE 0x%08lx\n", (unsigned long)id);
    return 0;
}

static int do_read(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    size_t len = argc > 3 ? (size_t)strtoul(argv[3], NULL, 0) : 16u;
    if (len == 0 || len > READ_MAX) {
        printf("len must be 1..%u\n", (unsigned)READ_MAX);
        return 1;
    }
    len = (len + 3u) & ~3u;

    uint8_t *buf = malloc(len);
    if (buf == NULL) {
        printf("out of memory\n");
        return 1;
    }
    int rc = swd_mem_read(addr, buf, len);
    if (rc != 0) {
        printf("read 0x%08lx failed (rc %d)\n", (unsigned long)addr, rc);
        free(buf);
        return 1;
    }

    for (size_t i = 0; i < len; i += 16) {
        printf("%08lx: ", (unsigned long)(addr + i));
        for (size_t j = 0; j < 16 && i + j < len; j++) {
            printf("%02x ", buf[i + j]);
        }
        printf("\n");
    }
    free(buf);
    return 0;
}

static int do_write(int argc, char **argv)
{
    if (argc < 4) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t val = (uint32_t)strtoul(argv[3], NULL, 0);
    if ((addr & 3u) != 0) {
        printf("addr must be 4-byte aligned\n");
        return 1;
    }
    int rc = swd_mem_write(addr, &val, sizeof(val));
    if (rc != 0) {
        printf("write 0x%08lx failed (rc %d)\n", (unsigned long)addr, rc);
        return 1;
    }
    printf("wrote 0x%08lx at 0x%08lx\n", (unsigned long)val,
           (unsigned long)addr);
    return 0;
}

/* Offline CMSIS-DAP path: hand a raw request packet to the same command
 * layer the WMP DAP_DATA path will use, and print the response. */
static int do_dap(int argc, char **argv)
{
    uint8_t req[DAP_RSP_MAX];
    uint8_t rsp[DAP_RSP_MAX];
    size_t n = 0;

    for (int i = 2; i < argc && n < sizeof(req); i++) {
        char *end = NULL;
        unsigned long v = strtoul(argv[i], &end, 16);
        if (end == argv[i] || *end != '\0' || v > 0xFFul) {
            printf("bad byte '%s'\n", argv[i]);
            return 1;
        }
        req[n++] = (uint8_t)v;
    }
    if (n == 0) {
        printf("usage: swd dap <hex bytes...>  e.g. swd dap 00 f0\n");
        return 1;
    }

    size_t rlen = dap_cmd_execute(req, n, rsp, sizeof(rsp));
    if (rlen == 0) {
        printf("no response\n");
        return 1;
    }
    printf("rsp %u:", (unsigned)rlen);
    for (size_t i = 0; i < rlen; i++) {
        printf(" %02x", rsp[i]);
    }
    printf("\n");
    return 0;
}

static int do_bench(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    uint32_t addr = (uint32_t)strtoul(argv[2], NULL, 0);
    uint32_t kb = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 64u;
    uint32_t iters = argc > 4 ? (uint32_t)strtoul(argv[4], NULL, 0) : 1u;
    if (kb == 0 || kb > BENCH_MAX_KB || iters == 0) {
        printf("kb must be 1..%u, iters >= 1\n", (unsigned)BENCH_MAX_KB);
        return 1;
    }
    if ((addr & 3u) != 0) {
        printf("addr must be 4-byte aligned\n");
        return 1;
    }

    uint8_t *buf = heap_caps_malloc(BENCH_CHUNK, MALLOC_CAP_8BIT);
    if (buf == NULL) {
        printf("out of memory\n");
        return 1;
    }

    size_t total = (size_t)kb * 1024u;
    uint32_t errors = 0;
    uint32_t sum = 0;
    swd_reset_ack_stats();
    swd_bitbang_reset_block_waits();
    int64_t start_us = esp_timer_get_time();

    for (uint32_t iter = 0; iter < iters && errors == 0; iter++) {
        size_t off = 0;
        while (off < total) {
            size_t n = total - off < BENCH_CHUNK ? total - off : BENCH_CHUNK;
            if (swd_mem_read(addr + (uint32_t)off, buf, n) != 0) {
                errors++;
                break;
            }
            for (size_t i = 0; i < n; i++) {
                sum += buf[i];
            }
            off += n;
        }
    }

    int64_t elapsed_us = esp_timer_get_time() - start_us;
    if (errors != 0) {
        printf("read %lu KB x %lu failed (errors %lu, waits %lu, blk_waits %lu, faults %lu)\n",
               (unsigned long)kb, (unsigned long)iters,
               (unsigned long)errors, (unsigned long)swd_wait_count(),
               (unsigned long)swd_bitbang_block_waits(),
               (unsigned long)swd_fault_count());
        free(buf);
        return 1;
    }

    double kbytes = (double)total * (double)iters / 1024.0;
    double rate = elapsed_us > 0 ? kbytes / ((double)elapsed_us / 1e6) : 0.0;
    printf("read %lu KB x %lu in %ld ms: %.1f KB/s, sum 0x%08lx, waits %lu, blk_waits %lu, faults %lu\n",
           (unsigned long)kb, (unsigned long)iters,
           (long)(elapsed_us / 1000), rate, (unsigned long)sum,
           (unsigned long)swd_wait_count(),
           (unsigned long)swd_bitbang_block_waits(),
           (unsigned long)swd_fault_count());

    free(buf);
    return 0;
}

static int do_swd(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 1;
    }
    if (strcmp(argv[1], "idcode") == 0) {
        return run_on_worker(do_idcode, argc, argv);
    }
    if (strcmp(argv[1], "reset") == 0) {
        return run_on_worker(do_reset, argc, argv);
    }
    if (strcmp(argv[1], "read") == 0) {
        return run_on_worker(do_read, argc, argv);
    }
    if (strcmp(argv[1], "write") == 0) {
        return run_on_worker(do_write, argc, argv);
    }
    if (strcmp(argv[1], "bench") == 0) {
        return run_on_worker(do_bench, argc, argv);
    }
    if (strcmp(argv[1], "wbench") == 0) {
        return run_on_worker(do_wbench, argc, argv);
    }
    if (strcmp(argv[1], "clock") == 0) {
        return run_on_worker(do_clock, argc, argv);
    }
    if (strcmp(argv[1], "clkout") == 0) {
        return run_on_worker(do_clkout, argc, argv);
    }
    if (strcmp(argv[1], "ioout") == 0) {
        return run_on_worker(do_ioout, argc, argv);
    }
    if (strcmp(argv[1], "loopback") == 0) {
        return run_on_worker(do_loopback, argc, argv);
    }
    if (strcmp(argv[1], "clkcheck") == 0) {
        return run_on_worker(do_clkcheck, argc, argv);
    }
    if (strcmp(argv[1], "turnaround") == 0) {
        return run_on_worker(do_turnaround, argc, argv);
    }
    if (strcmp(argv[1], "sample") == 0) {
        return run_on_worker(do_sample, argc, argv);
    }
    if (strcmp(argv[1], "seq") == 0) {
        return run_on_worker(do_seq, argc, argv);
    }
    if (strcmp(argv[1], "faultphase") == 0) {
        return run_on_worker(do_faultphase, argc, argv);
    }
    if (strcmp(argv[1], "drive") == 0) {
        return run_on_worker(do_drive, argc, argv);
    }
    if (strcmp(argv[1], "idle") == 0) {
        return run_on_worker(do_idle, argc, argv);
    }
    if (strcmp(argv[1], "gap") == 0) {
        return run_on_worker(do_gap, argc, argv);
    }
    if (strcmp(argv[1], "nrst") == 0) {
        return run_on_worker(do_nrst, argc, argv);
    }
    if (strcmp(argv[1], "probe") == 0) {
        return run_on_worker(do_probe, argc, argv);
    }
    if (strcmp(argv[1], "perf") == 0) {
        return run_on_worker(do_perf, argc, argv);
    }
    if (strcmp(argv[1], "txcheck") == 0) {
        return run_on_worker(do_txcheck, argc, argv);
    }
    if (strcmp(argv[1], "scan") == 0) {
        return run_on_worker(do_scan, argc, argv);
    }
    if (strcmp(argv[1], "selftest") == 0) {
        return run_on_worker(do_selftest, argc, argv);
    }
    if (strcmp(argv[1], "dpw") == 0) {
        return run_on_worker(do_dpw, argc, argv);
    }
    if (strcmp(argv[1], "apw") == 0 || strcmp(argv[1], "apr") == 0) {
        return run_on_worker(do_aprw, argc, argv);
    }
    if (strcmp(argv[1], "apseq") == 0) {
        return run_on_worker(do_apseq, argc, argv);
    }
    if (strcmp(argv[1], "diag") == 0) {
        return run_on_worker(do_diag, argc, argv);
    }
    if (strcmp(argv[1], "dap") == 0) {
        return run_on_worker(do_dap, argc, argv);
    }
    usage();
    return 1;
}

esp_err_t swd_console_start(void)
{
    if (s_jobs != NULL) {
        return ESP_OK;
    }
    s_jobs = xQueueCreate(1, sizeof(swd_job_t));
    if (s_jobs == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(swd_worker, "swd", 4096, NULL, 20, NULL, 1) !=
        pdPASS) {
        vQueueDelete(s_jobs);
        s_jobs = NULL;
        return ESP_ERR_NO_MEM;
    }

    const esp_console_cmd_t cmd = {
        .command = "swd",
        .help = "SWD bring-up: idcode | read | write | reset | bench",
        .hint = NULL,
        .func = do_swd,
    };
    esp_err_t err = esp_console_cmd_register(&cmd);
    if (err != ESP_OK) {
        return err;
    }

    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "swd>";
    repl_cfg.max_cmdline_length = 128;
    repl_cfg.max_history_len = 10;

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t dev_cfg =
        ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
    err = esp_console_new_repl_usb_serial_jtag(&dev_cfg, &repl_cfg, &repl);
#else
    esp_console_dev_uart_config_t dev_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
    err = esp_console_new_repl_uart(&dev_cfg, &repl_cfg, &repl);
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console REPL init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_console_start_repl(repl);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "console REPL start failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(TAG, "SWD console ready (swd idcode|read|write|reset|bench)");
    return ESP_OK;
}
