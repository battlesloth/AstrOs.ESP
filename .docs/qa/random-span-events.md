# QA: Random span events

This plan covers script commands 6 (`MAESTRO_RANDOM`) and 7 (`GPIO_RANDOM`). Each is sent once, at a span's start. The controller then improvises toggles or servo moves until `start + spanMs`. The grammar and valid ranges are in `.docs/protocol.md` § C. The design is AstrOs.Server `.docs/specs/20261022-0748-random-span-events-design.md`.

The feature lands in these tasks:

- **T-007, parsers.** Native tests only. Nothing dispatches types 6 and 7 yet; firmware skips them and keeps their delta.
- **T-008, move math and span table.** Native tests only.
- **T-009, runtime.** The random-effects task and the panic/reload hooks. Bench cases are added here.
- **T-013, a min move up to the whole range.** Where neither direction has room for the min move, the servo goes to the farther limit. Native tests and bench case 12.
- **T-014, a speed range.** Type 6 grows to 14 fields (`…|maxMove|minSpeed|maxSpeed|accel`), and each servo move draws its own speed from the range. Native tests and bench case 13.

## Preconditions

- **Firmware:**
  - For native coverage: `pio test -e test` is green.
  - For bench cases: built from a branch that contains T-009. With an AstrOs.Server that has its T-032, every board needs T-014 (see Bench preconditions).
- **Server:** AstrOs.Server with its T-007 and T-008, so a script can carry a span. Spans are made in the scripter's dialogs (AstrOs.Server T-022) or planted by SQL (AstrOs.Server QA case 8). On T-014 firmware the Maestro cases need its T-032.
- **Hardware:** a master with a Maestro wired to at least one servo and one digital output (an LED), plus one ESP GPIO with an LED. Bench cases that cover padawans need one padawan with the same wiring.
- **Logging:** a serial monitor on the master (`pio device monitor -e metro_s3`). For bench cases, built with `PLATFORMIO_BUILD_FLAGS="-D ASTROS_VERBOSE_COMMANDS"` (T-011): without it the per-command lines (`… command val`, `Sending Command` (GPIO, I2C), `Queueing servo command`, `Setting servo …`, `I2C Command received on queue`) are compiled out.

## Parser (T-007): native coverage

`test/test_native/astros_random_commands_tests.cpp` covers parsing and the firmware-side rejects:

- valid type 6 and type 7 strings parse field by field (every field distinct, so a swapped index shows)
- `maxMove 0` means "no max"; a negative `maxMove` is rejected
- **accepted boundaries:** `minGapMs` 20, `maxGapMs == minGapMs`, `spanMs == minGapMs`, a span shorter than `maxGapMs`, module 0 and channel 0 (both parsers)
- **`FIELD_COUNT` rejects:**
  - wrong field counts (13 or 15 fields for type 6; 5 or 7 for type 7; an empty string)
  - a 13-field type 6, the shape a script uploaded before T-014 carries
  - a type field that isn't this parser's, checked before the other fields
- **`NOT_A_NUMBER` rejects:** empty fields, non-numeric fields, int overflow in both directions, and these non-plain forms: a leading or trailing space, a leading `+`, a lone `-`, an embedded NUL. (Leading zeros and `-0` are accepted.)
- **`OUT_OF_RANGE` rejects:**
  - a negative module or channel
  - `minGapMs < 20`
  - `maxGapMs < minGapMs`
  - `spanMs < minGapMs`
- **on every error**, the result's command names no real target (module and channel are -1)
- servo-field boundaries (`RandomServoFieldsValid`):
  - `0 ≤ minPos < maxPos ≤ 100`, including extreme values that would overflow the range arithmetic
  - `minMove` from 1 up to the whole position range, and not one past it (even and odd ranges; T-013)
  - `maxMove` from `minMove` up to the full range
  - `minGapMs ≥ 100`
  - the speed rule (T-014): `minSpeed = maxSpeed = 0` (unlimited), or `1 ≤ minSpeed ≤ maxSpeed ≤ 255`; 0 mixed with a non-zero value, min above max, and values outside 0–255 are refused
  - acceleration 0–255
  - it also re-checks the parser's rules, so a `true` stands on its own
