# AstrOs Firmware-OTA Protocol Contract

This document is checked into both **AstrOs.Server** and **AstrOs.ESP** at the same content. Any change must be made in both repos at the same commit; sub-projects code against this file. Do not let the two copies drift.

It covers these cross-repo wire surfaces:

- **A.** Server ↔ Master ESP, over serial.
- **B.** Master ESP ↔ Padawan ESPs, over ESP-NOW.
- **C.** Animation script commands: the per-controller script string inside `DEPLOY_SCRIPT`, including random-span types 6 and 7.
- **D.** Module config: the per-controller config string inside `DEPLOY_CONFIG`, including the Maestro channel entry and its release-time field.

The Server ↔ Vue WebSocket contract (`flashJobStarted`, `flashControllerUpdate`, etc.) lives in AstrOs.Server only: senders `astros_api/src/firmware/flash_orchestrator.ts` and `astros_api/src/models/enums.ts`; receivers `astros_vue/src/composables/useWebsocket.ts` and `astros_vue/src/stores/firmware.ts` (all in AstrOs.Server).

## Reserved enum ranges

| Range | Owner | Notes |
|---|---|---|
| `SerialMessageType` 30–40 | This contract | `FW_*` messages, table A below. Last existing entry on Server: `SERVO_TEST_ACK = 22`; gap 23–29 reserved for in-flight non-OTA additions. |
| `AstrOsPacketType OTA_*` block | This contract | New packet types listed in table B below. Append to the existing enum; do not renumber existing entries. |

When extending either enum, **append** — never reorder existing entries. Both repos must update their copy of this file in lockstep.

## Shared values

| Item | Value | Notes |
|---|---|---|
| Image hash | SHA-256, hex-encoded as 64 lowercase chars | Computed by server over the full `.bin`; verified at master (after SD landing) and at each padawan (after `esp_ota_end`). |
| Frame CRC | CRC-16/CCITT-FALSE (poly `0x1021`, init `0xFFFF`, no input/output reflection, no XOR-out) | Per data frame. **Serial scope** (`FW_CHUNK`): over the decoded payload bytes. **ESP-NOW scope** (`OTA_DATA`): over `[transfer-id .. payload bytes]`. NOT `esp_crc16_le` — that helper is CRC-16/CCITT (reflected, init=0) and produces different output. The canonical PURE implementation is `AstrOsBulkTransport::crc16_ccitt_false`; equivalent ESP-IDF form is `~esp_rom_crc16_be((uint16_t)~0xFFFF, buf, len)`. Canonical check vector: `"123456789"` → `0x29B1`. |
| Serial chunk size | 4096 bytes (decoded) | Base64-encoded in the wire form, ≈ 5.5 KB per `FW_CHUNK` line at 115200 baud (~0.5 s transit). |
| ESP-NOW chunk size | 128 bytes | Per `OTA_DATA` frame; 1.2 MB image ≈ 9400 frames per padawan. |
| Serial sliding window | 16 frames | Inflight bytes ≈ 64 KB. |
| ESP-NOW sliding window | 8 frames | Inflight bytes ≈ 1 KB. |

## Stage enum (shared)

Master emits these in `FW_PROGRESS.stage` (table A). Server forwards them to the UI via `flashControllerUpdate`. Both sides must agree on the spelling.

```
QUEUED | UPLOADING_TO_MASTER | SENDING | VERIFYING | FLASHING | REBOOTING | VERSION_CONFIRMED | FAILED
```

**Stage definitions:**

- **QUEUED** — Job enqueued by server, awaiting master dispatch.
- **UPLOADING_TO_MASTER** — Master receiving chunks from server over serial.
- **SENDING** — Master pushing image to padawan via ESP-NOW.
- **VERIFYING** — Padawan has written all chunks; awaiting `esp_ota_end` hash verification.
- **FLASHING** — Padawan has completed verification and is in the pre-flash delay window. PR set 2: padawan calls `esp_ota_set_boot_partition`. M4: padawan reports `FLASH_NOT_IMPLEMENTED` placeholder via the new `OTA_FLASH_RESULT` message (firmware-side wire format, separate from this serial protocol).
- **REBOOTING** — Padawan rebooting; master polling for version heartbeat.
- **VERSION_CONFIRMED** — Padawan heartbeat received with new version; flash successful.
- **FAILED** — Transfer, write, hash, or reboot failure.

