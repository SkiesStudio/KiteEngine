# KiteEngine: Instructions for Gemini

- Latest user instructions define authority; root [`ROADMAP.md`](ROADMAP.md) is the single source of truth for milestone execution order.
- Active milestone plans and architecture specifications live under [`docs/milestones/README.md`](docs/milestones/README.md); completed milestones and historical reviews are archived in Git history.
- Wrap every multi-second build, test, capture, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` (120-second per-step inactivity watchdog that kills silent/stalled process trees immediately).
- Preserve unrelated working files, use explicit staging (`git add <paths>`), and make coherent local commits (one checkpoint/behavior per commit; do not push unless requested).
- Report only directly observed command/test results; unavailable compiler, GPU, or interactive UI verification must be labeled `NOT RUN`.
- Write code, comments, repository docs, and commit messages in English; communicate with the user in their chosen language.