- a digital channel's zeroed fields parse, but never pass the servo check
- `RandomParseErrorName` gives every error a distinct name
- `AnimationCommand` maps `6|…` and `7|…` to the new types, and its duration is the delta, not the span
- the animation engine hands each command to the dispatcher with its delta and the full command string

Overflow checks behave the same on the device and the native host: fields are parsed as 64-bit `long long` on both, then bounded to `int`. A `static_assert` keeps the parse wider than `int`, so narrowing it would fail the board builds.

There are no bench cases for T-007 alone. On hardware it behaves like the previous firmware: types 6 and 7 are skipped, and the rest of the script plays on time.

Malformed commands aren't bench-tested at any stage. AstrOs.Server T-008 rounds span and gap values to whole milliseconds and skips invalid spans before they're sent (§ C); these native tests cover the firmware rejects. Unrounded, a float such as `2009.9999999999998` would be rejected here as `NOT_A_NUMBER`.

## Move rule and span table (T-008): native coverage

`test/test_native/astros_random_effects_tests.cpp` covers every random decision, with a scripted RNG (exact draws) or a seeded one (property loops):

- **draws:** `UniformInt` is inclusive at both ends, works across the full `int` range, and returns `lo` without drawing when `hi <= lo`; `NextGapMs` draws over `minGapMs..maxGapMs`
- **servo move rule (§ C):**
  - forced up at `minPos` and at `minPos + minMove`; forced down at `maxPos` and at `maxPos − minMove`; neither consumes a direction draw
  - in between, including the first positions past each forced band, the draw's parity picks the direction
  - the size is bounded by the room in that direction (`maxMove 0`), by `maxMove`, and by the room when it is smaller than `maxMove`
  - a position outside the range jumps to a uniform position inside it, ignoring `minMove`
  - **a min move past half the range (T-013):**
    - where neither direction has room for `minMove`, the move goes to the farther limit with no size draw, from either side of the centre and on an off-centre range
    - an exact tie takes one draw, and its parity picks the limit, the same parity that picks the random direction
    - `minPos + minMove` goes down and `maxPos − minMove` up, since only one direction has room
    - at exactly half, the centre has room both ways (room equal to `minMove` counts), so it is forced up with no draw, as below half
    - fields past § C (`minMove` more than the range) land on the farther limit, never outside it
  - 10,000 seeded moves for each of four configurations (including the exact half-range edge) stay in range, move at least `minMove` and at most `maxMove`
  - 10,000 seeded moves for each of six past-half configurations (up to `minMove` equal to the range), each starting in the no-room band: the first move lands on a limit, every later one moves at least `minMove`, and none passes `maxMove`
- **travel stretch:**
  - `MoveTravelMs` runs `WorstCaseTravelMs`'s Maestro model at the move's distance. It equals `WorstCaseTravelMs` at 3000 µs for every speed and acceleration (out-of-range values clamp the same way), and is linear at accel 0
  - with acceleration it isn't linear: the shape that never reaches the speed cap grows with √distance (200 µs at speed 0, accel 5 is 716 ms, where linear scaling gives 185), and the shape that does reach it keeps its full ramps; the two shapes meet at the boundary (within 1 ms after rounding up), and the boundary itself counts as the second shape
  - it saturates instead of overflowing, and large distances with acceleration compute in 64 bits
  - a servo span's next change waits for the larger of the drawn gap and the move's travel, in either direction, with and without acceleration, with the distance computed in 64 bits as `floor(|Δpct| × rangeUs / 100) + 1` µs, which is never short of what `GetRelativeRequestedPosition` maps (checked for every forced 1 % and 10 % move on eight channel ranges, plain and inverted); `rangeUs <= 0` disables the stretch; a span starting outside its range measures its first move from where it actually is