> **FINALIZING** is a **server-internal** stage and is intentionally absent from
> the wire enum above — the master never emits it in `FW_PROGRESS.stage`. The
> server synthesizes it from a `PENDING` `FW_DEPLOY_DONE` row (master self-flash)
> and holds the deploy open until the master's post-reboot heartbeat confirms
> the new version. See the `FW_DEPLOY_DONE` payload notes below.

## A. Server ↔ Master (serial)

Existing framing is unchanged: `[type(int)][RS][validator-string][RS][msg-id][GS][payload]\n` with `RS=0x1E`, `US=0x1F`, `GS=0x1D`. Chunk payloads are base64-encoded because the line-delimited framing breaks on raw binary.

### Message types

| Value | Name | Direction | Purpose |
|---|---|---|---|
| 30 | `FW_TRANSFER_BEGIN` | server → master | Announce job: targets, total size, expected SHA-256, chunk size. |
| 31 | `FW_TRANSFER_BEGIN_ACK` | master → server | Ready or reject (e.g. SD full). |
| 32 | `FW_CHUNK` | server → master | One frame of base64-encoded bytes with seq + CRC-16. |
| 33 | `FW_CHUNK_ACK` | master → server | Cumulative ACK with `next-expected-seq` and `window-remaining`. |
| 34 | `FW_CHUNK_NAK` | master → server | Reject (CRC \| SIZE \| OUT_OF_ORDER \| FLASH_FULL) with `last-good-seq` and `next-expected-seq`. |
| 35 | `FW_TRANSFER_END` | server → master | End-of-stream + final SHA-256. |
| 36 | `FW_TRANSFER_END_ACK` | master → server | `OK` / `HASH_MISMATCH` / `IO_ERROR` + computed hash. |
| 37 | `FW_DEPLOY_BEGIN` | server → master | Push staged SD copy to listed controllers, in given order. |
| 38 | `FW_PROGRESS` | master → server (unsolicited) | Per-controller, per-stage update. |
| 39 | `FW_DEPLOY_DONE` | master → server | All targets attempted; final per-controller report. |
| 40 | `FW_BACKPRESSURE` | master → server | Pause / resume sender. |

### Payload field layouts

`US` separates fields; `RS` separates repeated groups.

