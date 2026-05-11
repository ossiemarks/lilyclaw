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
- Probe branch: `probe/ble-iram-prep` (Task 1b prep work, local only)

---

# Task 1b: prep findings (probe/ble-iram-prep)

## IRAM optimisation

The reported `IRAM 16,383 / 16,384 (99.99%)` is a **naming artifact** of
`idf.py size` on ESP32-S3, not a real blocker for NimBLE. That bucket is
the 16 KB region at `0x40374000-0x40378000` reserved for:

- `.iram0.vectors` (1,027 B) — boot/exception vectors, *must* be there
- `.iram0.text`  (15,356 B) — FreeRTOS portasm, xtensa exception
  handlers, panic/abort, cpu_start, brownout, highint_hdl — i.e. the
  always-resident kernel that has to be reachable while flash cache is
  disabled

NimBLE host code does **not** land in this bucket. The NimBLE host
task, GATT tables, and connection state live in DIRAM (BSS/heap) plus
Flash (.text). The relevant constraint for BLE is therefore **DIRAM
free space**, not the 16 KB IRAM region.

### What was changed in `sdkconfig.defaults`

```
CONFIG_ESP_WIFI_IRAM_OPT=n
CONFIG_ESP_WIFI_RX_IRAM_OPT=n
CONFIG_ESP_WIFI_SLP_IRAM_OPT=n     # already-default, pinned
CONFIG_LWIP_IRAM_OPTIMIZATION=n    # already-default, pinned
```

The two real movers are `ESP_WIFI_IRAM_OPT` and `ESP_WIFI_RX_IRAM_OPT`
(both were `=y` in baseline). Flipping them relocates the non-hot
Wi-Fi paths from the *I-cacheable DIRAM* into Flash. `CONFIG_LIBC_OPTIMIZATION_LEVEL_RELEASE`
was suggested in the plan but **does not exist in v5.3.2** (it's a
v5.5 Kconfig); skipped.

### Size delta (single batch flip + full rebuild from clean sdkconfig)

| Metric            | Baseline (v1.4.9 + stdbool fix) | After flips     | Delta            |
|-------------------|---------------------------------|-----------------|------------------|
| `mimiclaw.bin`    | 1,155,204 B                     | 1,154,160 B     | -1,044 B         |
| Flash `.text`     | 782,374 B                       | 798,166 B       | +15,792 B (moved in) |
| Flash `.rodata`   | 251,840 B                       | 251,744 B       | -96 B            |
| DIRAM total       | 126,159 / 341,760 (36.91%)      | 109,419 / 341,760 (32.02%) | **-16,740 B / +4.89 pp free** |
| DIRAM `.text`     | 83,555 B                        | 66,815 B        | **-16,740 B**    |
| IRAM (16 KB pool) | 16,383 / 16,384 (99.99%)        | 16,383 / 16,384 (99.99%) | 0 (expected — see above) |

**Verdict**: 16.7 KB of DIRAM `.text` freed without changing behavior.
This is the headroom NimBLE will consume. The 16 KB IRAM pool remains
at 99.99% but this is fine; NimBLE does not place code there.

Build verified by `idf.py fullclean && rm sdkconfig && idf.py build` —
clean build, no warnings introduced. Not flashed.

## v5.3.2 NimBLE Kconfig audit

All 14 plan keys exist in ESP-IDF v5.3.2. They are defined in
`components/bt/host/nimble/Kconfig.in` (sourced via the top-level
`components/bt/Kconfig`), so a naive `grep components/bt/Kconfig*`
misses them — search `Kconfig.in` as well.

| Plan key                                  | v5.3.2 status | Notes                                              |
|-------------------------------------------|---------------|----------------------------------------------------|
| `CONFIG_BT_ENABLED`                       | exists        | top-level `components/bt/Kconfig`                  |
| `CONFIG_BT_NIMBLE_ENABLED`                | exists        | top-level `components/bt/Kconfig`                  |
| `CONFIG_BT_NIMBLE_ROLE_CENTRAL`           | exists        | `host/nimble/Kconfig.in`                           |
| `CONFIG_BT_NIMBLE_ROLE_PERIPHERAL`        | exists        | `host/nimble/Kconfig.in`                           |
| `CONFIG_BT_NIMBLE_ROLE_OBSERVER`          | exists        | `host/nimble/Kconfig.in`                           |
| `CONFIG_BT_NIMBLE_ROLE_BROADCASTER`       | exists        | `host/nimble/Kconfig.in`                           |
| `CONFIG_BT_NIMBLE_MAX_CONNECTIONS`        | exists        | range 1..9 on S3, default 3                        |
| `CONFIG_BT_NIMBLE_MAX_BONDS`              | exists        | default 3                                          |
| `CONFIG_BT_NIMBLE_SM_SC`                  | exists        | secure-connections pairing                         |
| `CONFIG_BT_NIMBLE_SM_LEGACY`              | exists        | legacy pairing                                     |
| `CONFIG_BT_NIMBLE_NVS_PERSIST`            | exists        | default `n` — plan should set `y` for bond persist |
| `CONFIG_BT_NIMBLE_HOST_TASK_STACK_SIZE`   | exists        | default 4096; plan's 4096 is fine                  |
| `CONFIG_BT_NIMBLE_MAX_CCCDS`              | exists        | default 8                                          |
| `CONFIG_BT_NIMBLE_GATT_MAX_PROCS`         | exists        | default 4                                          |

**Substitutions required**: 0. All 14 keys map 1:1. Task 4 can apply
the planned sdkconfig fragment unchanged.

Also confirmed missing in v5.3.2 (skipped from the IRAM batch):
- `CONFIG_LIBC_OPTIMIZATION_LEVEL_RELEASE` — added in v5.5, not
  present in v5.3.2. No equivalent in v5.3.2; rely on the Wi-Fi
  IRAM-OPT flips alone.

## Layout: `components/ble` → `main/ble`

The plan documents the BLE subsystem as `components/ble/...`. This repo
has no `components/` directory — first-party code lives under
`main/<feature>/`. **Substitution rule for all subsequent tasks**:

> Every path in the plan of the form `components/ble/<X>` becomes
> `main/ble/<X>`. The component's `CMakeLists.txt` is added as a
> subdirectory of `main/CMakeLists.txt` (same pattern already used
> by `main/tools/`, `main/telegram/`, `main/cli/`, etc.) — there is
> **no** root-level `components/` directory to register, and no
> change needed to the top-level `CMakeLists.txt`.

Concretely:

- Task 3 creates `main/ble/CMakeLists.txt` + `main/ble/ble_subsystem.{h,c}`
- Task 4's sdkconfig fragment lands in `sdkconfig.defaults` (not
  `sdkconfig.defaults.esp32s3`, since the BLE config applies on every
  target the project might later support).
- Tests for BLE go in `tests/ble/` (already exists).