- **`PercentFromPosition`:** round-trips `GetRelativeRequestedPosition` within ±1 %, plain and inverted (undoing MaestroModule's `100 − p`), on full and trimmed channels; clamps to 0–100; a channel with `maxUs <= minUs` reads as 0 (100 inverted)
- **span table:**
  - the first change is at the start; toggles alternate from the initial level; servo changes carry the target, the move's drawn speed and the acceleration, and each move starts from the last target
  - gaps are drawn for every change, toggle and servo; a servo change draws direction, size, speed, then gap (T-014). Min speed = max speed takes no draw, so a fixed-speed span draws exactly what it did before T-014; a real range takes one draw per move, and a seeded run stays inside it and reaches both ends
  - the travel stretch uses the move's drawn speed: a drawn speed of 1 stretches the gap to the travel at speed 1
  - the next change is scheduled from when the pass ran, so a late pass never causes a burst of catch-up changes
  - a span with the same key (type, module, channel) replaces the old one, even behind a free slot or when the table is full, and starts from its own initial position; a key that differs in any of type, module or channel makes a new span
  - a full table rejects a new key and leaves every span running; a span that ends frees its slot
  - `Start` rejects `minGapMs < 20`, `maxGapMs < minGapMs` and `spanMs < minGapMs`, leaving the table unchanged; each rule reads the right field (a span shorter than its max gap is valid), and the table accepts exactly the gap triples T-007's parser accepts
  - `Collect` appends to the caller's vector, and the table can't be copied (a copy would fork the schedule)
  - no change at or after `deadline − 20 ms`: a late pass inside the guard drops the span with no change, and a span whose next change would land inside it is dropped right after emitting
  - `MsUntilNext`, `Clear`, and a span that crosses the `uint32` millisecond wrap, including a check made just before the wrap while the next change is due after it

T-008 adds no bench cases either: nothing on the controller calls the table until T-009.

## Runtime (T-009): native coverage

`test/test_native/astros_random_span_admission_tests.cpp` covers the random-effects task's pure decisions (`RandomSpanAdmission.hpp`):

- **building a span from a Maestro command and the channel's snapshot:**
  - a servo copies every field (min and max speed included), takes `rangeUs` from the *channel's* µs range (not the span's percents), and starts from `PercentFromPosition(lastPos)`, inversion undone (20 % plain is 80 % inverted)
  - a digital channel starts from `lastPos >= 1500` (2500, 1500 high; 1499, 500, 0 low) and leaves every servo field zero, even when the command carries some; any one non-zero servo field (min speed or max speed alone included) flags the config mismatch, and the span still runs as a toggle
  - rejects, in order: disabled channel (servo and digital); servo with `maxPos <= minPos` (1 µs of range is accepted; reported before any field check); a digital span on a servo channel (positions and moves all 0, whatever speed and accel say); invalid servo fields (one non-zero position or move is "invalid", not "mismatch"); a span of 20 ms or less (the end guard), Maestro and GPIO
- **GPIO:** key `{GPIO_RANDOM, 0, channel}`, starting from the level `GpioModule` last set
- **too late:** a span dispatched at 1000 for 5000 ms is accepted until 5979 and rejected from 5980; the same across the `uint32` wrap
- **clear fence:** fences nothing before the first clear; fences a dispatch at or before the latest clear, wrap-safe; keeps a clear for 2^30 ms and then forgets it, so a span dispatched 2^31 ms after a clear isn't read as "before" it
- **change strings:** servo `1|0|m|ch|pct|speed|accel`, digital `1|0|m|ch|2500 or 500|0|0`, GPIO `5|0|ch|1 or 0`; each round-trips through the real `MaestroCommand` / `GpioCommand` parsers the queue consumers use; a non-span type or a buffer too small returns 0 (never a truncated command); the longest possible string fits `SPAN_CHANGE_MAX_LEN`
- **dropped-change log throttle:** logs a span's first drop only; keys differ by type, module and channel; a reset (new span on the key) logs again; a full throttle still logs a new key and forgets the oldest; capacity 0 logs every drop
- **ms → ticks:** rounds up (1–10 ms is 1 tick at 100 Hz) without overflowing
- **change-queue share:** random changes may fill at most half of a change queue (10 of 20, 5 of 10, 3 of 5); a zero-depth queue has no room
- **send-time expiry:** every change carries its span's end (`Collect` stamps it); `SpanChangeExpired` refuses a change from `deadline − 20 ms` on, the same boundary `Collect` uses, wrap-safe. The random task re-checks it with a fresh clock just before each send