```
FW_TRANSFER_BEGIN:    transfer-id<US>total-size<US>sha256-hex<US>chunk-size<US>target-list
                      target-list = controllerId[RS]controllerId[RS]...
                                    "master" included means master self-flashes last
FW_TRANSFER_BEGIN_ACK: transfer-id<US>status
                      status = "OK" on success; otherwise a snake_case rejection
                      code (e.g., "sd_full", "busy", "unsupported_version")
FW_CHUNK:             transfer-id<US>seq<US>payload-len<US>base64-bytes<US>crc16-hex
FW_CHUNK_ACK:         transfer-id<US>highest-contiguous-seq<US>next-expected-seq<US>window-remaining
FW_CHUNK_NAK:         transfer-id<US>last-good-seq<US>next-expected-seq<US>reason-code
                      reason-code = CRC | SIZE | OUT_OF_ORDER | FLASH_FULL
                      next-expected-seq disambiguates the first-chunk NAK:
                      last-good-seq=0 alone cannot distinguish "seq 0
                      committed, want seq 1" from "nothing committed,
                      want seq 0". next-expected-seq says which seq the
                      sender must resend next, unambiguously.
FW_TRANSFER_END:      transfer-id<US>total-chunks<US>final-sha256-hex
FW_TRANSFER_END_ACK:  transfer-id<US>OK|HASH_MISMATCH|IO_ERROR<US>computed-sha256-hex
FW_DEPLOY_BEGIN:      transfer-id<US>order-list   // ordered ids, padawans first, master last
FW_PROGRESS:          transfer-id<US>controller-id<US>stage<US>bytes-sent<US>total-bytes<US>detail
                      stage value: see "Stage enum" above
FW_DEPLOY_DONE:       transfer-id<US>per-controller-result-list
                      result = controllerId<US>OK|FAILED|PENDING<US>finalVersion<US>errorOrEmpty (RS-separated)
                      PENDING is emitted ONLY for the master self-flash success
                      row (AstrOs.ESP Phase C). The master writes its inactive
                      partition, emits FW_DEPLOY_DONE with master=PENDING,
                      then reboots. finalVersion MUST be empty on PENDING
                      rows; errorOrEmpty carries a firmware-domain marker
                      ("awaiting_post_reboot_version"). The server holds the
                      deploy open in Finalizing until either the master's
                      post-reboot POLL_ACK arrives with a matching version
                      (PENDING → VersionConfirmed) or a 90s safety timer
                      fires (PENDING → FAILED("post_reboot_timeout")).
FW_BACKPRESSURE:      transfer-id<US>PAUSE|RESUME<US>reason
```

### Timing

- Per-frame ACK timeout: **1500 ms**, up to 3 retries.
- Whole-transfer watchdog: **5 minutes**.

### Happy path (Body + Core + Dome all selected)

```
Server                                Master
  |--FW_TRANSFER_BEGIN------------------>|     (open SD file)
  |<-FW_TRANSFER_BEGIN_ACK----------------|
  |--FW_CHUNK seq=0..N (sliding window)-->|     (write to SD, update streaming SHA)
  |<-FW_CHUNK_ACK ...---------------------|
  |--FW_TRANSFER_END--------------------->|     (verify SD hash)
  |<-FW_TRANSFER_END_ACK OK---------------|
  |--FW_DEPLOY_BEGIN order=core,dome,master->|
  |<-FW_PROGRESS core SENDING...----------|
  |<-FW_PROGRESS core VERIFYING-----------|
  |<-FW_PROGRESS core REBOOTING-----------|
  |<-FW_PROGRESS core VERSION_CONFIRMED---|     (master saw new version in heartbeat)
  |<-FW_PROGRESS dome ...same sequence----|
  |<-FW_PROGRESS master REBOOTING---------|     (master flashes self last)
  |<-FW_DEPLOY_DONE all=OK----------------|     (sent BEFORE master commits + reboots)
  |<-(silence ~8s while master reboots)---|
  |<-(POLL_ACK heartbeat: master version=target)
                                                Server holds the JobLock until this heartbeat.
```

### Failure modes

- CRC fail → `FW_CHUNK_NAK` with `last-good-seq` and `next-expected-seq` → server resumes from `next-expected-seq` (do NOT compute as `last-good-seq + 1`; that breaks on first-chunk NAK).
- Hash mismatch at end → `FW_TRANSFER_END_ACK HASH_MISMATCH` → server retries the whole transfer once, then fails the job.
- SD full → `FW_TRANSFER_BEGIN_ACK` rejects → fail job fast.
- Padawan unreachable / reboot timeout → master moves to next padawan, marks the failed one in `FW_DEPLOY_DONE`. ("Continue past failures" decision.)

## B. Master ↔ Padawan (ESP-NOW)

Constraint: 250-byte ESP-NOW frame. Existing per-frame overhead leaves ≈150 bytes usable after CRC + seq fields. Frames are **binary packed structs**, not US/RS-delimited — every byte matters.

### Message types

