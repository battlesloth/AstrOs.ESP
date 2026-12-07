# T-013: Move to the farther limit when no direction has room for the min move

<!-- File: .docs/tasks/completed/T-013-min-move-full-range.md (completed 2026-12-07; PR #69). Branch: feature/T-013-min-move-full-range. PR title: "T-013: Move to the farther limit when no direction has room for the min move". -->

## Context

- **Where it came from.** AstrOs.Server's T-022 QA walk (2026-12-03). Jeff asked why a random servo span's min move is capped at half the position range: on 0–100 with min move 70, the servo could swing between 70–100 and 0–30.
- **Why the cap exists.** It keeps a servo out of a middle band where neither direction has room for the min move: strictly between 30 and 70 in that example. A span starts wherever the servo last was (home after boot), so it can start in that band.
- **Jeff's calls (2026-12-03):**
  - allow a min move up to the full position range;
  - in the middle band, go to the **farther** limit, with a tie picked at random, and let normal moves resume from there;
  - ship it before v1.3.0, the first release with random spans, so no released firmware refuses a min move the server allows.
- **The server's half.** AstrOs.Server **T-027** (`.docs/tasks/T-027-min-move-full-range.md` there) changes the server's bound, its § C copy, the spec and the dialog. This task changes the firmware.
- **What the firmware does today:**
  - `RandomServoFieldsValid` (`lib_native/AstrOsAnimationCommands/src/RandomCommands.cpp`, around line 191) refuses the span when `2 * minMove > range`.
  - `NextServoTarget` (`lib_native/AstrOsRandomEffects/src/RandomEffects.cpp`, around line 68; its rule is documented in `include/RandomEffects.hpp`, around lines 27–34) already lands on a limit in the middle band, but always the max one. `currentPct <= minPos + minMove` is checked first, so the move goes up. The size draw has no room, so `UniformInt` returns `minMove`, and `std::clamp` stops the move at `maxPos`.
  - That order is also wrong once the min move is past half: at `currentPct == minPos + minMove` it picks up, though only down has room.
- **Tests and QA:**
  - `test/test_native/astros_random_commands_tests.cpp` (admission) and `test/test_native/astros_random_effects_tests.cpp` (`NextServoTarget`, from around line 155). Every existing `NextServoTarget` case uses a min move of at most half the range.
  - QA plans: `.docs/qa/random-span-events.md` and `.docs/qa/release-regression.md`.
- **Spec and protocol.** The spec is AstrOs.Server `.docs/specs/20261022-0748-random-span-events-design.md`, § "Each move", where the two forced-direction bullets are Jeff's calls. The wire format is `.docs/protocol.md` § C, which is identical in both repos.

## Contract (pinned — do not change)

- **§ C validation**, with the same text in both repos: `1 ≤ minMove ≤ maxPos − minPos` (was `≤ (maxPos − minPos) / 2`). `maxMove` is unchanged: `0` for none, or `minMove ≤ maxMove ≤ maxPos − minPos`.
- **§ C servo move rule.** The Direction bullet is replaced by this text, the same as in AstrOs.Server T-027:

  > **Direction:** room up is `maxPos − current` and room down is `current − minPos`. If neither has room for `minMove` (possible only when `minMove > (maxPos − minPos) / 2`), the move goes to the farther limit, `maxPos` or `minPos`, and a tie picks at random. That move is shorter than `minMove`, and the next one starts from the limit, where the whole range is room. Otherwise, if only one direction has room for `minMove`, the move takes it. Otherwise, if the current position ≤ `minPos + minMove`, move up; if it is ≥ `maxPos − minMove`, move down; otherwise pick a random direction.

  - **Up to half, nothing changes.** With `minMove ≤ (maxPos − minPos) / 2` this picks the same direction as today's rule at every position. The only new cases are the middle band and, past half, the boundary today's order gets wrong.
  - **The other bullets stay as they are:** Size, Clamp, Starting outside the range, and Gap after each move.
- **What doesn't change:**
  - the wire format (type 6, 13 fields);
  - the signatures of `NextServoTarget` and `RandomServoFieldsValid`;
  - how a random draw picks a direction: its parity, as today. That also decides a middle-band tie.
  - PURE-lib purity, so no ESP-IDF or FreeRTOS includes in `lib_native/`.

## Task

- **Protocol.** In `.docs/protocol.md` § C, change the validation bound and the Direction bullet as pinned. AstrOs.Server T-027 makes the same edit to its copy.
- **`RandomServoFieldsValid`.** The bound becomes `1 ≤ minMove ≤ range`. Its overflow comment changes too, since `minMove <= range` can't overflow.
- **`NextServoTarget`.** Check in this order:
  1. a position outside the range (unchanged);
  2. the middle band, which goes to the farther limit, with the draw's parity breaking a tie;
  3. only one direction having room;
  4. today's forced-direction rules, then the random direction.

  Update the header comment: the clamp is now only a safety net.
- **Tests (TDD).**
  - Every existing `NextServoTarget` and admission test with a min move of at most half the range must pass **unchanged**. This proves the rule is the same up to half the range.
  - **Three existing tests change** (amended 2026-12-06, Jeff), because they test exactly what the Contract changes:
    - `RandomCommands.ServoFieldBoundaries` (`astros_random_commands_tests.cpp`) refuses min move 41 on 20–100 and on 19–100, the old half bound. Both pairs move to the range: 80 valid and 81 refused on 20–100, 81 and 82 on 19–100.
    - The `bigMove` case in `astros_random_span_admission_tests.cpp` expects `INVALID_SERVO_FIELDS` for min move 16 on 35–65, which is valid now. It becomes 31.
    - `RandomEffects.NextServoTargetClampsToLimit` expects 50 on 40–60 with min move 30 to go up with no draw. That's an exact tie now, which draws, and the fields are invalid even under the new bound. Its no-draw case from 40 stays (the farther limit, 60); the tie moves into the new middle-band tests; its comment about the up check running first goes.
  - New `NextServoTarget` cases:
    - The middle band goes to the farther limit, from either side of the centre.
    - An exact tie goes up on one draw parity and down on the other.
    - With a min move past half, `current == minPos + minMove` goes **down** and `current == maxPos − minMove` goes **up**.
    - In a seeded run with a min move past half that **starts inside the range**, every move after the first is at least `minMove`. A normal move leaves at least `minMove` of room behind it, so it never lands in the middle band. A run that started outside the range could land there on its uniform first move, and make its second move shorter than `minMove`.
  - Admission accepts `minMove == range` and refuses `range + 1`.
- **QA.**
  - In `random-span-events.md`, add a bench case: a span with min move 70 on 0–100, on a servo homed at 40 %, inside the middle band. Its first move goes to 100 %, the farther limit, and each later move is at least 70 %.
  - Add that case to the random-span section of `release-regression.md`.

## Acceptance criteria

- [x] Admission accepts a min move up to the range and refuses one past it.
- [x] `NextServoTarget` follows the pinned Direction rule, and every existing test with a min move of at most half the range passes unchanged (the three named in Tests change).
- [x] § C carries the new bound and the pinned Direction text, the same as AstrOs.Server T-027's.
- [x] On the bench (human-gated): a min move 70 span on 0–100 from a 40 % home goes to 100 % first, then moves at least 70 % each time. (2026-12-07, Jeff: ran on the ESP during AstrOs.Server T-027's QA walk and behaved as expected.)

## Out of scope

- **The server.** AstrOs.Server T-027 owns it: the dialog, the API, its § C copy and the spec.
- **The size draw, the gap and travel estimate, digital channels, and the first move from outside the range.** All of them are unchanged.
- **A version gate.** It isn't needed, because both tasks land before v1.3.0 (Jeff).

## Verification

- **Native tests:** `pio test -e test -a "--gtest_filter=Random*"` is green, then the full `pio test -e test`. (`--filter` matches test folders, and the only one is `test_native`, so `--filter "*random*"` collects nothing and passes.)
- **§ C matches the server's copy.** Once AstrOs.Server T-027 has landed, this prints nothing: `diff <(sed -n '/^## C\./,/^## D\./p' .docs/protocol.md) <(sed -n '/^## C\./,/^## D\./p' ../AstrOs.Server/.docs/protocol.md)`.
- **Bench, with the server's T-027 build:**
  1. Upload a script with a min move 70 span on 0–100.
  2. Run it with the channel homed at 40 %. That's in the middle band, and the farther limit is 100 %. A home at 50 % would be a tie, either limit.
  3. **Pass:** the first target is 100 %, and every later target is at least 70 % from the one before it.

  Run it again in the release regression.

## Implementation checklist

<!-- Added when work STARTS, not at authoring time. Check off + commit as work proceeds. -->

- [x] Admission: the three changed tests and `minMove == range` / `range + 1` (red), then the bound in `RandomServoFieldsValid` and its comment (green)
- [x] `NextServoTarget`: middle-band, tie, past-half boundary and seeded-run tests (red); `NextServoTargetClampsToLimit` reworked; then the new check order and header comment (green)
- [x] `.docs/protocol.md` § C: the bound and the pinned Direction bullet
- [x] QA: the min move 70 from a 40 % home case in `random-span-events.md` and in `release-regression.md`'s random-span section
- [x] Verification: `pio test -e test -a "--gtest_filter=Random*"`, then the full suite; both board builds; § C diff against AstrOs.Server T-027's branch (2026-12-06: Random* 121/121, full 636/636; `metro_s3` and `lolin_d32_pro` build, no warnings from changed files; the § C diff from the server repo on `feature/T-027-min-move-full-range` prints nothing)
- [x] Bench (human-gated, with the server's T-027 build) (2026-12-07: passed during AstrOs.Server T-027's QA walk, Jeff, rather than waiting for the release regression; case 12 stays in the regression. Verification re-run on develop b7806f4 after PR #69 merged: Random* 121/121, full 636/636; `metro_s3` and `lolin_d32_pro` build, no warnings from the changed files; § C is identical to AstrOs.Server's `feature/T-027-min-move-full-range` (PR #153, open), and its develop gets the same text when that merges)
