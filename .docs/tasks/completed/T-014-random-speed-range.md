# T-014: Draw each random servo move's speed from a range

<!-- File: .docs/tasks/completed/T-014-random-speed-range.md (completed 2026-12-11; PR #70, with AstrOs.Server PR #157). Branch: feature/T-014-random-speed-range. PR title: "T-014: Draw each random servo move's speed from a range". -->

## Context

- **Where it came from.** Jeff, 2026-12-09, the last change before v1.3.0. Random servo spans mostly wander R2's holoprojectors, x and y each on its own span. At one fixed speed every move runs at the same pace, which isn't natural enough. A span now takes a speed range, and each move picks its own speed.
- **Spec.** AstrOs.Server `.docs/specs/20261209-0745-random-span-speed-range-design.md` (approved by Jeff, 2026-12-09). It amends the random span events spec's "speed and acceleration fixed per span".
- **Jeff's calls (2026-12-09):**
  - each move draws a new speed;
  - acceleration is always 0 for random spans: the server sends 0, and the dialog drops the field;
  - **speed 0 (unlimited) only as a pair:** Min 0 and Max 0 means unlimited; any real range is 1–255; mixing 0 with a non-zero value is invalid;
  - type 6 grows to 14 fields, keeping the acceleration field (the spec's approach 1).
- **Why now and in place.** No release carries type 6 (the last tag is v1.2.2), so it changes without a new command type or version gate. The field count changing is the safety: `ParseFields` rejects any count but `MAESTRO_RANDOM_FIELDS`. So a board on older firmware logs and skips a 14-field command, and this firmware logs and skips a 13-field one, instead of misreading it.
- **The server's half.** AstrOs.Server **T-032** (`.docs/tasks/T-032-random-speed-range.md` there) changes the API, a migration of saved spans, the converter, the dialog and its § C copy. This task changes the firmware. The bench runs during T-032's QA walk, as T-013's did during the server's T-027.
- **What the firmware does today:**
  - `ParseRandomMaestroCommand` (`lib_native/AstrOsAnimationCommands/src/RandomCommands.cpp`, around line 121) reads 13 fields into `RandomMaestroCommand` (`include/RandomCommands.hpp`, around line 23), with `speed` in f[11] and `acceleration` in f[12].
  - `RandomServoFieldsValid` (same file, around line 179) checks `InMotionRange(speed) && InMotionRange(acceleration)`.
  - `BuildMaestroSpan` (`lib_native/AstrOsRandomEffects/src/RandomSpanAdmission.cpp`, around lines 55–95) sets `servoFieldsOnDigital` from any non-zero servo field, and copies `speed` and `acceleration` into `SpanStart`.
  - `RandomSpanTable::Collect` (`lib_native/AstrOsRandomEffects/src/RandomEffects.cpp`, around line 205) picks the target, computes `MoveTravelMs(distance, span.speed, span.acceleration)`, draws the gap, and copies `span.speed` into the `SpanChange`.
  - `UniformInt(lo, hi, rand)` returns `lo` **without drawing** when `hi <= lo` (`RandomEffects.cpp`, around line 57).
  - The span-start log is in `lib/RandomEffectsController/src/RandomEffectsController.cpp`, around line 282.
- **Tests and QA.** `test/test_native/astros_random_commands_tests.cpp`, `astros_random_span_admission_tests.cpp` and `astros_random_effects_tests.cpp`; its `TableServoDrawsDirectionSizeThenGap` pins today's draw order. QA: `.docs/qa/random-span-events.md` (bench cases 1–12), which `.docs/qa/release-regression.md` runs.

## Contract (pinned — do not change)

- **§ C, the same text in both repos** (AstrOs.Server T-032 makes the same edits to its copy):
  - Below the "Added 2026-10-22" line, add: "Type 6 grew to 14 fields on 2026-12-09, before any release carried it (spec: AstrOs.Server `.docs/specs/20261209-0745-random-span-speed-range-design.md`)."
  - **Table row 6:** `6|delta|maestroIdx|channel|spanMs|minGapMs|maxGapMs|minPos|maxPos|minMove|maxMove|minSpeed|maxSpeed|accel` (14 fields).
  - **Type 6, servo channel**, a new last sentence: "The server always sends `accel` as `0`."
  - **Type 6, digital channel:** "The server sends `minPos`, `maxPos`, `minMove`, `maxMove`, `minSpeed`, `maxSpeed` and `accel` as `0`, and firmware ignores them."
  - **Valid values, servo channels only:** `0 ≤ speed, accel ≤ 255` is replaced by two bullets:
    - `minSpeed = maxSpeed = 0` (unlimited), or `1 ≤ minSpeed ≤ maxSpeed ≤ 255`
    - `0 ≤ accel ≤ 255`
  - **Servo move rule**, a new bullet after Size: "**Speed:** each move's speed is a uniform whole number in `[minSpeed, maxSpeed]`, drawn after the target and before the gap. `minSpeed = maxSpeed` draws nothing and uses that speed. The move and its travel estimate both use the drawn speed."
  - **Gap after each move** reads: "the larger of a uniform draw in `[minGapMs, maxGapMs]` and the estimated travel time for that move at its drawn speed."
- **Names:**
  - `RandomMaestroCommand` and `SpanStart` replace `int speed;` with `int minSpeed; int maxSpeed;` and keep `int acceleration;`.
  - `SpanChange` keeps `speed` and `acceleration`, where `speed` is now the move's drawn speed.
  - `MAESTRO_RANDOM_FIELDS = 14`, with f[11] `minSpeed`, f[12] `maxSpeed` and f[13] `acceleration`.
- **Draw order per servo move:** direction and size (`NextServoTarget`, unchanged), then the speed (`UniformInt(span.minSpeed, span.maxSpeed, rng_)`), then the gap (`NextGapMs`). `minSpeed == maxSpeed` consumes no draw, so a fixed-speed span's random sequence is exactly today's.
- **What doesn't change:**
  - type 7 and types 0–5;
  - the per-move change string `1|0|m|ch|pct|speed|accel` (`FormatSpanChange`), now carrying the drawn speed;
  - `MoveTravelMs`, `NextServoTarget` and `NextGapMs`;
  - PURE-lib purity (no ESP-IDF or FreeRTOS includes in `lib_native/`).

## Task

- **Protocol.** Make the pinned § C edits in `.docs/protocol.md`.
- **Parse.** `MAESTRO_RANDOM_FIELDS = 14`, and read the three fields as pinned. Update the format comment above `RandomMaestroCommand`.
- **Validate.** In `RandomServoFieldsValid`, replace the speed check with the speed rule: `(minSpeed == 0 && maxSpeed == 0) || (1 <= minSpeed && minSpeed <= maxSpeed && maxSpeed <= MAX_MAESTRO_MOTION)`. Keep `InMotionRange(acceleration)`.
- **Admit.** In `BuildMaestroSpan`, `servoFieldsOnDigital` counts a non-zero `minSpeed` or `maxSpeed`; the servo branch copies `minSpeed`, `maxSpeed` and `acceleration` into `SpanStart`. Update `SpanStart`'s validity comment for the speed rule.
- **Collect.** Draw the speed in the pinned order. Pass the drawn speed to `MoveTravelMs` and set `change.speed` to it.
- **Log.** The span-start line reads `… gaps %d-%d ms, speed %d-%d, accel %d`.
- **Tests (TDD).** The existing tests change only mechanically: 13-field strings gain a field, and `speed = X` becomes `minSpeed = maxSpeed = X`. After that edit, every existing expected value (targets, gaps, travel, change strings) must still pass **unchanged**. That proves a fixed-speed span behaves as today. New tests:
  - `RandomCommands`:
    - a 14-field type 6 parses `minSpeed`, `maxSpeed` and `acceleration` from f[11]–f[13];
    - **a 13-field type 6 is `FIELD_COUNT`**, which is what a script uploaded before the change gets;
    - the speed rule, accepting (0, 0), (1, 1), (20, 60) and (1, 255), and refusing (0, 50), (50, 0), (60, 20), (1, 256) and (−1, 5);
    - `acceleration` 255 accepted and 256 refused.
  - Admission:
    - a servo span copies `minSpeed`, `maxSpeed` and `acceleration` into `SpanStart`;
    - a digital span with only `maxSpeed` non-zero sets `servoFieldsOnDigital`.
  - `RandomEffects`:
    - **`TableServoDrawsDirectionSizeSpeedThenGap`.** A scripted `Rand32` with a range of 20–60. The change's speed is the third draw's value, and the gap is the fourth draw's, or the travel time at the drawn speed when that's longer.
    - **`TableServoSlowDrawStretchesGap`.** A drawn speed of 1 on a large move makes the gap `MoveTravelMs(distance, 1, 0)`, not the gap draw.
    - **`TableServoFixedSpeedDrawsNoSpeed`.** A counting `Rand32` makes the same number of calls per move for (40, 40) as for (0, 0).
    - **`TableServoSpeedsStayInRange`.** A seeded run of 500 moves with a range of 20–22: every speed is in 20–22, and 20 and 22 both occur.
- **QA** (`.docs/qa/random-span-events.md`):
  - **Bench preconditions:** insert span rows in the new shape (`"minSpeed":…,"maxSpeed":…` in place of `"speed":…,"acceleration":…`). The expected start log becomes `… speed S1-S2, accel 0`. Add "Re-upload every script after flashing. One uploaded before T-014 holds 13-field type-6 commands, which this firmware logs and skips (`FIELD_COUNT`)."
  - **Case 5:** "Min speed 5, max speed 5".
  - **Case 5b** is retired: the server can no longer send a non-zero acceleration. Keep the number with a one-line note saying why. The acceleration math stays covered by the `MoveTravelMs` native tests.
  - **New case 13, "Speed range (T-014)":**
    1. A servo span over 0–100 %, move 20 % to no max, gaps 400–1500 ms, Min speed 20 and Max speed 80, 20 s.
    2. **Pass:** the moves visibly vary in speed, none is cut off before it arrives, and the logged `1|0|M|C|pct|speed|0` speeds vary within 20–80.
    3. Min 0 and Max 0 again. **Pass:** every move at full speed, as before.
  - In `release-regression.md`, add case 13 to the random-span list, and drop 5b wherever it is listed.

## Acceptance criteria

- [x] Type 6 parses 14 fields, and a 13-field type 6 is `FIELD_COUNT`.
- [x] The speed rule and the acceleration range are enforced as pinned.
- [x] Each servo move draws its speed in the pinned order. The drawn speed reaches the change string and the travel estimate, and Min = Max draws nothing.
- [x] Every existing native test passes after only the mechanical edit, with its expected values unchanged.
- [x] § C carries the pinned text, the same as AstrOs.Server T-032's. (2026-12-11: the § C diff between both repos' `develop` prints nothing.)
- [x] QA plans updated as listed.
- [x] On the bench (human-gated, during AstrOs.Server T-032's QA walk): case 13 passes. (2026-12-10, Jeff.)

## Out of scope

- **The server.** AstrOs.Server T-032 owns it: the API, the migration, the converter, the dialog, its § C copy and its QA plan.
- **Random acceleration, and easing.** The field stays and is validated, but nothing draws it.
- **Single servo events (type 1).** Unchanged.
- **A version gate.** It isn't needed, because both tasks land before v1.3.0 (Jeff).

## Verification

- **Native tests:** `pio test -e test -a "--gtest_filter=Random*"` is green, then the full `pio test -e test`.
- **Board builds:** `pio run -e lolin_d32_pro` and `pio run -e metro_s3` both build, with no new warnings from changed files.
- **§ C matches the server.** From AstrOs.Server on T-032's branch, `diff <(sed -n '/^## C\./,/^## D\./p' .docs/protocol.md) <(sed -n '/^## C\./,/^## D\./p' ../AstrOs.ESP/.docs/protocol.md)` prints nothing. If T-032's branch doesn't exist yet, compare the pinned text by hand and rerun the diff when it does.
- **Bench (human-gated):** case 13 during AstrOs.Server T-032's QA walk, with this build flashed and every script re-uploaded.

## Implementation checklist

<!-- Added when work STARTS (2026-12-10, native execution). Check off + commit as work proceeds. -->

- [x] Mechanical test edit: 13-field type-6 strings gain a field, `speed = X` becomes `minSpeed = maxSpeed = X` (red: does not compile until the names change)
- [x] Commands: 14-field parse, 13-field `FIELD_COUNT`, the speed-rule pairs, acceleration 255/256 (red), then `MAESTRO_RANDOM_FIELDS = 14`, the fields, the format comment and `RandomServoFieldsValid` (green)
- [x] Admission: copies the speed fields; digital with only `maxSpeed` set flags `servoFieldsOnDigital` (red), then `BuildMaestroSpan` and the `SpanStart` comment (green). Review: the one-field-at-a-time digital loop runs 7 fields, so `minSpeed` alone and `maxSpeed` alone each flag it
- [x] Effects: `TableServoDrawsDirectionSizeSpeedThenGap`, `TableServoSlowDrawStretchesGap`, `TableServoFixedSpeedDrawsNoSpeed`, `TableServoSpeedsStayInRange` (red), then the draw in `Collect` (green); every existing expected value unchanged. `TableServoFixedSpeedDrawsNoSpeed` compares (40, 40) with (0, 0) on a seeded run, and uses a forced whole-range move as the exact control for a real range's one draw per move (a seeded range run drifts to other positions, where the direction draw comes and goes)
- [x] Log line `… gaps %d-%d ms, speed %d-%d, accel %d`
- [x] `.docs/protocol.md` § C: the pinned edits
- [x] QA: `random-span-events.md` preconditions, case 5, 5b retired, case 13; `release-regression.md` adds 13 and drops 5b
- [x] Verification: `pio test -e test -a "--gtest_filter=Random*"`, then the full suite; both board builds; § C diff against AstrOs.Server T-032's branch (2026-12-10: Random* 131/131, full 646/646, then 134/134 and 649/649 after the pre-push review's fix pass; `metro_s3` and `lolin_d32_pro` build, no warnings from changed files; § C checked by hand against the pinned text, byte for byte, by the implementer and the reviewer. The diff against T-032's branch runs when that branch has its § C edit. Mutants caught: an unconditional speed draw, travel at minSpeed, speed before the target, an extra draw after the gap, 0 allowed in a range, the max off by one, and the digital-mismatch `minSpeed` term deleted; both boards build again on f1749f7 (metro_s3 19.7 % flash, lolin_d32_pro 62.3 %); the § C diff against AstrOs.Server T-032's working tree prints nothing)
- [x] Pre-push review (`/pr-review-toolkit:review-pr`, 5 agents, 2026-12-10): no critical findings and no code bugs. Fixed: three tests for surviving or single-catch mutants (the speed rule duplicated into the parser, `min != max` in the digital flag, the top of the range never drawn), a 13-field script through the animation engine, a slow-draw test that couldn't tell the drawn speed from the min, field and header comments, and the QA plan (case list 2–13, exact skip log lines, case 11's seven start lines, case 12's Fail line, top-level preconditions). Deferred: more specific skip reasons in the log (field count named, speed named, speed-only digital mismatch) and a speed check in `RandomSpanTable::Start`
- [x] Bench (human-gated, during AstrOs.Server T-032's QA walk): case 13 (2026-12-10, with Jeff: both boards on 8b6a473, `1.3.0-dev.194`, driven by the T-032 server; 20–80 varied within range with no move cut off, and 0–0 ran every move at full speed. PR #70, to merge with AstrOs.Server PR #157)
