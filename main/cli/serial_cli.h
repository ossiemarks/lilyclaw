#pragma once

#include <stddef.h>
#include "esp_err.h"

/**
 * Initialize and start the serial CLI (esp_console based).
 * Registers all commands and starts the REPL on USB-JTAG serial.
 */
esp_err_t serial_cli_init(void);

/**
 * Run a registered CLI command and capture its stdout output into a buffer.
 * stdout is temporarily redirected to a memory FILE via fmemopen for the
 * duration of the command. Output is NUL-terminated and truncated to
 * out_sz-1 bytes if it overflows.
 *
 * @param cmdline The command line to run (e.g. "wifi_status").
 * @param out_buf Destination buffer for captured output.
 * @param out_sz  Size of out_buf in bytes (must be > 0).
 * @return The command's return code, or -1 on internal failure.
 */
int serial_cli_run_to_buf(const char *cmdline, char *out_buf, size_t out_sz);
