# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

AstrOs.ESP is ESP-IDF firmware (built via PlatformIO) for the AstrOs astromech animation and operating system — it runs on ESP32-class boards embedded in animatronic droids and coordinates servos, GPIO, I²C, OLED displays, and serial peripherals, with ESP-NOW mesh networking between nodes.

## Branching and merge workflow

- **`develop` is the integration branch.** Feature work branches off `develop` and merges back via pull request. Branch names carry the story ID: `feature/T-NNN-<slug>` (`ci/...` and `fix/...` prefixes keep working for their kinds of work). One story per branch: bring `develop` up to date with `origin/develop`, then `git switch --no-track -c feature/T-NNN-<slug> develop`. PR title: `T-NNN: <story title>`, with verification evidence in the body.
- **Doc-only carve-out:** changes limited to `CLAUDE.md`, `README.md`, `PLAN.md`, `.docs/`, or other prose files may be committed directly to `develop`. Anything build-affecting always rides a branch + PR.
- **`main` is reserved for release-candidate cuts.** Direct commits to `main` are forbidden — they bypass the RC build pipeline that fires on `push: branches: [main]` and would pollute the RC stream. Always integrate through PR.
- **`release/rel_X.Y` branches** are cut from `main` when a version is ready to ship. Bug fixes for a released line target the relevant `release/rel_*` branch; forward-port vs backport is decided case-by-case.
- **PR validation** (`.github/workflows/pr-validation.yml`) runs on pull requests targeting `main`, `develop`, or `release/rel_*`. All four checks — native unit tests, both-board build matrix, AstrOsMessaging native-purity guard, and clang-format on changed files — must pass before merge.
- **When using Claude Code to commit on this repo:** always confirm `git branch --show-current` is not `main` before committing. If it is, stop and switch to `develop` (or a feature branch) first.

### Release workflow

1. **RC builds** — every push to `main` triggers `.github/workflows/rc-build.yml`, which auto-tags `v<BASE>-RC.<N+1>` and publishes a GitHub Pre-release with six artifacts (3 per board × 2 boards).
2. **Cutting a release** — create a `release/rel_X.Y` branch from `main` and push. `.github/workflows/release-build.yml` auto-tags `vX.Y.0` and publishes a full GitHub Release with the same six artifacts.
3. **Patch releases** — push a bug-fix commit to `release/rel_X.Y`. The workflow auto-tags `vX.Y.<N+1>`.
4. **After cutting a release branch** — open a PR on `develop` that bumps the `VERSION` file to the next planned minor (e.g., `1.0.0` → `1.1.0`). This is a manual step, not automated.
5. **Cache warming** — `.github/workflows/cache-warm.yml` runs weekly (Monday 06:00 UTC) to keep the PlatformIO cache warm. Can also be triggered manually.

## Build / flash / test

PlatformIO is the canonical build driver (see `platformio.ini`). Three environments exist:

| Env | Target | Purpose |
|---|---|---|
| `lolin_d32_pro` | ESP32, 8 MB flash, `partition_8mb.csv` | Original board |
| `metro_s3` | Adafruit Metro ESP32-S3, 16 MB flash, `partition_16mb.csv` | Newer board |
| `test` | `platform = native`, googletest | Host-side unit tests |

Commands:

```bash
pio run -e metro_s3                  # build firmware for metro_s3
pio run -e metro_s3 -t upload        # build + flash
pio device monitor -e metro_s3       # serial monitor (115200, esp32_exception_decoder)
PLATFORMIO_BUILD_FLAGS="-D ASTROS_VERBOSE_COMMANDS" pio run -e metro_s3 -t upload  # bench build: per-command log lines (T-011)

pio test -e test                     # run all native unit tests
pio test -e test -f test_native      # run a specific test folder
pio test -e test --filter "*servo*"  # run tests matching a pattern
```

Native tests require a host C++ toolchain. On Windows this is mingw-w64 via MSYS2 (see `README.md`); on Linux any recent g++ works. The `test` env pins `-std=gnu++2a`.

Per-command log lines (`… command val`, `Sending Command` (GPIO, I2C), `Queueing servo command`, `Setting servo …`, `I2C Command received on queue`) go through `ASTROS_LOG_CMD` (`lib/AstrOsUtility_ESP/include/AstrOsCommandLog.h`): compiled out of normal builds (they throttled the queue tasks at 115200 baud), INFO in bench builds with `-D ASTROS_VERBOSE_COMMANDS`. The bench QA plans that read those lines (`random-span-events.md`, `maestro-servo-release.md`, `code-review-phase-c.md`) need the flag.

