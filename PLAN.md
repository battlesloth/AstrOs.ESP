# AstrOs ESP Firmware — Plan

Work: ../AstrOs.Server/.docs/releases/1.4/README.md (stories for both repos; this repo's are repo: esp)

## Status

Active:  v1.3.0 is released (2026-12-16): `release/rel_1.3` from `main` at `2c49432`, the RC.2 commit, with AstrOs.Server 1.3.0. `VERSION` is 1.3.1 (PR #75), so the next RC is v1.3.1-RC.1; no firmware change is planned for 1.3.1. Planning for 1.4 is in the server repo's release tree (`../AstrOs.Server/.docs/releases/1.4/`), stories for this repo being `repo: esp` or `repo: both`. All planned (stubs) except T-057 (this switch): `esp-main-decomposition` (T-144–T-150, one per domain left in `main.cpp`), `firmware-robustness` (T-075–T-079), `script-command-safety` (T-072), `serial-link-recovery` (T-061–T-063), `kangaroo-action-codes` (T-108), and the `web-log-viewer` firmware parts (T-091, T-093, T-096, T-097, T-100)
Now:     T-057 (this repo's docs point at the shared tree): its doc-only commits are on `develop`, and its small PR (two code comments that cited removed plans) is still to open
Next:    The 1.4 firmware stories each wait for their epic's seam session in the server repo. Jeff's test of v1.3.0 on a real droid with a Raspberry Pi, and the triage of what it finds, runs in the server's `PLAN.md` Open checks
Blocked: nothing
Last:    2026-12-22 — T-057: this repo's `.docs/` plans and tasks removed; `PLAN.md`, `CLAUDE.md`'s Workflow and `.docs/agentic-workflow.md` point at the server's tree. 2026-12-16 — v1.3.0 released after the RC.2 re-run's phase 1 passed; the bench shut down. Both boards stay on RC.2 (the v1.3.0 build)

## Log

- 2026-12-22 T-057 — Point AstrOs.ESP at the shared release tree and remove its old plan files
  - `.docs/completed-plans/`, `.docs/plans/`, `.docs/tasks/` and `.docs/templates/` are deleted. `.docs/qa/`, `.docs/protocol.md` and `.docs/agentic-workflow.md` stay, the last one now a pointer to the server's workflow.
  - `PLAN.md` is now the title, the Work line, Status and Log. The task lists, the project sections, Completed projects and the Log entries before T-057 are gone.
  - `CLAUDE.md`'s Workflow section is restated for the shared tree; its other rules are unchanged.
  - The `.docs/qa/`, `.docs/protocol.md` and `scripts/README.md` references to the removed files are dropped or reworded. A small PR still to open rewrites the two code comments that cited them (`test/test_native/astros_string_utils_tests.cpp`, `scripts/version_gen.py`).

Older entries (before T-057) are in the `PLAN.md` this story replaced: see `.docs/agentic-workflow.md`, "Removed history".
