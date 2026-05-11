# LilyClaw BLE Subsystem - Implementation Notes

Captured during Task 1 baseline setup. Later tasks should reference these
real symbol/function names rather than re-discovering them.

## Repository structure

- The project is **not** organized into `components/` — all first-party code
  lives directly under `main/<feature>/` (e.g. `main/tools/`, `main/cli/`,
  `main/telegram/`).
- Project name (from `CMakeLists.txt`): `mimiclaw`.
- Target: `esp32s3` (also has `sdkconfig.defaults.esp32s3`).
- Partition table: `partitions.csv`; app partition is 0x200000 (2 MiB).

## Key subsystem APIs (verified at v1.4.9)

### Tool registry (`main/tools/tool_registry.{h,c}`)

```c
typedef struct {
    const char *name;
    const char *description;
    const char *input_schema_json;
    esp_err_t (*execute)(const char *input_json, char *output, size_t output_size);
} mimi_tool_t;

esp_err_t tool_registry_init(void);
const char *tool_registry_get_tools_json(void);
esp_err_t tool_registry_execute(const char *name, const char *input_json,
                                char *output, size_t output_size);
```

Registration is internal — `tool_registry.c` has a static `register_tool()`
helper that is called from `tool_registry_init()`. There is no public
`tools_register_tool()` symbol. To add a new tool, extend `tool_registry_init()`
inside `tool_registry.c`.

### Telegram bot (`main/telegram/telegram_bot.{h,c}`)

```c
esp_err_t telegram_bot_init(void);
esp_err_t telegram_bot_start(void);
esp_err_t telegram_send_message(const char *chat_id, const char *text);
esp_err_t telegram_set_token(const char *token);
```

`telegram_send_message` is the confirmed send function. Auto-splits at 4096
chars and supports Markdown.

### Serial CLI (`main/cli/serial_cli.{h,c}`)

```c
esp_err_t serial_cli_init(void);
```

Internally uses standard ESP-IDF `esp_console_cmd_register(&cmd_struct)`
to register each command. There is no project-specific wrapper —
new BLE-related commands should follow the same pattern: declare a static
`esp_console_cmd_t`, then call `esp_console_cmd_register(&...)` from
`serial_cli_init()`.

## Toolchain / build environment

- **ESP-IDF version installed**: `v5.3.2-dirty` (not v5.5.x as the plan
  targets). Only one ESP-IDF tree present at `~/esp/esp-idf`. NimBLE
  Kconfig keys may differ between 5.3 and 5.5 — verify Kconfig names
  against `~/esp/esp-idf/components/bt/Kconfig*` before relying on
  any specific symbol.
- Toolchain: `xtensa-esp-elf` gcc 13.2.0_20240530.
- Build directory: `build/` (gitignored).

## Baseline build (mimiclaw v1.4.9 + minimal fix)

The unmodified upstream source did **not** compile on ESP-IDF v5.3.2 —
`main/tools/tool_files.c` references `bool` / `true` / `false` without
including `<stdbool.h>`. Added that one include to obtain a baseline.
This is the only modification on top of upstream commit `660cb5e`.

### Baseline binary size (for Task 19 comparison)

| Metric | Value |
|---|---|
| `mimiclaw.bin` total | **1,155,204 bytes** (0x11a0f0) |
| App partition | 0x200000 (2 MiB), 45% free |
| Flash `.text` | 782,374 bytes |
| Flash `.rodata` | 251,840 bytes |
| DIRAM used | 126,159 / 341,760 bytes (36.91%) |
| DIRAM `.bss` | 21,808 bytes |
| DIRAM `.data` | 20,796 bytes |
| IRAM used | 16,383 / 16,384 bytes (99.99%) — **near full** |

**Watch-out for Task 19**: IRAM is at 99.99% on baseline. Any BLE code
landing in IRAM (e.g. ISR-attributed functions) will overflow. Keep
BLE code in flash unless absolutely required.

## Git state

- Cloned from: `https://github.com/Silexperience210/lilyclaw.git`
- Baseline commit: `660cb5e Update badge version in README.md to v1.4.9`
- Working branch: `feature/ble-subsystem` (local only, not pushed)