There is no separate linter configured — rely on the compiler warnings emitted during `pio run`. Per-board `sdkconfig.<env>` files are committed; do not edit `sdkconfig` directly, edit the board-specific one.

Adding a new board means adding a new `[env:...]` block *and* supplying **all pin defines** as `build_flags` (`TX_PIN_1`, `RX_PIN_1`, `SDA_PIN`, `SCL_PIN`, `GPIO_PIN_0..9`, `RESET_PIN`, …). Pin assignments are compile-time constants, not runtime config.

## Architecture

### The wiring-harness pattern

`src/main.cpp` is meant to be plumbing. It:

1. Creates the FreeRTOS queues that cross domains (animation, service, interface-response, serial channels, servo, i2c, gpio, espnow, OTA).
2. Spawns every task pinned to a core — most I/O and control tasks on core 1, the ESP-NOW receive path and astros UART RX on core 0. Stack size, priority and core for every task live in the `xTaskCreatePinnedToCore` calls in `app_main`, one table.
3. Creates the `esp_timer` timers — polling (master node, 2 s), maintenance, servo shutdown.
4. Hands queue handles to the singletons in `lib/` and lets them talk to each other through the queues.

Today it is ~2400 lines and still holds a lot of domain logic (the dispatch switch, the interface handlers, the Maestro module registry, the ESP-NOW glue). That logic is moving out one domain at a time, following "Extracting a domain from main.cpp" below; `lib/RandomEffectsController` is the first. When tracing a feature, start at `main.cpp` to find which queue/task handles the entry point, then jump into the relevant lib.

### Library layout (what each thing owns)

Each lib is classified **PURE** (no ESP-IDF/FreeRTOS/driver includes; compiles under `[env:test]`), **MIXED** (algorithmic logic plus ESP-IDF/FreeRTOS wiring), or **HARDWARE-ONLY** (driver code that can only build on-target). PURE libs live in `lib_native/`; everything else stays in `lib/`.