| Name | Direction | Purpose |
|---|---|---|
| `OTA_BEGIN` | master → padawan | Announce: transfer-id, total size, SHA-256, chunk-size. |
| `OTA_BEGIN_ACK` / `OTA_BEGIN_NAK` | padawan → master | `esp_ota_begin` succeeded / no free OTA slot. |
| `OTA_DATA` | master → padawan | One chunk: transfer-id, seq, len, CRC-16, payload. |
| `OTA_DATA_ACK` / `OTA_DATA_NAK` | padawan → master | Per-frame ACK with `next-expected-seq`, `window-remaining`. |
| `OTA_END` | master → padawan | End-of-stream + final SHA-256. |
| `OTA_END_ACK` | padawan → master | `OK` / `HASH_MISMATCH` / `WRITE_ERROR` + computed hash. |
| `OTA_COMMIT` | master → padawan | `esp_ota_set_boot_partition` + reboot. |
| `OTA_COMMIT_ACK` | padawan → master | About to reboot. (No post-reboot message; heartbeat carries the new version.) |
| `OTA_FLASH_RESULT` | padawan → master | Emitted after `OTA_END_ACK OK` during the FLASHING stage delay. Status of `esp_ota_set_boot_partition`. (M4: placeholder `FLASH_NOT_IMPLEMENTED`; PR set 2: real boot-partition semantics.) |

### Frame layouts

Binary, fixed-offset, little-endian unless noted:

```
OTA_BEGIN payload (≈40 bytes):
  uint8  transfer-id
  uint32 total-size
  uint16 chunk-size            // recommend 128 bytes per OTA_DATA
  uint32 total-chunks
  uint8[32] sha256-expected
  uint8  flags                 // bit0=enable-psram-buffer; rest reserved

OTA_DATA payload (≈148 bytes):
  uint8  transfer-id
  uint32 seq
  uint16 payload-len
  uint16 crc16-ccitt           // poly 0x1021, init 0xFFFF; over [transfer-id..payload]
  uint8  payload[chunk-size]

OTA_DATA_ACK / OTA_DATA_NAK:
  uint8  transfer-id
  uint32 highest-contiguous-seq
  uint32 next-expected-seq
  uint8  window-remaining      // backpressure
  uint8  reason-code           // 0 on ACK; CRC|WRITE|OUT_OF_ORDER|HEAP on NAK

OTA_END payload:                { uint8 transfer-id; uint32 total-chunks-sent; uint8[32] sha256-final; }
OTA_END_ACK payload:            { uint8 transfer-id; uint8 status; uint8[32] sha256-computed; }
OTA_COMMIT payload:             { uint8 transfer-id; }
OTA_COMMIT_ACK payload:         { uint8 transfer-id; uint8 rebooting; }   // rebooting = 1

OTA_FLASH_RESULT payload (66 bytes):
  uint8  transfer-id
  uint8  status                  // 0=OK, 1=FLASH_NOT_IMPLEMENTED (M4), 2=FAILED
  uint8  reason-len              // [0, 63]
  uint8  reason[63]              // snake_case reason string, NOT NUL-terminated;
                                 //   readers must consume exactly reason-len bytes
```

### Timing

- Per-frame ACK timeout: **400 ms**, up to 3 retries.
- `OTA_BEGIN_ACK` timeout: **2 s** (padawan may erase a partition).
- `OTA_END_ACK` timeout: **5 s** (full SHA-256 over 1.2 MB on ESP32 ≈ 1–3 s).
- Inter-padawan idle: **0 ms**.
- Post-`OTA_COMMIT` heartbeat poll: master polls padawan's heartbeat for `version === target` for **up to 15 s** before declaring `VERSION_CONFIRMED` or `FAILED detail=reboot_timeout`.

### Happy path (one padawan)

**M4 variant (with OTA_FLASH_RESULT placeholder):**

