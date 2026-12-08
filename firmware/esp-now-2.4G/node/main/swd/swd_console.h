#pragma once

#include "esp_err.h"

/* Bring up the local SWD test console (UART or USB Serial/JTAG, following the
 * project console configuration). Commands: swd idcode|read|write|reset|bench.
 * Returns ESP_OK once the REPL task is running. */
esp_err_t swd_console_start(void);
