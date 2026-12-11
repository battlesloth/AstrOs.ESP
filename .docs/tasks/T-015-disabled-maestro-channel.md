# T-015: Ignore script commands on a disabled Maestro channel

<!-- File: .docs/tasks/T-015-disabled-maestro-channel.md. Branch: feature/T-015-disabled-maestro-channel. PR title: "T-015: Ignore script commands on a disabled Maestro channel". -->

## Context

- **Where it came from.** Jeff, 2026-12-11, while settling AstrOs.Server's 1.4.0 scripter repair wizard (spec: AstrOs.Server `.docs/specs/20261202-1059-scripter-repair-wizard-design.md`, Decisions 2026-12-11): **"disabled" means "never moves."** Today it doesn't. A user who disables a channel to keep something still (a pie panel, a launcher relay) still sees scripts drive it.
- **Jeff's calls (2026-12-11):**
  - **Script commands only.** The test slider (`SERVO_TEST`, the Modules page's Test and the smoke test) still moves a disabled channel.
  - **A reload drives a disabled output off once.** A digital output that is driven when a config reload disables it goes to its off level once, then nothing touches it.
  - **In v1.3.0.** T-015 merges to `develop` before v1.3.0-RC.1 is cut, and the release regression covers it.
  - **The server's refusal stays in 1.4.0.** AstrOs.Server's wizard project refuses an upload with point events on a disabled Maestro channel, in its upload-messages task. Until then, a server that uploads such a script gets it played without those moves. The v1.3.0 release notes say so.
- **What the firmware does today** (`lib/Modules/src/MaestroModule.cpp`):
  - `QueueCommand` (around line 141) never reads `enabled`. Every Maestro command from the animation dispatcher reaches it: script events and `RUN_COMMAND` (`AnimationController::queueCommand` → the dispatch in `src/main.cpp` around line 763 → `servoQueueTask` around line 1528).
  - `SetServoPosition` (around line 237, the `SERVO_TEST` slider) doesn't read it either. It stays that way.
  - `enabled` already gates `HomeServos` (around line 453), `Panic` (around line 359), and random spans (`RandomSpanAdmission`).
  - `LoadConfig` (around line 99) records the servos that are `on` before it copies the new config, for T-010's reload release (`pendingReloadRelease`). The copy resets `on`. `HomeServos` then sets every enabled digital channel to its off level (500, or 2500 when inverted). A **disabled** digital channel is skipped, so one a script left high stays high: the `MaestroModule` hygiene item in the Backlog.
  - `CheckServos` never releases a digital channel, so a digital channel's `on` means only "a command or the slider drove it since the last reload".
  - Channels are `{}`-initialized (`MaestroModule.hpp` around line 95), so `enabled` is false until a config sets it.
- **Config.** § D's Maestro channel entry carries `enabled` for every channel (field 2). The format doesn't change.
- **Tests and QA.** Pure servo helpers live in `lib_native/AstrOsUtility/src/AstrOsServoUtils.hpp` with tests in `test/test_native/astros_servo_utils_tests.cpp` (T-010's `ChannelsToReleaseAfterReload` and `StepReloadRelease` are the pattern). `MaestroModule` itself is MIXED (FreeRTOS) and has no native tests: its wiring is checked on the bench. QA: `.docs/qa/maestro-servo-release.md` (cases 1–23), which `.docs/qa/release-regression.md` runs.

## Contract (pinned — do not change)

- **A disabled channel ignores `QueueCommand`.** For a channel whose `enabled` is false in the loaded config, `MaestroModule::QueueCommand`:
  - sends no frame;
  - changes no channel state (`requestedPos`, `speed`, `acceleration`, `on`, `currentPos`, `lastPos`);
  - logs one warning per command, `ESP_LOGW`, not `ASTROS_LOG_CMD`, so release builds show it: `QueueCommand: channel <ch> on module <idx> is disabled, command ignored: <cmd>`, with the command as `%.64s`, like the file's other failure lines.
  - It reads `enabled` under `stateMutex`, where it reads the rest of the channel's state. An invalid channel number is still refused first, as today.
- **`SetServoPosition` is unchanged.** The slider moves a disabled channel (Jeff, 2026-12-11).
- **A reload drives a disabled output off once.** A channel that was `on` with `isServo` false in the old config, and that the new config disables, gets one frame to its off level during `LoadConfig`'s homing:
  - The off level is `DigitalOffLevelMs(inverted)`: 500, or 2500 when the new config marks it `inverted`. That is the level `HomeServos` homes an enabled digital channel at.
  - The frame goes out the way `HomeServos` sends a digital channel's: one attempt, in the same send-mutex hold. Its `lastPos` records the level, and a frame that can't be queued counts in homing's existing failure log.
  - If `LoadConfig`'s state-mutex take times out (no new config), nothing is sent.
  - A channel that was driven as a servo is T-010's reload release, unchanged.
- **Unchanged:** `HomeServos` for enabled channels, `Panic`, `CheckServos`, T-010's reload release, random spans, and every wire format (§ C commands, § D config).
- **Names**, in `lib_native/AstrOsUtility/src/AstrOsServoUtils.hpp`:
  - `int DigitalOffLevelMs(bool inverted)`: 2500 when `inverted`, else 500. `HomeServos` uses it for its digital level too.
  - `uint32_t ChannelsToDriveOffAfterReload(uint32_t drivenDigital, const servo_channel *channels, int count)`: given bit i set for each channel that was `on` and digital before the reload, returns bit i set for each of those the new config (`channels`) disables. At most 32 channels, like `ChannelsToReleaseAfterReload`.
- **§ D, the same text in both repos.** Below the Maestro channel entry's field table, add this bullet after **Release rule**:
  - "**Disabled (`enabled` 0), firmware ≥ 1.3.0:** script commands and `RUN_COMMAND` for the channel are ignored and logged; homing, panic, release and random spans skip it; `SERVO_TEST` still moves it. A reload that disables a channel last driven as a digital output drives it once to its off level (500 µs, or 2500 µs when inverted)."
  - AstrOs.Server's copy (`.docs/protocol.md`) gets the same bullet in a doc-only commit to its `develop` when this PR opens. The PR body links it.

## Task

1. **Pure helpers, tests first.** Add `DigitalOffLevelMs` and `ChannelsToDriveOffAfterReload` to `AstrOsServoUtils.hpp`/`.cpp`, with native tests. Cover:
   - both off levels;
   - a disabled channel in the mask (driven);
   - an enabled channel in the mask (homing handles it);
   - a disabled channel not in the mask (never driven: not touched);
   - the 32-channel bound.
2. **`QueueCommand`.** After taking both mutexes and before any state change, return for a disabled channel: release the locks, then log the warning. The log goes outside the locks, as the file's other per-tick logs do.
3. **`LoadConfig` and `HomeServos`.**
   - Before the copy, alongside `pendingReloadRelease`, record a local `drivenDigital` mask (`on && !isServo`). After the copy, compute `ChannelsToDriveOffAfterReload` under the same `stateMutex` hold.
   - Have `HomeServos` take that mask (`HomeServos(uint32_t driveOff = 0)`), and send each set channel its off level the way it sends an enabled digital channel's.
   - Its other caller passes nothing. `HomeServos` uses `DigitalOffLevelMs` for both.
4. **§ D** in this repo's `.docs/protocol.md`, as pinned.
5. **QA.** In `maestro-servo-release.md`, add a "Disabled channels (T-015)" section with cases 24–27:
   - 24: a disabled servo ignores a script, and re-enabling restores it;
   - 25: a disabled digital output ignores a script;
   - 26: the slider still moves a disabled channel;
   - 27: a reload drives a driven output off once, normal and inverted.

   Update the plan's header line, and add the cases to `release-regression.md`'s run table: row D, RC build.
6. **PLAN.md:** the T-015 line, Status, and the v1.3.0 release-notes list. The notes add: a disabled Maestro channel no longer moves for script commands, and the server doesn't refuse such uploads until AstrOs.Server 1.4.0; the slider still moves it; a reload that disables a driven output turns it off.

## Acceptance criteria

- [ ] `QueueCommand` ignores a disabled channel as pinned: no frame, no state change, the pinned warning.
- [ ] `SetServoPosition` is untouched.
- [ ] A reload sends one off-level frame to each channel `ChannelsToDriveOffAfterReload` returns, through `HomeServos`, and nothing to a disabled channel that wasn't driven as digital.
- [ ] `DigitalOffLevelMs` and `ChannelsToDriveOffAfterReload` have native tests that fail when the helper is mutated: the levels swapped, `enabled` ignored, the mask ignored.
- [ ] § D carries the pinned bullet, the same as AstrOs.Server's copy (the diff of the two files prints nothing).
- [ ] QA cases 24–27 are written, and `release-regression.md` lists them.
- [ ] On the bench (human-gated, Jeff): cases 24–27 pass.

## Out of scope

- **The server's upload refusal** for point events on a disabled Maestro channel: AstrOs.Server's 1.4.0 repair wizard project, upload-messages task (Jeff, 2026-12-11).
- **Hiding or disabling the Modules page's Test on a disabled channel:** server-side, if wanted.
- **The rest of the `MaestroModule` hygiene item:**
  - `QueueCommand`'s missing `loading` gate;
  - entries above the config's highest id keeping stale state;
  - removing a module without offs;
  - the hard-coded `24`s;
  - `UpdateConfig`'s unbounded spin.

  One part of it falls out of this task: a command for a channel no config has set is now ignored rather than treated as digital, because a `{}` channel is disabled. The Backlog item gets that note.
- **PCA9685 (I²C) and GPIO channels:** the firmware has no `enabled` for them. The server refuses a disabled GPIO channel's events (AstrOs.Server T-026).
- **Spans:** already skip a disabled channel.

## Verification

- `pio test -e test`: the full native suite green, including the new tests. Mutate each helper (the levels swapped; `enabled` ignored; the mask ignored), confirm a test fails each time, and revert.
- `pio run -e metro_s3` and `pio run -e lolin_d32_pro` both build.
- `diff <(sed -n '/^## D\./,/^## How to amend/p' .docs/protocol.md) <(sed -n '/^## D\./,/^## How to amend/p' ../AstrOs.Server/.docs/protocol.md)` prints nothing.
- Bench (Jeff, the master and a padawan on this branch, AstrOs.Server `develop`): `maestro-servo-release.md` cases 24–27.

## Implementation checklist

<!-- Added when work starts. -->