```
Master                                 Padawan
  |--OTA_BEGIN--------------------------->|   esp_ota_begin(inactive_part)
  |<-OTA_BEGIN_ACK------------------------|
  |--OTA_DATA seq=0..7------------------->|   esp_ota_write each
  |<-OTA_DATA_ACK next=8 win=8------------|
  |     ... (sliding window) ...          |
  |--OTA_END------------------------------>|   esp_ota_end + sha256 verify
  |<-OTA_END_ACK OK------------------------|   (FLASHING stage: 2s delay)
  |<-OTA_FLASH_RESULT status=1------------|   FLASH_NOT_IMPLEMENTED (M4 placeholder)
  |  (no OTA_COMMIT in M4)                 |
  |<-(POLL_ACK heartbeat)-----------------|   Version unchanged; flash marked FAILED
  master records FAILED, moves to next padawan
```

**PR set 2 variant (with real boot-partition semantics):**

```
Master                                 Padawan
  |--OTA_BEGIN--------------------------->|   esp_ota_begin(inactive_part)
  |<-OTA_BEGIN_ACK------------------------|
  |--OTA_DATA seq=0..7------------------->|   esp_ota_write each
  |<-OTA_DATA_ACK next=8 win=8------------|
  |     ... (sliding window) ...          |
  |--OTA_END------------------------------>|   esp_ota_end + sha256 verify
  |<-OTA_END_ACK OK------------------------|   (FLASHING stage: 2s delay)
  |<-OTA_FLASH_RESULT status=0------------|   OK (esp_ota_set_boot_partition succeeded)
  |  (master will poll for reboot)         |
  |<-(POLL_ACK heartbeat: version=target)---|
  master records VERSION_CONFIRMED, moves to next padawan
```

### Failure modes

- v1: abort the failing padawan and move on. Wire format leaves room for resume-from-seq-N (`next-expected-seq` field) but it is not implemented in v1.
- `OTA_END_ACK HASH_MISMATCH`: padawan refuses the commit; partition stays bootable on the previous image.
- Reboot watchdog: padawan boots into new firmware, must call `esp_ota_mark_app_valid_cancel_rollback` on first successful POLL_ACK back to master. Otherwise the bootloader auto-rolls back on next boot.

## C. Animation script commands (Server → ESP, inside `DEPLOY_SCRIPT`)

Added 2026-10-22 for random span events (spec: AstrOs.Server `.docs/specs/20261022-0748-random-span-events-design.md`). Types 0–5 are documented here as they already exist. Types 6 and 7 are new.

Type 6 grew to 14 fields on 2026-12-09, before any release carried it (spec: AstrOs.Server `.docs/specs/20261209-0745-random-span-speed-range-design.md`).

### Grammar

- A controller's script is one string: commands separated by `;`, fields within a command separated by `|`. There is no trailing `;`. All fields in types 6 and 7 are base-10 integers.
- Field 0 is the command type. Field 1 is the **delta**: the milliseconds to wait *after* dispatching this command before the next one. It is not an absolute time. Only the last command of a same-time group, in wire order, carries the delta; the others carry `0` and come first, so the whole group dispatches before the wait. The firmware floors every delta at 10 ms.
- The server pads every controller's script with type-0 buffer commands at t = 0 and at the script's end, so all controllers finish together. The script's end is the latest event start **or random-span end** across all controllers.
- **Unknown types:** firmware skips a command whose type it doesn't know, but still waits out its delta. Builds before ESP T-009 therefore drop types 6/7 and keep the rest of the script on time.

| Type | Name (Server `CommandType` / ESP `MODULE_TYPE`) | Fields |
|---|---|---|
| 0 | `none` / `NONE` | `0\|delta\|0` |
| 1 | `maestro` / `MAESTRO` | `1\|delta\|maestroIdx\|channel\|position\|speed\|accel` |
| 2 | `i2c` / `I2C` | `2\|delta\|i2cAddr\|message` |
| 3 | `genericSerial` / `GENERIC_SERIAL` | `3\|delta\|uartCh\|baud\|value` |
| 4 | `kangaroo` / `KANGAROO` | `4\|delta\|uartCh\|baud\|ch\|action\|speed\|position` |
| 5 | `gpio` / `GPIO` | `5\|delta\|gpioChannel\|0 or 1` |
| 6 | `maestroRandom` / `MAESTRO_RANDOM` | `6\|delta\|maestroIdx\|channel\|spanMs\|minGapMs\|maxGapMs\|minPos\|maxPos\|minMove\|maxMove\|minSpeed\|maxSpeed\|accel` (14 fields) |
| 7 | `gpioRandom` / `GPIO_RANDOM` | `7\|delta\|gpioChannel\|spanMs\|minGapMs\|maxGapMs` (6 fields) |