| Lib | Class | Summary |
|---|---|---|
| `lib_native/AstrOsMessaging` | PURE | Wire-format serializers/parsers for serial + ESP-NOW. |
| `lib_native/AstrOsSerialProtocol` | PURE | Decodes validated UART messages into `DecodedCommand` / `DecodeReject` records. |
| `lib_native/AstrOsUtility` | PURE | String, path (`AstrOsPathUtils`), servo, and file utilities. |
| `lib_native/AstrOsLogging` | PURE | `AstrOsLogger` fn-ptr struct for optional diagnostics injection into PURE libs. |
| `lib_native/AstrOsAnimationCommands` | PURE | Pipe-delimited command template parsers (`AnimationCommand`, `SerialCommand`, `I2cCommand`, `GpioCommand`, `MaestroCommand`), used by both `AnimationController` and `Modules`; plus `RandomCommands` (random span types 6/7, rich `{ error, cmd }` parse results), used by `lib/RandomEffectsController` (T-009). |
| `lib_native/AstrOsRandomEffects` | PURE | Random span decisions with an injected RNG: the servo move rule, gap draws, travel-stretched gaps, and `RandomSpanTable` (fixed-capacity table of active spans), owned by `lib/RandomEffectsController` (T-009); plus its admission checks, clear fence and change strings (`RandomSpanAdmission.hpp`). |
| `lib_native/AstrOsAnimationEngine` | PURE | Script parsing, script-ID circular queue (`ScriptQueue`), and event dispatch (`getNextCommand`). The pure orchestration logic behind `AnimationController`. |
| `lib_native/AstrOsEspNowProtocol` | PURE | Decodes validated ESP-NOW packets into `HandlerResult { InterfaceMessage, diagnostic }` records. Dispatches by packet type and enforces role gating on master-vs-padawan-only types; peer-state-entangled handlers (registration, poll) remain in `AstrOsEspNow`. |
| `lib_native/AstrOsEspNowPeers` | PURE | `PeerList` class wrapping the bounded peer vector with named operations (`add`, `contains`, `findByMac`, `resetPollCycle`, `markPollAckReceived`, `listUnacked`). Holds no locks — `AstrOsEspNow` wraps each call with `peersMutex`. Also owns the relocated `espnow_peer_t` struct (NVS wire format, shared with `NvsManager.c` via `espnow_peer.h`). |
| `lib/AstrOsUtility_ESP` | MIXED | ESP-side helpers — `logError`, `makeEspLogger`, `ASTROS_LOG_CMD` (`AstrOsCommandLog.h`, T-011). |
| `lib/AstrOsSerialMsgHandler` | MIXED | Thin adapter: validates, calls `AstrOsSerialProtocol`, hands responses to the interface-response queue. |
| `lib/AstrOsEspNow` | MIXED | ESP-NOW mesh: peer registration, polling (master → padawans), fragmentation (respects the 250 B ESP-NOW payload limit via a 20 B header + 180 B payload scheme), callbacks for send/recv. Single-record packet decoding delegates to `AstrOsEspNowProtocol`. |
| `lib/RandomEffectsController` | MIXED | Runs random spans (script types 6/7) on `random_effects_task`: owns its queue at both ends (`Submit` from the dispatch loop, the task loop), the span table and clear fence under its mutex, and `StopAll` for panic and config reload. The decisions are in `lib_native/AstrOsRandomEffects`. Pilot of "Extracting a domain from main.cpp". |
| `lib/AnimationController` | MIXED | Thin adapter: wraps `AstrOsAnimationEngine` with a FreeRTOS mutex (`animationMutex`) and atomic flags. Owns file I/O (script loading via `AstrOsStorageManager`) and the panic-stop safety contract. |
| `lib/AstrOsStorageManager` | MIXED | NVS for config + FAT/SD for scripts. Exposes `AstrOs_Storage` singleton. Peer configs, service config, controller fingerprint. |
| `lib/Modules` | MIXED | Hardware abstractions: `SerialModule`, `I2cModule`, `GpioModule`, `MaestroModule`. Each owns a queue-consumer loop. |
| `lib/AstrOsDisplay` | MIXED | SSD1306 OLED rendering. Pushes `queue_msg_t` entries into the `i2cQueue`. |
| `lib/Pca9685` | HARDWARE-ONLY | PCA9685 servo driver on top of `I2cMaster`. Two boards at `0x40`/`0x41`. |
| `lib/I2cMaster` | HARDWARE-ONLY | Serialises bus access with a FreeRTOS semaphore (1000 ms timeout). Legacy ESP-IDF I²C API. |
| `lib/SoftwareSerial`, `lib/Uuid` | HARDWARE-ONLY | Support libs. |
| `components/ssd1306`, `components/mdns` | — | ESP-IDF components (not PlatformIO libs). Kept here rather than as `idf_component.yml` dependencies. |

### Adding a new extracted (PURE) lib

When pulling pure logic out of a MIXED lib, follow this pattern (piloted on `AstrOsSerialProtocol`):

1. **Create the lib directory under `lib_native/`** with `include/`, `src/`, and a `README` stating the purity rule and listing the forbidden include prefixes. PURE libs always live in `lib_native/`, never in `lib/`. PlatformIO discovers them via the `lib_extra_dirs = lib_native` setting in `platformio.ini`.
2. **Register it with the CI purity guard** — append the `lib_native/` path to the `PURE_LIBS` array in `.github/workflows/pr-validation.yml` (`native-purity` job).
3. **Prefer rich return values over logger injection** — return a struct describing what happened (e.g., `{ commands, rejects }` or `{ valid, reason }`) and let the MIXED caller log at the boundary with `ESP_LOGW`/`ESP_LOGE`. Only reach for `lib_native/AstrOsLogging`'s `AstrOsLogger` struct when diagnostics truly must live next to the logic (tight loops, complex internal state).
4. **Add native tests** under `test/test_native/` — the `[env:test]` target auto-discovers them.

### Extracting a domain from main.cpp

When a feature's logic lives in `main.cpp`, move it into a domain lib so `main.cpp` stays the wiring harness. The pattern was piloted on `lib/RandomEffectsController` (T-009): read it as the worked example. Each move is its own task and changes no behavior.