28 mutations of `RandomSpanAdmission.cpp` (2026-10-30), each caught by a test.

## Runtime (T-009): bench cases

### Bench preconditions

- Firmware from a branch with T-009 on the master (and on the padawan for case 9), built with `PLATFORMIO_BUILD_FLAGS="-D ASTROS_VERBOSE_COMMANDS"` (T-011): without it the per-command lines (`… command val`, `Sending Command` (GPIO, I2C), `Queueing servo command`, `Setting servo …`, `I2C Command received on queue`) are compiled out. Monitor the master with `pio device monitor -e metro_s3`.
- AstrOs.Server with its T-007, T-008 and T-009. With T-014 firmware, every Maestro random-span case (2–13) needs AstrOs.Server with its T-032, and case 9's padawan needs T-014 too: an older server sends the 13-field type 6, which T-014 skips. The reverse also fails: a board on firmware before T-014 skips every 14-field type 6 a T-032 server sends, digital toggles included. Flash every board with T-014 firmware before running these cases. Insert span rows by hand with the SQL shape in AstrOs.Server `.docs/qa/random-span-events.md` case 8 (GPIO span: `module_type 3`, `module_sub_type 301`; Maestro span: `module_type 1`, `module_sub_type 104`, data JSON with `channel`, gaps, positions, moves, `"minSpeed":…,"maxSpeed":…` (since AstrOs.Server T-032, in place of `"speed":…,"acceleration":…`; a row in the old shape is skipped at upload as `ParametersInvalid`)). Set `scripts.duration_ds` to the latest span end, and keep every span within `0 ≤ time < end_time ≤ 6000`. Deploy the script to the controllers, then run it.
- Re-upload every script after flashing. One uploaded before T-014 holds 13-field type-6 commands, which this firmware logs and skips (`Random span skipped (parse FIELD_COUNT): 6|…`).
- Useful log lines (master console):
  - `Random span command val: 6|…` / `7|…`: the dispatch loop handed the span over
  - `Random span started: GPIO ch C, N ms, gaps A-B ms` / `Maestro M ch C servo, N ms, gaps A-B ms, speed S1-S2, accel 0` / `… digital …`
  - every change then shows as a normal command: `Sending Command => 5|0|C|1` (GpioModule) or `Queueing servo command => 1|0|M|C|…` plus `Setting servo …` (MaestroModule)
  - `Random span skipped (<reason>): <raw command>`: any reject
  - `Panic: stopped N random span(s), dropped M queued` / `Config reload: stopped …`
  - `RAM left <bytes>` every 10 s (heap check)
- Measuring (from the 2026-11-22 bench):
  - The controller keeps the last-loaded script in RAM, so switching to a different script moves `RAM left` by the size difference. Compare idle `RAM left` only between runs of the same script.
  - The master hands each server command over 1 s after its last byte arrives (its serial read waits out a 1 s timeout; AstrOs.Server `.docs/BACKLOG.md`, area "AstrOs.ESP (firmware repo)"). Run and panic both carry that second (1.09 s measured from the HTTP call). Two commands sent within it arrive together.
  - Driving run, panic and upload with `curl` and logging both consoles with host timestamps gives send-to-arrival times on one clock.
  - A padawan needs no hardware for log-level checks: a Maestro module configured on it with nothing attached keeps its channel state and logs every move the same way.

### 1. GPIO flicker

