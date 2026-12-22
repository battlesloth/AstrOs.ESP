# Agentic Development Workflow

This repo has no workflow document of its own. AstrOs.Server's is the one both repos follow: [`../AstrOs.Server/.docs/agentic-workflow.md`](../../AstrOs.Server/.docs/agentic-workflow.md) (a sibling checkout of this repo). It owns the sizing rules, the tiers, story files, ids, status commits and the session ritual. `CLAUDE.md`'s Workflow section here carries the standing orders for this repo.

- **Stories.** This repo's stories are the files with `repo: esp` or `repo: both` front matter under `../AstrOs.Server/.docs/releases/`. Start at `../AstrOs.Server/.docs/releases/1.4/README.md`. The backlog is `../AstrOs.Server/.docs/BACKLOG.md`, area "AstrOs.ESP (firmware repo)".
- **Ids.** `T-001` to `T-016` are this repo's history. New ids are shared by both repos and come from `../AstrOs.Server/.docs/releases/next-id`.
- **Removed history.** This repo's task files, plans and completed plans were removed in T-057, and `PLAN.md`'s old Log and project sections went with its rewrite. Git keeps them. To read a deleted file:

  ```bash
  git log --diff-filter=D --oneline -- <old path>   # names the commit that deleted it
  git show <sha>^:<old path>                        # prints the file as it was before that commit
  ```

  `PLAN.md` was rewritten, not deleted: `git log --oneline -- PLAN.md` lists the T-057 commit, and `git show <sha>^:PLAN.md` prints the old one. The old task files are under `.docs/tasks/completed/T-NNN-*.md`; the old plans are under `.docs/completed-plans/`.
