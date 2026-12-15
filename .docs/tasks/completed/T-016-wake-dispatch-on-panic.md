# T-016: Wake the animation dispatch task on panic so the next script starts on time

<!-- File: .docs/tasks/completed/T-016-wake-dispatch-on-panic.md (completed 2026-12-14; PR #73). Branch: feature/T-016-wake-dispatch-on-panic.
     PR title: "T-016: Wake the animation dispatch task on panic so the next script starts on time". -->

## Context

Found by the v1.3.0-RC.1 release regression on 2026-12-14 (AstrOs.Server's local `.data/regression-1.3.0-RC.1/ISSUES.md`, issue 4). Jeff chose option A the same day: make the dispatch task's wait interruptible. It ships after v1.3.0, in 1.3.1, so the v1.3.0 regression isn't re-run for a firmware change.

- **Symptom.** Panic stops the motion. But a board that was in a long scripted delay ignores the next script until that delay would have ended, then plays late and out of sync with the other boards. Bench repro (`logs/c-case9.timeline` in that folder):
  1. Run a 20 s body-only script (`RC reg spans body`). The padawan holds the server's whole-duration placeholder `0|20000|0;0|0|0`.
  2. Panic at +3 s, then clear.
  3. Run `RC reg spans core`. The padawan logs `Queueing` at 09:34:23.749 but `Loading script` only at 09:34:38.587, about 20 s later.
- **Cause.** `animationDispatchTask` (`src/main.cpp`) ends every loop with `vTaskDelay(pdMS_TO_TICKS(nextDelayMs))`, where `nextDelayMs` is the scripted delay to the next command. `handlePanicStop` → `AnimationController::panicStop()` sets `scriptLoaded` false and clears the script queue. But the dispatch task stays asleep for the rest of that delay, and it was created without keeping its handle, so nothing can wake it. The next `queueScript` is only seen after the sleep.
- **Why the delays get long.** AstrOs.Server sends a board with no events in a script one NONE event spanning the whole script (`script_converter.ts`, "so we don't load the next script until this one is done"). This is how boards stay in step across consecutive scripts, and it stays. After panicking a 600 s body-only script, the padawan would ignore runs for up to 10 minutes.
- **Pre-existing.** The dispatch loop is the same in v1.2.2. The phase-c QA plan § 2 case 3 already states the stopping bound ("≤ 250 ms + the current scripted delay"). That bound is about stopping; this task is about the next run.

## Contract (pinned — do not change)

- Serial and ESP-NOW wire formats, including `PANIC_STOP` and its relay, and the server's NONE placeholder semantics: a board with no events still waits the script's whole duration during **normal** playback.
- Normal script timing: each wait is relative to now, with no catch-up bursts. This is the `vTaskDelay` rationale in the loop's comment, and phase-c § 2 cases 1–2.
- The panic ordering the dispatch loop documents: a random span's `fetchMs` is stamped before `getNextCommandPtr()`, and the fetch and `AnimationController::panicStop()` serialize on `animationMutex`.
- `animationDispatchTask`'s stack, priority and core: 4096, priority 5, core 1.
- `AnimationController`'s public API.

## Task

1. **Keep the task's handle.** Pass a `static TaskHandle_t` as the last argument of `animationDispatchTask`'s `xTaskCreatePinnedToCore`. If creation fails, log it, as the other tasks' creation checks do.
2. **Make the wait interruptible.** Replace the loop's `vTaskDelay(pdMS_TO_TICKS(nextDelayMs))` with `ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(nextDelayMs))`. That is still a relative wait, and the comment changes to say why.
3. **Wake on panic.** Right after **every** `AnimationCtrl.panicStop()` call, call `xTaskNotifyGive(dispatchTaskHandle)`, guarded for a null handle. Today there are two call sites:
   - `handlePanicStop`, the serial path on the master and the ESP-NOW `PANIC_STOP` path on padawans;
   - `animationQueueTask`'s `ANIMATION_COMMAND::PANIC_STOP` case. No producer was found for it on 2026-12-14, but it is live code.

   A small `panicAndWakeDispatch()` helper keeps the two in step. The woken task sees `scriptIsLoaded()` false, goes idle (250 ms), and picks up the next queued script there.
4. **Check the notification slot is free.** Nothing else may use the dispatch task's default notification index. Confirm this by grep, and say so in the PR.
5. **QA plan.** In `.docs/qa/code-review-phase-c.md` § 2, add a case after case 3, "Next script after a panic". Run a 20 s single-board script, panic at +3 s, clear, and run a script on the other board. Expect the other board's `Loading script` within about 250 ms of its `Queueing` line. Also add the same check to `.docs/qa/release-regression.md` block C for future RCs.

## Acceptance criteria

- [x] `pio run -e lolin_d32_pro` and `pio run -e metro_s3` both build, and `pio test -e test` is green. No native test can drive the FreeRTOS wait (a TDD exception: RTOS/hardware), so the bench criteria below carry the proof.
- [x] Bench, human-gated: the repro above loads the next script within about 250 ms of `Queueing`, on the padawan and on the master (swap the roles of the two scripts). 120 ms on the padawan and 100 ms on the master (Bench, below).
- [x] Bench: phase-c § 2 cases 1–5 still pass. Long delays fire on time, with no catch-up burst, and panic stops within the stated bound.
- [x] Bench: release-regression block C (panic) passes on the build.
- [x] No `Animation Dispatch Stack HWM` warning during the bench runs.

## Out of scope

- **The server's NONE placeholder**, which keeps boards in step.
- **Waking the task on `queueScript`** while a script is loaded. A new script waits for the current one by design, and the idle case already wakes within 250 ms.
- **Panic latency itself**, the ≤ 250 ms + delay bound for stopping. It's unchanged here, though it improves as a side effect: after this task the woken loop exits the delay at once.
- **Other v1.3.0-RC.1 regression issues.** Each has its own decision in AstrOs.Server's `PLAN.md` § 1.3.0 RC.2 fixes and its Backlog.

## Verification

- `pio test -e test` green; `pio run -e lolin_d32_pro` and `pio run -e metro_s3` both build.
- Bench, on the two-board rig with an AstrOs.Server build of the day:
  1. Upload two 20 s scripts: A body-only (events on the master) and B core-only (events on the padawan).
  2. Run A, panic at +3 s, then Panic Clear.
  3. Run B.
  4. On both consoles, `Loading script` follows `Queueing` within about 250 ms. The padawan, which held A's placeholder, doesn't wait for its end.
  5. Repeat the other way round (run B, panic, clear, run A), so the master holds the long placeholder.
  6. Then run phase-c § 2 cases 1–5 and release-regression block C.

## Implementation checklist

- [x] Handle kept: `animationDispatchTaskHandle`, a `static std::atomic<TaskHandle_t>` stored after a `pdPASS`-checked create that logs and aborts on failure, like `random_effects_task` and the OTA tasks
- [x] `ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(nextDelayMs))` replaces the loop's `vTaskDelay`; the comment says why it's still a relative wait and what ends it early
- [x] `panicAndWakeDispatch()` at both `AnimationCtrl.panicStop()` call sites (`handlePanicStop`, `animationQueueTask`'s `PANIC_STOP`); `git grep "panicStop()"` finds no other caller
- [x] Notification slot free (below)
- [x] QA: `code-review-phase-c.md` § 2 case 3a; `release-regression.md` block C step 4, from 1.3.1 (from 1.3.0-RC.2 since Jeff's 2026-12-15 call, below); the `vTaskDelay` wording in phase-c § 2, random-span case 11's note and the `PLAN.md` Backlog item now says "relative wait"
- [x] `pio test -e test` green (664/664); both boards build; clang-format 18.1.8 clean on `src/main.cpp`
- [x] Code review: one fresh-context final review, no Critical, one Important (fixed; Implementation notes)
- [x] Bench (Jeff asked for it, 2026-12-14): the repro both ways round, phase-c § 2 cases 1–5 and 3a, release-regression block C, no `Animation Dispatch Stack HWM`. All pass (Bench, below)
- [x] PR #73 merged into `develop` 2026-12-14 (`739fa1f`). Jeff then moved T-016 from 1.3.1 into v1.3.0 (2026-12-15): it ships in v1.3.0-RC.2, cut by the `develop` → `main` PR, and the RC.2 regression re-run covers it in block C step 4

## Implementation notes (2026-12-14)

- **Notification slot (Task step 4).** `CONFIG_FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=1` on both boards, so index 0 is the only slot.
  - Nothing in `src/`, `lib/` or `lib_native/` uses task notifications. `components/mdns` notifies only `mdns_hostname_set`'s caller and its own task.
  - In ESP-IDF 5.5, the notification waits are inside their own tasks (`esp_ipc`'s `ipc_task`, the `esp_timer` task, pthread workers), or in APIs the dispatch path never calls (`pthread_join`, the console REPL, Ethernet, USB host, ping).
  - Nothing else holds the dispatch task's handle, so only a panic notifies it.
- **Ruling: the handle is atomic, stored from a local after the create check,** rather than a plain static passed straight to `xTaskCreatePinnedToCore` (Task step 1).
  - Why: `animationQueueTask`, one of the two panic callers, is created before the dispatch task. `main.cpp`'s cross-task globals are atomics (`isMasterNode`), and CLAUDE.md lists unsynchronised ones as fragile.
  - Cost if wrong: none in function. A panic in the instant between the create and the store skips the wake, which is the old behavior.
- **Ruling: a failed create aborts after logging,** as the checked creates do (CLAUDE.md recipe step 5). Cost if wrong: a board out of memory at boot reboots, instead of running with no script playback.
- **Ruling: the new phase-c case is 3a**, not an inserted case 4, so "phase-c § 2 cases 1–5" (above) and the RC.1 record's §2.1–§2.6 stay valid.
- **Ruling: release-regression block C step 4 starts at 1.3.1.** Block C repeats on every RC, and v1.3.0's RC.2 re-run, which has no T-016, would fail it. Superseded 2026-12-15: T-016 is in v1.3.0-RC.2 (Jeff), so step 4 now starts at RC.2.
- **Final review (2026-12-14, fresh context): no Critical issues, one Important, fixed.**
  - **Fixed:** case 3a and Verification above couldn't be run both ways round. Swapping roles needs a long script with events on the other board. Both now use two 20 s scripts, one per board, and check both consoles (the boards start in step). The case's "about 17 s later" is gone: the RC.1 repro measured 14.8 s from `Queueing` to `Loading script`.
  - **Accepted residual: a stale notification can shorten one wait of the next script.**
    - Trigger: the dispatch task is preempted in the microseconds between a wait ending and `scriptIsLoaded()`. While it's preempted, a PANIC and the next RUN are both processed, and `handlePanicStop` never blocks (no Maestro modules).
    - Effect: that pass loads the new script, and its first wait returns at once. Event 2 fires early; on a placeholder board, the placeholder is skipped.
    - No code change: clearing the count before `scriptIsLoaded()` only narrows the window. Closing it needs `AnimationController`'s panic generation, and the Contract pins that API.
  - Deferred minors are in the PR body: the Context's "about 20 s later" (the repro is 14.8 s), and `handlePanicStop`'s step-1 comment, which doesn't mention the wake.
- **Edge, unchanged in kind:** if `panicStop()`'s 5 s `animationMutex` take times out, the script queue isn't cleared (its ERROR says so). The woken task then loads the next queued script at once, where before it did so when the current delay ended. A fix needs `panicStop()` to report the timeout, and the Contract pins `AnimationController`'s API.

## Bench (2026-12-14)

Run by Claude at Jeff's request ("flash the controllers and run the qa"), driven like the v1.3.0-RC.1 regression's automated phase and with its tools.
- **Rig:** the two-board rig (master `…32:EC`, padawan `…1D:78`, both `metro_s3`) and AstrOs.Server's RC container `astros-rc` (`1.3.0-dev.1`).
- **Builds:** `08257b8` (`1.3.0-dev.210`), a normal build and a verbose (`ASTROS_VERBOSE_COMMANDS`) build, each written as app@0x10000 with blank otadata.
- **Afterwards:** both boards went back to `v1.3.0-RC.1` (`1f39ea8`), and the bench was handed back to AstrOs.Server's T-043 session.
- **Record:** in AstrOs.Server `.data/regression-1.3.0-RC.1/` (local): the drivers in `t016/`, the images in `fw/t016/`, and the timelines in `logs/t016-*.timeline`, read against `logs/master.log` and `padawan.log`.

**Normal build:**
- **Case 3a / block C step 4: pass.** Run A (body only, 20 s), panic at +3 s, clear, run B (core only, 20 s); then the other way round. `Queueing` → `Loading script`, by the boards' own clocks:

  | Run | Board that held the placeholder | Other board |
  |---|---|---|
  | A → panic → B | padawan: 120 ms | master: 90 ms |
  | B → panic → A | master: 100 ms | padawan: 120 ms |

  The two boards loaded within about 20 ms of each other. On RC.1 the same step took 14.8 s.
- **Block C, Maestro: all pass.**
  - 7: `dropped 0`, then `module 1 complete, 7 off(s) queued, 0 failed`; targets 0 and no `Turning off` until the recovery run.
  - 7a: the padawan logs `module 26 complete, 3 off(s) queued, 0 failed`.
  - 7b: relay ch0 held at target 10000.
  - 7d: the recovery run re-energized the servos, and they released 26.47 s after `Loading script`.
  - Run twice. The first run (21:25:44–21:26:23) reached AstrOs.Server T-043's QA container: same image and API, swapped onto the bench's ports for about two minutes. The re-run went through `astros-rc` and matched it.
- **Block C, random spans 6 and 9: pass.**
  - The master stops its 2 spans before the servo drain and the offs. Maestro ch1 goes to 0 and stays there.
  - The padawan stops its own 2 spans; the master logs `stopped 0`.
  - In the run-and-panic burst, both arrive in one serial read, and the panic lands 30 ms after `Queueing`, before the load. The plan predicts this.

**Verbose build:**
- **Phase-c § 2: all pass.**
  - 2.1: deltas 200–210 ms (mean 200.3), drift 10 ms over 30 steps.
  - 2.2: 0 / 5000 / 5100 / … / 5400 ms, with no catch-up burst. The notification wait is still a relative delay.
  - 2.3: no `command val` or `Queueing servo` after `Panicing!`.
  - 2.4: each script plays both its commands. C, queued while A was mid-wait, loaded only after A's last command, so queueing doesn't wake the wait.
  - 2.5: after 2 min idle, `Loading script` comes 170 ms after `Queueing`.
- **Spans 6 and 9, per-command checks: pass.** No span servo command and no GPIO send after the panic, on either board.
- **Maestro 7c: pass.** At 1.25 s the panic landed mid-burst:
  - Four servos were set, then `dropped 0`, the 7 offs, and one `Setting servo 2` after them. That's the plan's "at most one".
  - The next run's panic released servo 2. Every servo read target 0 at the end.
  - At 1.40 s and 1.55 s the panic came after the burst.
  - Not a T-016 effect: servo 2's command was fetched before the panic, and the panic's task preempted the dispatch task between the fetch and the send. That's T-004's accepted window; a woken pass finds the events cleared and fetches nothing.
  - Plan wording, for later: this late command reached `servoQueueTask` before the second drain could catch it. The plan names only the "already dequeued" path for the one allowed `Setting` line.

**Whole session:**
- **No problems logged:** no `Stack HWM` warning, no task watchdog, no Guru Meditation, no queue failure.
- **Issue 1 on every USB reset:** the padawan's first boot after each USB reset aborted in `ESP_ERROR_CHECK` on the SD mount (`sdmmc_io_reset: unexpected return: 0x102`), and its second boot came up. That's RC.1 regression issue 1 (Backlog), as on RC.1.
