# T-015: Ignore script commands on a disabled Maestro channel

<!-- File: .docs/tasks/completed/T-015-disabled-maestro-channel.md (completed 2026-12-11; PR #71). Branch: feature/T-015-disabled-maestro-channel. PR title: "T-015: Ignore script commands on a disabled Maestro channel". -->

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

**Amended 2026-12-11 (Jeff, from the per-commit review):**
- § D no longer says release skips a disabled channel: a servo the slider moved still releases on its deadline.
- The drive-off sends no pre-position frame: on a default-high output, homing's target-0 frame is a low pulse, its active level.
- A driven output that the same reload makes a disabled servo gets T-010's off instead of a drive to 500/2500. Nothing would ever release that level.
- Added with these: `on` is cleared for a driven-off channel, the INFO and ERROR lines are pinned, and the pre-copy mask is a pure helper.

**Amended 2026-12-11 (Jeff, from the pre-push review):**
- **A reboot forgets what was driven.** The drive-off covers outputs driven since the previous reload, not before the controller last booted (the OTA to 1.3.0 included). § D, the release notes and the QA plan say so and give the recovery: the channel's Test slider to its off level, or Enable → sync → Disabled → sync after driving it, or power-cycling the Maestro.
- **One warning per channel per config load**, not one per command: a burst on a disabled channel would hold up the servo queue task on the console.
- **A failed drive-off is retried at the next config sync:** its `on` is restored, so the next reload finds it driven again.
- **Homing sends no pre-position frame to an output, enabled or not.** Since T-012's 30 ms hold, homing's target-0 frame held every enabled Default High output at its active level for ≥30 ms on each boot and sync.
- **Native tests for the decisions:** homing's per-channel decision (`PlanHomeMove`) and LoadConfig's read-load-classify order (`PlanReload`) move to `lib_native`, and `DigitalOffLevelMs` is renamed `DigitalOffLevelUs` (it returns µs). `HomeServos` becomes private.

- **A disabled channel ignores `QueueCommand`.** For a channel whose `enabled` is false in the loaded config, `MaestroModule::QueueCommand`:
  - sends no frame;
  - changes no channel state (`requestedPos`, `speed`, `acceleration`, `on`, `currentPos`, `lastPos`);
  - logs a warning for the first such command per channel since the last config load (`MarkDisabledWarned`; `LoadConfig` clears the record), `ESP_LOGW`, not `ASTROS_LOG_CMD`, so release builds show it: `QueueCommand: channel <ch> on module <idx> is disabled, commands for it are ignored until a config enables it (first: <cmd>)`, with the command as `%.64s`, like the file's other failure lines. Later ones log nothing.
  - It reads `enabled` under `stateMutex`, where it reads the rest of the channel's state. An invalid channel number is still refused first, as today.
- **`SetServoPosition` is unchanged.** The slider moves a disabled channel (Jeff, 2026-12-11).
- **A reload drives a disabled output off once.** A channel that was `on` with `isServo` false in the old config, and that the new config keeps as a disabled output (`enabled` and `isServo` both false), is driven to its off level during `LoadConfig`'s homing:
  - "Was `on`" means a command or the slider drove it since the previous reload. The channels start `{}` at boot, so an output driven before the controller last booted isn't known (Jeff: documented, with recovery steps).
  - The off level is `DigitalOffLevelUs(inverted)`: 500, or 2500 when the new config marks it `inverted`. That is the level `HomeServos` homes an enabled digital channel at.
  - It is sent with **no pre-position frame** (`lastPos` -1), as `QueueCommand` sends an output: the speed, acceleration and target frames, one attempt, in `HomeServos`' send-mutex hold.
  - Its `on` is cleared, so a later reload doesn't drive it again, and once its frames are queued its `lastPos` records the level. A failed send keeps `on` (below).
  - `HomeServos` logs the driven-off channels at INFO, after the send mutex is released: `HomeServos: module <idx> drove disabled outputs 0x<mask> to their off level` (`0x%06X`).
  - A drive-off that can't be queued, or that a send-mutex or state-mutex timeout in `HomeServos` skips, keeps (or gets back) its `on`, so the next config sync drives it off again, and is logged at ERROR: `HomeServos: module <idx> could not drive disabled outputs 0x<mask> to their off level (retried at the next config sync)`. If `HomeServos` can't take `stateMutex` to restore `on` after a failed send, the line ends `(not retried: state busy)` instead. Neither counts in homing's `not homed (still tracked on)` line.
  - If `LoadConfig`'s state-mutex take times out (no new config), nothing is sent.
- **A driven output the reload makes a disabled servo** (one save changed it to Servo and disabled it) gets no drive to 500/2500. `LoadConfig` adds it to T-010's `pendingReloadRelease`, so `CheckServos` sends it one off (target 0), as for a servo the reload disabled.
- A channel that was driven as a servo is T-010's reload release, unchanged.
- **Homing an enabled output sends no pre-position frame** (`lastPos` -1), only the speed, acceleration and target frames to its off level, so a Default High output never passes through its active level. Homing an enabled servo is unchanged: a target-0 frame, then home.
- **Unchanged:** `Panic`, `CheckServos`, T-010's reload release, random spans, and every wire format (§ C commands, § D config).
- **Names**, in `lib_native/AstrOsUtility/src/AstrOsServoUtils.hpp`:
  - `int DigitalOffLevelUs(bool inverted)`: 2500 when `inverted`, else 500. `HomeServos` uses it for its digital level too.
  - `uint32_t ChannelsDrivenAsDigital(const servo_channel *channels, int count)`: bit i set for each channel that is `on` with `isServo` false. `LoadConfig` calls it on the old config, before the copy.
  - `uint32_t ChannelsToDriveOffAfterReload(uint32_t drivenDigital, const servo_channel *channels, int count)`: of the `drivenDigital` bits, those the new config (`channels`) keeps as disabled outputs.
  - `uint32_t ChannelsToReleaseOutputsAfterReload(uint32_t drivenDigital, const servo_channel *channels, int count)`: of the `drivenDigital` bits, those the new config makes disabled servos.
  - `template <typename Load> ReloadPlan PlanReload(servo_channel *channels, int count, Load load)`, `struct ReloadPlan { uint32_t release; uint32_t driveOff; }`: records the energized servos and `ChannelsDrivenAsDigital` from the old config, calls `load(channels, count)`, then classifies against the new one, and marks each `driveOff` channel `on` again (the copy reset it), so a homing that never reaches it leaves it for the next reload. `release` is ORed into `pendingReloadRelease`; `driveOff` goes to `HomeServos`.
  - `HomeMove PlanHomeMove(servo_channel &channel, bool driveOff)`, with `enum class HomeKind { None, Servo, Output, DriveOff }` and `struct HomeMove { HomeKind kind; int targetUs; int prePositionUs; int oldSpeed; int oldAccel; }`: homing's decision for one channel, applying its state change. `prePositionUs` is 0 for a servo and -1 for an output. A disabled servo with `driveOff` set is `None`.
  - `bool MarkDisabledWarned(uint32_t &warned, int channel)`: true the first time `channel` is marked since `warned` was cleared.
  - Each takes at most 32 channels, like `ChannelsToReleaseAfterReload`.
  - `MaestroModule::HomeServos(uint32_t driveOff)` is private; `LoadConfig` is its only caller.
- **§ D, the same text in both repos.** Below the Maestro channel entry's field table, add this bullet after **Release rule**:
  - "**Disabled (`enabled` 0), firmware ≥ 1.3.0:** script commands and `RUN_COMMAND` for the channel are ignored, with one warning per channel per config load; homing, panic and random spans skip it; `SERVO_TEST` still moves it, and a servo it moved still releases on its deadline. A reload that leaves a channel a disabled digital output drives it once to its off level (500 µs, or 2500 µs when inverted), with no pre-position frame, if a command or `SERVO_TEST` drove it as an output since the previous reload; the controller forgets that across a reboot. If the frame can't be queued, the next reload tries again. A driven output the reload makes a disabled servo gets one off (target 0) instead."
  - AstrOs.Server's copy (`.docs/protocol.md`) gets the same bullet in a doc-only commit to its `develop` when this PR opens. The PR body links it.

## Task

1. **Pure helpers, tests first.** Add `DigitalOffLevelUs`, `ChannelsDrivenAsDigital`, `ChannelsToDriveOffAfterReload` and `ChannelsToReleaseOutputsAfterReload` to `AstrOsServoUtils.hpp`/`.cpp`, with native tests. Cover:
   - both off levels;
   - a disabled channel in the mask (driven);
   - an enabled channel in the mask (homing handles it);
   - a disabled channel not in the mask (never driven: not touched);
   - a driven output the new config makes a disabled servo (released, not driven off);
   - which channels count as driven (`on` and an output, not a servo);
   - the `count` bound (the loop also stops at 32, like `ChannelsToReleaseAfterReload`).
2. **`QueueCommand`.** After taking both mutexes and before any state change, return for a disabled channel: release the locks, then log the warning. The log goes outside the locks, as the file's other per-tick logs do.
3. **`LoadConfig` and `HomeServos`.**
   - Before the copy, alongside `pendingReloadRelease`, record `drivenDigital = ChannelsDrivenAsDigital(…)`. After the copy, in the same `stateMutex` hold, compute `ChannelsToDriveOffAfterReload`, and OR `ChannelsToReleaseOutputsAfterReload` into `pendingReloadRelease`.
   - Have `HomeServos` take that mask (`HomeServos(uint32_t driveOff)`; `LoadConfig` is its only caller), and send each set channel its off level with no pre-position frame, clearing its `on`. `HomeServos` uses `DigitalOffLevelUs` for both, and logs the pinned INFO and ERROR lines.
4. **§ D** in this repo's `.docs/protocol.md`, as pinned.
5. **QA.** In `maestro-servo-release.md`, add a "Disabled channels (T-015)" section with cases 24–29:
   - 24: a disabled servo ignores a script, and re-enabling restores it;
   - 25: a disabled digital output ignores a script;
   - 26: the slider still moves a disabled channel;
   - 27: a reload drives a driven output off once, normal and Default High (the UI's name for `inverted` on an output), with no low pulse;
   - 28: an output changed to Servo and disabled in one save gets one off;
   - 29 (amendment): homing an enabled Default High output doesn't pulse it.

   Add an edge case for the reboot limit and its recovery.

   Rewrite the plan's two T-010 edge cases about a script commanding a channel the sync disabled.

   Update the plan's header line, and add the cases to `release-regression.md`'s run table: row D, RC build.
6. **PLAN.md:** the T-015 line, Status, and the v1.3.0 release-notes list. The notes add: a disabled Maestro channel no longer moves for script commands, and the server doesn't refuse such uploads until AstrOs.Server 1.4.0; the slider still moves it; a reload that disables a driven output turns it off.

## Acceptance criteria

- [x] `QueueCommand` ignores a disabled channel as pinned: no frame, no state change, the pinned warning. (Bench case 24, 2026-12-11.)
- [x] `SetServoPosition` is untouched. (Bench case 26: the slider moves a disabled channel.)
- [x] A reload drives each channel `ChannelsToDriveOffAfterReload` returns to its off level through `HomeServos`, with no pre-position frame, and clears its `on`. It sends nothing to a disabled channel that wasn't driven as digital. A driven output that became a disabled servo gets T-010's off instead. (Bench cases 25, 27 and 28.)
- [x] The four helpers have native tests that fail when a helper is mutated: the levels swapped; `enabled`, `isServo`, `on` or the mask ignored. (Six mutations caught, 655/655.)
- [x] § D carries the pinned bullet, the same as AstrOs.Server's copy (the § D diff in Verification prints nothing). (2026-12-11: the diff against AstrOs.Server `develop`, bcd8f096, prints nothing.)
- [x] Homing sends an enabled output no pre-position frame; a failed drive-off is retried at the next sync; the disabled-channel warning is logged once per channel per config load. (Native tests; bench cases 24, 27 and 29. The retry isn't reproducible on the bench.)
- [x] `PlanHomeMove`, `PlanReload` and `MarkDisabledWarned` have native tests that fail when mutated: a servo's or an output's pre-position frame, the `on` clear, the drive-off's mask or `isServo` check, the drive-off level, the read-before-load order, the energized servos dropped, the warning repeated. (Twelve mutations caught, then two more in the per-commit review's fix; 664/664.)
- [x] QA cases 24–29 are written, the two stale edge cases are rewritten, and `release-regression.md` lists the cases. (The reboot edge case was corrected from the bench.)
- [x] On the bench (human-gated, Jeff): cases 24–29 pass. (2026-12-11, Jeff; both boards on `9733d66`.)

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
- Bench (Jeff, the master and a padawan on this branch, AstrOs.Server `develop`): `maestro-servo-release.md` cases 24–29.

## Implementation checklist

- [x] Helper tests written and seen failing against stubs (three `[FAILED]`), then the helpers made them pass (full suite 652/652)
- [x] Mutations caught: the levels swapped, `enabled` ignored, the mask ignored (each turns one test red; file restored)
- [x] `QueueCommand` ignores a disabled channel; `LoadConfig` records driven outputs; `HomeServos(driveOff)` drives them off and logs it
- [x] Both boards build (`metro_s3` 19.7 % flash, `lolin_d32_pro` 62.3 %)
- [x] § D bullet, QA cases, the regression row, PLAN (T-015 line, Status, release notes, the hygiene item)
- [x] Per-commit review: no Critical. Three findings went to Jeff and amended the Contract (§ D's release wording, no pre-position frame, an output that became a disabled servo). The rest are fixed: the stale QA edge cases and sibling comments, case 27's Default High step, QA naming, the drive-off diagnostics, `on` cleared, and the pre-copy mask as a tested helper
- [x] Amendment helpers tested first: four failing, then 655/655. Six mutations caught (`on`, `isServo` and `enabled` ignored, the mask ignored, the drive-off's new `isServo` check dropped). Both boards build
- [x] Commit (132f7cb)
- [x] Pre-push review (five agents): no Critical in the code. Four findings went to Jeff and amended the Contract (reboot limit documented, one warning per channel per config, failed drive-off retried, no homing pulse on an enabled output). The test analyst's untested inline logic became `PlanHomeMove` and `PlanReload`
- [x] Amendment tests first: five failing against stubs, then green. Twelve mutations caught (each pre-position frame, the `on` clear, the drive-off's mask, `isServo` check and level, the warning repeated or never recorded, the read-before-load order, the energized servos dropped, the release-outputs mask off by one; that last one needed a new own-bit test). 662/662; both boards build
- [x] Per-commit review of the amendment: no Critical. Important: the mutex-timeout paths promised a retry the copy had already cancelled (it resets `on`); `PlanReload` now keeps the drive-off channels marked driven (test seen failing first). Minors fixed: tighter `PlanHomeMove` and `MarkDisabledWarned` tests (two mutations caught), `HomeMove.ms` → `targetUs`, comment drift, case 29's error-LED note. 664/664
- [x] Commit the amendment
- [x] AstrOs.Server's § D copy (bcd8f096 on its `develop`); the § D diff prints nothing
- [x] Bench (Jeff, 2026-12-11): master and padawan on 1.3.0-dev.201 (`9733d66`), AstrOs.Server `develop`'s built API, the master's body Maestro with CH 1 Relay on ch0. Cases 24–29 pass, run one step at a time with Jeff calling what moved or clicked and the console checked after each step:
  - 24: disabled Right Pan (ch1) stayed still while the other three servos moved; one warning per config (`first: 1|1000|1|1|0|0|0`), none on the second run, re-armed by a sync; no `Turning off servo 1`; the sync's homing skipped ch1; re-enabled, it moved with no warning.
  - 25: the disable sync logged `drove disabled outputs 0x000001`; the run left the relay silent with one warning; the next sync logged no drive-off.
  - 26: the slider moved disabled Right Pan to 1830, 1300 and 1565 and it released ~5 s later, no warning; on the disabled relay the slider turned it on and the next sync drove it off with the drive-off line.
  - 27: every step as the plan says, both Default High halves; a 30 ms control blip was audible as a double click, and neither no-pulse step clicked (enabling Default High on a relay already High, and the drive-off of a Default High relay already at 2500).
  - 28: no drive-off line; `CheckServos: module 1 sent offs to channels 0x000001 left energized by a reload` 400 ms after `Homing Servos`; the relay clicked off.
  - 29: the Default High relay stayed on through two syncs and a master reset (USB chip reset; the Maestro stayed powered, its error LED off).
  - Reboot edge case: the plan's steps were wrong. Boot homing sent the enabled relay its off level, so it clicked off at the reset. Only a disabled output stays on: disabled, slider to 2500, master reset, sync — it stayed on with no drive-off line, and the slider to 500 cleared it. The QA plan's edge case and the release-notes clause in PLAN.md now say so.
  - Not walked: the two script-during-sync edge cases and the failed drive-off (timing they need can't be set up on the bench; the native tests and reviews cover them).
  - Seen on the bench, not T-015: a `SERVO_TEST` whose `value` was `undefined` (a bench helper's bug) aborted the master in `handleServoTest`'s `std::stoi` (Backlog, both repos); the bench USB hub dropped once (`error -71`), and the master's USB serial reset the chip as it re-enumerated.
- [x] PR #71 merged into `develop` (`dc584a8`, 2026-12-11); CI green (both builds, native tests, purity guard, clang-format)