1. **Split pure from MIXED.** Decisions that need no FreeRTOS or ESP-IDF go in a `lib_native/` lib with native tests (the recipe above). Everything that takes a lock, waits on a queue, or logs goes in a MIXED lib: a new `lib/<Domain>Controller/` with a `library.json` and a `README` (classification, threading, queue ownership), or an existing MIXED lib the domain clearly belongs to (`AnimationController`, `AstrOsEspNow`, an OTA lib). `library.json` dependencies name other libs by their `library.json` `name`, or by folder name when they have none (`Modules`). PlatformIO doesn't check the list (it follows `#include`s), so treat it as documentation.
2. **One global object, two-step init.** `extern <Domain>Controller <Domain>Ctrl;`, with copy deleted. Its constructor runs before `app_main`, in no defined order relative to other files' globals, so it may only size its own members (vectors, tables): no FreeRTOS calls, no logging, no other globals. All of that goes in `bool Init(const <domain>_config_t &config)`, which `init()` calls once the queues exist, aborting on false. New controllers use PascalCase public methods, `trailing_` member names, and `static const char *TAG = "<Domain>";` in the `.cpp`. Older libs use other styles (`AstrOs_` globals, camelCase methods, `esp_err_t` inits) and aren't renamed.
3. **Queues: own the domain's own queue at both ends; take shared queues as handles.**
   - A queue whose only producers are `main.cpp` or this lib moves in. The controller creates it and keeps its message struct private. It exposes the producer as a method (`Submit(...)`: malloc, a bounded send, free on failure) and runs the consumer loop in a private `run()` behind `static void TaskEntry(void *arg)`, with the high-water-mark check inside.
   - A queue that other domains also feed stays created in `main.cpp` and comes in through the config; the controller may still run its consumer loop. Examples: `servoQueue` (dispatch, random spans, servo test, panic's drain), `gpioQueue`, `otaQueue`.
   - If it's unclear which kind a queue is, stop and ask: it's an architectural decision.
4. **Dependencies run both ways.**
   - What `main.cpp` still owns (other domains' queues, the Maestro module map) comes in through the config struct, as values or plain function pointers (like `astros_espnow_config_t`). A callback whose failures log differently returns a reason enum, not `bool` (`MaestroChannelRead`).
   - Another lib's global (`GpioMod`, `AnimationCtrl`) is called directly, from methods only, never from the constructor.
   - When `main.cpp` or another controller still needs the moved state, give the new controller a method that does the job (`PanicAll()`, `ReadChannel(...)`). Never expose the raw map or mutex. The ordering decision stays at the call site.
   - When the domain behind an earlier controller's config callback moves into a lib, replace the callback with a direct call to the new global and delete the config field. For example, `readMaestroChannel` becomes a call on the Maestro controller.
5. **`main.cpp` keeps one line per touchpoint:** the `Init` call in `init()`, the `xTaskCreatePinnedToCore` line in `app_main` (checked against `pdPASS`, aborting on failure, like the OTA tasks), and a one-line call wherever the domain is triggered (a dispatch case, a panic step, a service command). Ordering comments (panic order, lock order) stay at the call site, where the order is decided.
6. **Diagnostics are getters.** Failure counters are atomics on the controller; `maintenanceTimerCallback`'s error line reads them.
7. **Prove the move changes no behavior.**
   - Diff the moved bodies with the renames mapped back:
     - `git show <base>:src/main.cpp | sed -n '<first>,<last>p' > old.cpp`
     - map the new file's identifiers back to the old names with `sed 's/table_/randomTable/g; …' > new_mapped.cpp`
     - `diff -w old.cpp new_mapped.cpp`
     - expect only member signatures, injected calls, and locals that became members
   - The accepted log change is the console prefix (the lib's `TAG`). Check QA plans that quote prefixes, and list any reworded line in the story.
   - `git grep` every old identifier, comments included.
   - Run the native suite and both board builds, then the domain's bench cases.
8. **Update** the lib table above and the story's checklist in `../AstrOs.Server/.docs/releases/1.4/esp-main-decomposition/extract-domains/` (the remaining domains are its stories).

### Runtime roles: master vs padawan

Every node boots into one of two roles, set at runtime from storage:

- **Master** — one per deployment. Polls padawans every 2 s (the `pollingTimer`), owns the interface UART, runs serial channel 1 at the AstrOs interface baud (115200).
- **Padawan** — everything else. Serial channel 1 defaults to 9600.

The role flag is `isMasterNode` in `main.cpp`. Touching it or the role-specific init paths means thinking about both sides.

### Queue message ownership (important)

Queues carry POD structs (`queue_msg_t`, `queue_serial_msg_t`, `astros_interface_response_t`, …). Several of them contain **raw `malloc`'d pointers** (`uint8_t *data`, `char *originationMsgId`, etc.). The convention is:

- **Producer** `malloc`s, `memcpy`s, calls `xQueueSend`. If send fails, producer frees.
- **Consumer** task must `free()` the embedded pointers *after* processing the dequeued message.

An April 2026 code review (removed in be46124; `git show be46124^:.docs/code-review/code-review.md`) catalogs several places where consumers currently fail to free — when adding or modifying queue consumers, make sure the ownership handoff is explicit and matches that convention.

### Known-fragile areas

The April 2026 code review (removed in be46124; `git show be46124^:.docs/code-review/code-review.md`) is a comprehensive review with P0–P3 findings. Skim it before making changes in any of these areas:

- `main.cpp` timer callbacks (`pollingTimerCallback`, `animationTimerCallback`) — leak hazards + stack pressure.
- `AstrOsEspNow` peer list — no mutex protecting `peers` vector.
- `AnimationController` — some state fields read outside the mutex.
- `NvsManager.c` `setKeyId` — assumes peer index < 100.
- Globals in `main.cpp` (`displayTimeout`, `discoveryMode`, `isMasterNode`, `rank`, `maestroModules`) — accessed cross-core without synchronisation.

When touching these files, prefer fixes that also resolve the relevant review item over drive-by changes.

## Conventions worth knowing

- **String buffers**: the codebase mixes `malloc`/`free` (idiomatic for C buffer payloads) and `new`/`delete` (C++ objects like `MaestroModule`, `CommandTemplate`). Stick with the existing style of the file you're editing; don't cross the streams within one allocation path.
- **Exceptions are effectively disabled**. Avoid `try`/`catch` in new code. Prefer `strtol` + `errno` over `std::stoi`; an uncaught exception will take down the whole FreeRTOS task.
- **Blocking on `portMAX_DELAY`** is used in several places but is a known footgun — prefer `pdMS_TO_TICKS(...)` timeouts with a log-on-failure path for new code.
- **Task stack sizes** live in the `xTaskCreatePinnedToCore` calls in `main.cpp`. Every task has a high-water-mark check that warns at 500 bytes remaining — if you see that warning in logs, bump the stack rather than chasing the symptom.
- **Logging**: use `ESP_LOGI/W/E(TAG, ...)`. Each file defines its own `TAG`. `main.cpp` uses `AstrOsConstants::ModuleName`. A new line logged per command or per change on the dispatch or queue-task path uses `ASTROS_LOG_CMD` (T-011), so it costs nothing in normal (flag-off) builds; the existing `ESP_LOGD` per-command lines (e.g. the servo and GPIO `… Command received on queue`) stay compiled out even with the flag. Deliberate INFO exceptions: `Random span started` (per span) and `NONE command queued` (Backlog). Failure lines name the command they concern, since the per-command lines aren't there to give context.

## Things that are *not* in the repo

- No Cursor / Copilot rules.
- A pre-commit hook at `.githooks/pre-commit` auto-formats staged C/C++ files with clang-format. Activate once per clone: `git config core.hooksPath .githooks`. The hook is opt-in — it does nothing until `core.hooksPath` is set.
- No submodules (`.gitmodules` is empty).
- GitHub Actions CI lives under `.github/workflows/` — PR validation, RC builds, release builds, and weekly cache warming (see the Release workflow section; the CI design was removed in T-057; `git log --diff-filter=D --oneline -- '*ci-pipeline-design*'` finds it).

## Workflow (MANDATORY)

**NEVER write implementation code without a story whose ready text is committed on the server repo's `develop` (status `ready` or later).** Quick-tier fixes are the only exception. The workflow is AstrOs.Server's, shared by both repos: [`../AstrOs.Server/.docs/agentic-workflow.md`](../AstrOs.Server/.docs/agentic-workflow.md); this repo's [`.docs/agentic-workflow.md`](./.docs/agentic-workflow.md) is a pointer to it and to the recipe for finding removed history. Ids T-001 to T-016 are this repo's history; new ids are shared.

> **Note on plan mode:** Claude Code's in-session plan mode writes ephemeral working drafts to `~/.claude/plans/<session>.md`. Those are scratch. The committed story file is the source of truth.

### Where the work is

- **Story files live in the server repo**, in `../AstrOs.Server/.docs/releases/<version>/<initiative>/<epic>/T-NNN-<slug>.md`. This repo's are the ones with `repo: esp` or `repo: both` front matter. Start at `../AstrOs.Server/.docs/releases/1.4/README.md`. Out-of-release candidates: `../AstrOs.Server/.docs/BACKLOG.md`, area "AstrOs.ESP (firmware repo)".
- **Ids** come from `../AstrOs.Server/.docs/releases/next-id`. Taking one bumps that file in the same server commit; ids are never reused.
- **Status changes are doc-only commits to server `develop`**: every change to a story's front matter, every stub or ready text, every regenerated README. Run the generator of the checkout you commit in: `node ../AstrOs.Server/.docs/tools/release-overview.mjs` when the server checkout is on `develop`, otherwise `node ../AstrOs.Server-develop/.docs/tools/release-overview.mjs`. Its `--check` must exit 0. When the server checkout is on another branch, commit through `../AstrOs.Server-develop` (`git worktree add ../AstrOs.Server-develop develop` in the server repo, created on first need). The develop worktree `../AstrOs.Server-develop` exists only while the server checkout is on another branch; remove it (`git worktree remove ../AstrOs.Server-develop`, in the server repo) once that checkout is back on `develop`. Update `develop` in whichever checkout has it; if local status commits have diverged from `origin/develop`, ask Jeff to push before you merge.
- **This repo's branches** stay `feature/T-NNN-<slug>`, one story per branch, PR title `T-NNN: <title>`. A `both` story gets a branch with the same name in each repo. A branch here changes code, tests, `.docs/qa/` and `.docs/protocol.md`; it never edits a story's front matter or the server's generated READMEs and `PLAN.md`.
- **Jeff pushes every branch, in both repos, from VS Code.** Never run `git push`. Name the branches and commits that are ready, ask Jeff to push, and `git fetch` to confirm before opening a PR.
- **Push `develop` before a story's PR.** Bring `develop` up to date with `origin/develop`, then `git switch --no-track -c feature/T-NNN-<slug> develop`. A branch cut from `develop` carries every `develop` commit not yet on GitHub (`git log --oneline origin/develop..develop`). Before the PR opens, name them and ask Jeff to push `develop` first, or the PR's diff includes them.
- **A story's status is its front matter on server `develop`; the repo wins over memory.**
- **Flip `status:`** as the server's Workflow § Story status says: `in-progress` at branch cut, `in-review` with `pr:` at PR open, `done` after the merge.
- **`done` only after the merge.** A story is `done` once Jeff has merged its PR (the first session that sees the merge flips it, on server `develop`) and its Verification runs green. A bench or droid check still owed after the merge goes in the server `PLAN.md`'s Open checks.
- **Status lives in the server repo's `PLAN.md`** (Status, Open checks, Log); this repo's `PLAN.md` carries only the firmware Status block and its Log. Both `PLAN.md` files are authoritative over agent memory: when they disagree with memory, `PLAN.md` wins.

### Session ritual

- **Open:** read this repo's `PLAN.md` and the 1.4 README in the server repo (`../AstrOs.Server/.docs/releases/1.4/README.md`, as on server `develop`) and the Open checks in `../AstrOs.Server/PLAN.md`, and state current status — active work, story in progress, what's next — before touching code.
- **Close:** update this repo's `PLAN.md` Status block; this repo's `PLAN.md` Log holds firmware-only events (releases, RCs, version bumps), and the server's `PLAN.md` gets the story's Log entry (added at the top) and Open checks, on server `develop`. Quick fixes stay out of the Log. Say whether either `develop` has unpushed status commits. A session that ends without this is not finished.

### Three tiers

- **Quick** — small, minimally invasive fixes during bench testing or feature review: logging tweaks, wording/copy changes, typo corrections, stack-size bumps driven by an observed high-water-mark warning. No artifact; fix directly on the active branch. If it grows, stop and promote to a story.
- **Story** — anything else that passes the five sizing rules as one unit. One file in the server repo's release tree, from `../AstrOs.Server/.docs/templates/task.md`.
- **Epic / initiative** — work that fails the sizing rules. Run a seam session (`superpowers:brainstorming`) to turn its `planned` stubs into `ready` stories before implementing anything. Split at the natural firmware seams — wire format + native tests, then queue producer/consumer wiring, then hardware integration + QA — so each story compiles and ships on its own.

### Story rules

- The story's Context / Contract / Task / Acceptance criteria / Out of scope / Verification sections are written and **committed before implementation code**, on server `develop`, with `status: ready`. The Implementation checklist is added when work starts; check off + commit as work proceeds. A `repo: esp` story's Implementation checklist and Contract amendments are doc-only commits on server `develop` (through `../AstrOs.Server-develop` when the server checkout is on another branch).
- **Sizing rules** (all must hold, else split): one session with headroom; zero unmade architectural decisions; independently verifiable; pinned interfaces; a diff small enough that it will actually be read.
- Treat the **Contract** section as immutable — wire formats shared with AstrOs.Server, NVS layouts on already-flashed boards, queue-ownership rules, PURE-lib purity. If it seems wrong, stop and raise it — do not adapt it silently. If a needed contract doesn't exist, designing it is its own story.
- Respect **Out of scope**. Adjacent improvements — including tempting fixes from the code-review catalog in files the story touches — go in a note or `../AstrOs.Server/.docs/BACKLOG.md` on server `develop`, not the diff, unless the story is about that finding.
- Never make an architectural decision mid-story. If one surfaces, stop, state the options, and wait.
- A story is done only when its PR has merged and its **Verification** section runs green — never claim completion without running it. Done also includes updating the owning feature's QA plan in `.docs/qa/`, then, after the merge, setting the story's `status:` to `done` on server `develop`.
- If the diff is ballooning past what the story implies, stop and propose a split.

## QA Test Plans

For each feature, create a manual QA test plan in `.docs/qa/` with a descriptive filename (e.g., `ota-upgrade.md`, `animation-queueing.md`). Each plan should include:

- **Preconditions**: required state/setup before testing
- **Step-by-step test cases**: numbered steps with specific user actions
- **Expected results**: what should happen after each step or group of steps
- **Edge cases / negative tests**: invalid inputs, error states, boundary conditions

QA plans should be committed alongside the feature work they cover. Completing a task includes updating the owning feature's QA plan (or creating it if the feature is new) — the feature plans are the living regression suite; there is no per-task QA intermediate.

For features that touch native-testable code (`lib_native/AstrOsMessaging`, pure utilities in `lib_native/AstrOsUtility`), add or extend native unit tests in `test/test_native/` as the first line of defense. QA plans cover the end-to-end hardware behavior on top of that — they don't replace native test coverage.

## Skills & Subagents

Use the following skills and subagents as part of the development workflow:

- **Brainstorming** (`superpowers:brainstorming`): Always brainstorm before building new features — this is also the vehicle for seam-discovery sessions that decompose project-tier work into tasks.
- **Write Plan** (`superpowers:writing-plans`): Use when authoring an epic's stories. The output lands as story files in the server repo's `.docs/releases/` tree (template: `../AstrOs.Server/.docs/templates/task.md`), not standalone plan documents.
- **Execute Plan** (`superpowers:executing-plans`): Use to execute written implementation plans with review checkpoints.
- **TDD** (`superpowers:test-driven-development`): Applies to code that compiles under `[env:test]` — today that is primarily `lib_native/AstrOsMessaging` and pure utility code in `lib_native/AstrOsUtility`. When adding new logic that *could* live in a native-testable lib, default to putting it there so tests can cover it. For code that touches FreeRTOS, ESP-IDF drivers, or hardware, use QA plans instead.
- **Feature Dev** (`feature-dev:feature-dev`): Use for guided feature development with codebase understanding and architecture focus.
- **Debugging** (`superpowers:systematic-debugging`): Use systematic debugging for any bug, test failure, or unexpected behavior before proposing fixes.
- **Verification** (`superpowers:verification-before-completion`): Always verify before claiming work is done or creating a PR. Run tests and confirm output — evidence before assertions.
- **Code Review** (`superpowers:requesting-code-review`): Request a code review after completing significant features or before merging.
- **Parallel Agents** (`superpowers:dispatching-parallel-agents`): Use parallel agents for independent tasks that can be worked on without shared state or sequential dependencies.