1. A GPIO span of 10 s with gaps 50–400 ms on an LED channel, followed by a GPIO point event at the span's end time setting the channel low.
2. Run the script.
3. **Pass:** `Random span started: GPIO ch …, 10000 ms, gaps 50-400 ms`; the LED blinks irregularly for 10 s; the last `5|0|C|…` from the span is logged before the end time, then the end-time event turns the LED off and it stays off.

### 2. Maestro digital flicker

1. The same span on a Maestro channel configured `isServo = false` (an LED on the Maestro output).
2. **Pass:** as case 1, with `… digital …` in the start line and `1|0|M|C|2500|0|0` / `1|0|M|C|500|0|0` commands.

### 3. Servo twitch

1. A servo span: positions 35–65 %, move 2–8 %, gaps 200–800 ms, min speed 0 and max speed 0, 20 s.
2. **Pass:** small irregular twitches; every `1|0|M|C|<pct>|0|0` has a percent from 35 to 65; consecutive targets differ by 2–8 % (except the first move if the servo started outside 35–65 %). After the span the servo releases on its normal deadline.
3. **Load check** (acceptance criterion): repeat with a 100 ms min gap (gaps 100–200 ms) for 60 s. **Pass:** no `Random Effects Stack HWM`, `Animation Dispatch Stack HWM` or task-watchdog line, and `RAM left` stays flat (within a few hundred bytes) across the minute.

### 4. Panel flap with an end event

1. A servo span over 0–100 %, move 30 % to no max, gaps 400–2000 ms, then a Home (or fixed-position) event at the span's end time.
2. **Pass:** random flapping; the end-time event's `Queueing servo command` is the last servo command for that channel, and no `1|0|M|C|…` from the span follows it.

### 5. Slow servo

1. A servo span with min speed 5 and max speed 5, gaps 100–200 ms, move 20 %.
2. **Pass:** each move visibly completes before the next starts; the logged commands are spaced by the travel time, far more than 200 ms.

### 5b. Accelerated short moves (retired)

Retired by T-014: the server always sends acceleration 0 for a random span, so it can't produce this case. The acceleration math stays covered by the `MoveTravelMs` native tests and `TableServoGapStretchedByAcceleratedTravel`.

### 6. Panic mid-span

1. Run cases 1 and 3 together (one script, both spans), then hit panic from the server while both are active.
2. **Pass:** `Panic: stopped 2 random span(s), dropped 0 queued` appears before `Panic: dropped … queued servo commands`; no `Queueing servo command => 1|…` from a span after the panic lines; the servo de-energizes (Maestro offs as in `maestro-servo-release.md`); the LED stops flickering. Panic doesn't drain `gpioQueue` (GPIO holds, T-004), so **at most one** `Sending Command => 5|…` that was already queued may appear right at the panic lines. A second one, or any later, is a fail.
3. **Same-start burst:** a script with several spans at the same start time; panic within ~10 ms of that start (start the script and panic in one shell line, e.g. two `curl` calls joined with `;`). **Pass:** no random servo command after the panic lines, and at most one already-queued GPIO change per GPIO span right at them. A `Random span skipped (dispatched before a panic or config reload stopped the spans)` line is the fence catching an in-flight span, a pass.
   - Through the server, the master's 1 s serial read delivers the run and the panic in one batch, so the panic lands before the spans dispatch. The in-flight fence can't be reached this way; native tests cover it.

### 7. Reload mid-span

1. While a long span runs, deploy the controller config from the server.
2. **Pass:** `Config reload: stopped 1 random span(s), …`, then the normal Maestro reload and homing lines; no command from the span after it; the new config applies.

### 8. Table full

1. A script with 33 concurrent spans (e.g. 10 GPIO channels + 23 Maestro channels, or any 33 distinct channels), all starting together and lasting 10 s.
2. **Pass:** 32 `Random span started` lines and one `Random span skipped (table full (32/32 active)): …`; the 32 others run. Expect `Random change dropped, … half full` lines at this load: random changes may fill at most half of each change queue (5 of 10 GPIO, 10 of 20 servo), and each span logs only its first drop.