When extending this table, **append**. Never renumber.

### Types 6 and 7: random spans

- **When it's sent:** a random span is sent once, at its start time. `spanMs` is the span's length. The firmware makes the first change at the start, then one change after each gap. It issues no change at or after `start + spanMs`. An event at exactly the span's end time is dispatched normally and wins.
- **Type 6, servo channel:** moves to a random position. Positions and moves are integer percents of the channel's configured µs range, before inversion, the same as type 1. `maxMove` = `0` means "no max". The server always sends `accel` as `0`.
- **Type 6, digital channel** (Maestro channel with `isServo = false`): toggles between 500 µs and 2500 µs. The server sends `minPos`, `maxPos`, `minMove`, `maxMove`, `minSpeed`, `maxSpeed` and `accel` as `0`, and firmware ignores them.
- **Type 7:** toggles an ESP GPIO channel.
- **Valid values.** The firmware rejects a command that breaks any of these, logs it, and skips it; its delta still applies. The server skips an invalid span the same way, replacing it with a type-0 command that carries the same delta. Before validating, the server rounds `spanMs`, `minGapMs` and `maxGapMs` to whole milliseconds (seconds × 1000 isn't exact in floating point). Every other field must already be an integer.
  - all spans:
    - `maestroIdx`, `channel` and `gpioChannel` ≥ 0
    - `spanMs ≥ minGapMs`
    - `maxGapMs ≥ minGapMs`
    - `minGapMs ≥ 20` (digital and GPIO)
  - servo channels only:
    - `minGapMs ≥ 100`
    - `0 ≤ minPos < maxPos ≤ 100`
    - `1 ≤ minMove ≤ maxPos − minPos`
    - `maxMove = 0`, or `minMove ≤ maxMove ≤ maxPos − minPos`
    - `minSpeed = maxSpeed = 0` (unlimited), or `1 ≤ minSpeed ≤ maxSpeed ≤ 255`
    - `0 ≤ accel ≤ 255`
- **Servo move rule** (firmware):
  - **Direction:** room up is `maxPos − current` and room down is `current − minPos`. If neither has room for `minMove` (possible only when `minMove > (maxPos − minPos) / 2`), the move goes to the farther limit, `maxPos` or `minPos`, and a tie picks at random. That move is shorter than `minMove`, and the next one starts from the limit, where the whole range is room. Otherwise, if only one direction has room for `minMove`, the move takes it. Otherwise, if the current position ≤ `minPos + minMove`, move up; if it is ≥ `maxPos − minMove`, move down; otherwise pick a random direction.
  - **Size:** uniform between `minMove` and `min(maxMove, room left in that direction)`. With no max, the bound is the room left.
  - **Speed:** each move's speed is a uniform whole number in `[minSpeed, maxSpeed]`, drawn after the target and before the gap. `minSpeed = maxSpeed` draws nothing and uses that speed. The move and its travel estimate both use the drawn speed.
  - **Clamp:** the result is clamped to `[minPos, maxPos]`.
  - **Starting outside the range:** if the current position is outside `[minPos, maxPos]` at the start, the first move goes to a uniform random position inside the range.
  - **Gap after each move:** the larger of a uniform draw in `[minGapMs, maxGapMs]` and the estimated travel time for that move at its drawn speed.
- **GPIO and digital toggle:** each change flips the output. Gaps are a uniform draw in `[minGapMs, maxGapMs]`, never stretched.
- **Stopping:**
  - Panic and config reload stop every active span.
  - A new span on the same channel replaces the old one.
  - Manual commands (`RUN_COMMAND`, `SERVO_TEST`) do not stop a span.

## D. Module config (Server → ESP, inside `DEPLOY_CONFIG`)

Added 2026-11-22 for per-channel servo release times (spec: AstrOs.Server `.docs/specs/20261122-0847-per-channel-servo-release-design.md`). The format before field 8 already existed and is documented here as it stands.

### Grammar

- One controller's config is one string: sections separated by `;`, and each section's parts separated by `@`. There is no trailing `;`. Every number is base 10.
- The first part of a section is its module type number, which firmware reads as an integer. It must be numeric: a non-numeric type aborts on firmware built without exceptions.
- **Unknown section types:** firmware skips a section whose type it doesn't know. Verified back to v1.2.0 (`saveModuleConfigs`, `default: break`).

| Type | Section | Parts |
|---|---|---|
| 5 | onboard GPIO | `5@<level>\|<level>\|…`, one `0`/`1` per GPIO channel in channel order (`1` = default high; a disabled channel sends `0`) |
| 1 | Maestro module | `1@<idx>:<uartChannel>:<baud>@<entry>\|<entry>\|…`, one section per Maestro module; `idx` is the module's id in script commands (§ C `maestroIdx`) |

### Maestro channel entry

`id:enabled:isServo:minPos:maxPos:home:inverted:releaseMs`

| # | Field | Values |
|---|---|---|
| 1 | `id` | channel number, ≥ 0 |
| 2 | `enabled` | `0` / `1` |
| 3 | `isServo` | `1` servo, `0` digital |
| 4–6 | `minPos`, `maxPos`, `home` | µs |
| 7 | `inverted` | `0` / `1` |
| 8 | `releaseMs` | the minimum time a servo channel stays powered after a move, in whole ms; the server sends 1000–120000; digital channels ignore it |

- **Release rule:** a servo channel powers off at max(`releaseMs`, modeled travel + 10 %).
- **Disabled (`enabled` 0), firmware ≥ 1.3.0:** script commands and `RUN_COMMAND` for the channel are ignored, with one warning per channel per config load; homing, panic and random spans skip it; `SERVO_TEST` still moves it, and a servo it moved still releases on its deadline. A reload that leaves a channel a disabled digital output drives it once to its off level (500 µs, or 2500 µs when inverted), with no pre-position frame, if a command or `SERVO_TEST` drove it as an output since the previous reload; the controller forgets that across a reboot. If the frame can't be queued, the next reload tries again. A driven output the reload makes a disabled servo gets one off (target 0) instead.
- **Firmware ≥ 1.3.0:**
  - Accepts 7 or more fields. With 7 fields, `releaseMs` is 5000.
  - An 8th field that isn't a whole number in 1000–120000 keeps the channel, with `releaseMs` 5000 and a warning.
  - Fields after the 8th are ignored, and the channel is kept.
  - An entry with fewer than 7 fields, or a bad required field, is dropped, as before.
- **Firmware < 1.3.0 drops every entry that doesn't have exactly 7 fields.** The server therefore sends config only to controllers reporting firmware ≥ 1.3.0 (its config-sync gate), and it always sends 8 fields.
- Firmware stores the entries unchanged on the SD card (`/sdcard/maestro/<idx>.cfg`) and re-parses them at boot and on every config reload. A controller rolled back to 1.2.x after a 1.3.0 sync drops its Maestro channels until it is reflashed.
- **Adding a field:** append it. A new field still needs the server to gate on the firmware version that understands it, so the setting isn't silently ignored.

## How to amend this document

1. Edit the file in **both** repos in coordinated commits or PRs that reference each other.
2. When extending either enum, **append** new values — never reorder existing entries.
3. Note the cross-repo commit hash in the PR description so reviewers can verify the two copies match.
4. Sub-project plans that reference enum names from this file must be reviewed for compatibility.