### 9. Padawan

1. Cases 1 and 3 on a padawan's channels (one script, both spans), then panic from the server while both are active.
2. **Pass:** as cases 1, 3 and 6, on the padawan's console; the panic arrives through the ESP-NOW relay and the padawan logs `Panic: stopped 2 random span(s), …` and its Maestro off. The master logs `Panic: stopped 0 random span(s)`: each board stops only its own spans. The relay adds milliseconds; nearly all the panic's latency is the master's serial read.

### 10. Channel with no usable range

1. Set a servo channel's min and max to the same µs, deploy the config, then run a servo span on it.
2. **Pass:** `Random span skipped (Maestro M ch C has no usable range (min X us >= max X us), fix the channel config): 6|…` and nothing moves. Restore the channel afterwards.

### 11. Script commands keep their timing under fast spans

Random changes may fill at most half of each change queue (5 of 10 GPIO, 10 of 20 servo). A scripted command therefore always finds room, but it can still sit behind up to that many random changes.

Each queue task handles one message per loop: a 10 ms tick, plus the message's own work, INFO logging included in a verbose build (T-011). The serial-channel tasks send everything queued on each tick (T-012), so an on/off change's three Maestro frames don't cost extra ticks. A servo change still takes ~40 ms, for the hold after its pre-position frame, so a scripted command behind ten random **servo** changes waits ~400 ms, as before T-012; this case doesn't cover that. Measured on the master on 2026-11-24, dispatch → execution of the scripted commands:

| Load | Build | Scripted GPIO | Scripted servo | Same-time offset | Half-full lines |
|---|---|---|---|---|---|
| this case (four Maestro spans) | normal, throwaway timing lines (T-011), 3 runs | 10–20 ms, 30 ms once | 100–110 ms | +70 ms | 3, all servo |
| this case | verbose, 1 run | 130–190 ms | 260 ms | +560 ms | 7 (one per span) |
| two Maestro spans (the load until 2026-11-25) | normal, 3 runs | 10–20 ms | 10–20 ms (310 ms before T-012) | +50 ms | 0 |
| two Maestro spans | verbose, 1 run | 160–210 ms | 310 ms | +420 ms | 4 |

Since T-012 two Maestro spans no longer fill the servo queue in a normal build, so the case uses four. The bounds below are for verbose builds, which bench runs need to read the lines. There the console is the limit: a servo message logs `Queueing servo command` and `Setting servo …`, about 240 bytes, and this load fills 115200 baud. So a scripted command waits up to about 5 × 40 = 200 ms on the GPIO queue, or 10 × 30 = 300 ms on the servo queue. A normal build needs the throwaway timing lines to measure; there the scripted servo must run within 150 ms.

1. A 20 s script with three GPIO spans and four Maestro digital spans (outputs with nothing connected), every one with gaps 20–40 ms, plus scripted point events during the spans: a GPIO channel set high at 5 s and low at 10 s, a servo move at 7 s, and a servo Home at the end time.
2. Run it with the master console captured (the ESP log prefix carries milliseconds since boot).
3. **Pass:**
   - seven `Random span started` lines and no `Random span skipped`, so all seven spans make the load
   - each scripted event's dispatch line is followed by its execution line within about 250 ms for GPIO and 450 ms for servo
     - dispatch lines are `GPIO command val: …` / `Maestro command val: …`, carrying the command as the script holds it, delay field included, e.g. `5|2000|0|1`
     - execution lines are `Sending Command => …` / `Queueing servo command => …`, with the same string
   - no `Send gpio queue fail` or `Send servo queue fail`
   - the scripted events keep the script's spacing (within ~20 ms), and the end-time Home is the last scripted event. This bound holds on a normal (non-verbose) build, measured with throwaway timing lines.
     - On a verbose build, judge only the dispatch→execution latencies above. Seven spans at 20–40 ms gaps saturate the 115200-baud console, and each scripted command's own logging adds to the next delay, so the offset grows (660 → 790 ms over the 20 s script; v1.3.0-RC.1 regression).
     - Every event after the same-time span starts is dispatched late by one fixed offset, about 560 ms with seven spans at t=0, and the offset doesn't grow.
     - The offset exists because the dispatcher waits each delay from when the previous command finished (a relative wait, at least 10 ms per command), and the span starts took that long with the console busy.
   - one `Random change dropped, … half full` line per span (each span logs only its first drop): the spans are asking for more than the queue tasks can run
4. **Fail:** a scripted event 2 s late, a `Send … queue fail`, or, on a normal build, a script that ends later than its end time plus the fixed offset.

### 12. Min move past half the range (T-013)

Needs firmware with T-013 and AstrOs.Server with its T-027, which lets the dialog save a min move past half.

1. Set the servo channel's home to 40 % of its range (1300 µs on a 500–2500 µs channel), not inverted, and sync the config so the servo homes there.
2. A servo span on that channel: positions 0–100 %, move 70 % with no max, gaps 1000–2000 ms, min speed 0 and max speed 0, 20 s. Run it.
3. **Pass:**
   - `Random span started: Maestro M ch C servo, …`, then the first `Queueing servo command => 1|0|M|C|100|0|0`. The span starts at 40 % (39–41 % after the µs round trip), where neither direction has room for 70 %, and 100 % is the farther limit.
   - every later target is at least 70 % from the one before it, so the targets alternate between 0–30 % and 70–100 %.
4. **Optional:** home at 70 % (1900 µs on a 500–2500 µs channel), then run the span again. The first target is 0 %: from 70 % only down has room for 70 %. On a channel where 70 % reads back as 71 %, the first target is 0 % or 1 %. A home at 50 % is a tie, so either limit passes.
5. **Fail:** a first target anywhere but 100 %, or a later move under 70 %. `Random span skipped (invalid servo fields for Maestro M ch C): 6|…` and a still servo mean firmware without T-013, which refuses a min move past half. With a T-032 server that firmware logs `Random span skipped (parse FIELD_COUNT): 6|…` instead, as does a script uploaded before the flash.

### 13. Speed range (T-014)

Needs firmware with T-014 and AstrOs.Server with its T-032, with every script re-uploaded after flashing.

1. A servo span over 0–100 %, move 20 % to no max, gaps 400–1500 ms, min speed 20 and max speed 80, 20 s. Run it.
2. **Pass:** `Random span started: Maestro M ch C servo, …, speed 20-80, accel 0`. The moves visibly vary in speed, and none is cut off before it arrives. The logged `Queueing servo command => 1|0|M|C|pct|speed|0` speeds vary within 20–80.
3. Set min speed 0 and max speed 0, re-upload, and run it again. **Pass:** `… speed 0-0, accel 0`, every `Queueing servo command => 1|0|M|C|pct|0|0` carries speed 0, and every move runs at full speed.
4. **Fail:** a speed outside 20–80, the same speed on every move, or a move cut off by the next. `Random span skipped (parse FIELD_COUNT): 6|…` with a 13-field command means the script was uploaded before the flash, or by a server without T-032; re-upload it from a T-032 server.

### Edge cases and negative checks

- **Unknown command type** (optional: the server never sends one, so it needs a script file edited by hand on the SD card): a type 8 command logs `Unknown command type 8 skipped (delta kept)` and the rest plays on time.
- **Manual commands don't stop a span:** during case 3, send a `SERVO_TEST` to the same channel. The slider move lands; the span keeps going (§ C).
- **Disabled channel:** a span on a disabled Maestro channel logs `Random span skipped (Maestro M ch C is disabled)`.
- **Config mismatch:** a digital span (positions 0) sent for a servo channel logs `config mismatch: the server sent a digital span for servo channel …`; a servo span for a digital channel logs the toggle mismatch warning and toggles. Both mean the server's channel config is out of sync with the controller's; re-sync.
