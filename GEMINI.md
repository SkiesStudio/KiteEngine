# KiteEngine: Instructions for Gemini

- Latest user instructions define authority; root [`ROADMAP.md`](ROADMAP.md) is the single source of truth for milestone execution order.
- Active milestone plans and architecture specifications live under [`docs/milestones/README.md`](docs/milestones/README.md); completed milestones and historical reviews are archived in Git history.
- Wrap every multi-second build, test, capture, benchmark, and export command with `python scripts/run_with_watchdog.py --inactivity-timeout 120 -- ...` (120-second per-step inactivity watchdog that kills silent/stalled process trees immediately).
- Optimize build and test execution time: use at least `-j 8` for builds (`cmake --build build --config <Config> -j 8`) and pure-CPU CTest runs (`-L cpu -j 8`); keep GPU tests sequential (`-L gpu -j 1`) to avoid GPU/PSO-cache contention, and never re-run already-passing tests when fixing an isolated test or CTest timeout (use `ctest --test-dir build -C <Config> -R "^<TestName>$" --output-on-failure -V` whenever shared engine binaries did not change).
- Keep default CTest execution lean for new benchmark/soak tests (short sanity defaults in Debug and CTest; opt-in CLI flags such as `--frames` / `--no-validation` for heavy release scorecards).
- To import external assets into a KiteEngine project/scene, use `KiteCooker` domain importers (`import-model`, `import-material`, `import-animation`, `import-media`; see [`docs/guides/ASSET_IMPORT_GUIDE.md`](docs/guides/ASSET_IMPORT_GUIDE.md) and `.agents/skills/kite-*-import/SKILL.md`) rather than modifying C++ code or hand-editing `.kitescene`/`.kitebin` files.
- For physics authoring, ECS physics components (`RigidBody3D`, `CollisionShape3D`, `CompoundCollider3D`, joints, ragdolls, character controller), YAML keys, and runtime C++/`ScriptableEntity` physics APIs, read [`docs/guides/PHYSICS_GUIDE.md`](docs/guides/PHYSICS_GUIDE.md) first before scanning physics headers.
- Preserve unrelated working files, use explicit staging (`git add <paths>`), and make coherent local commits (one checkpoint/behavior per commit; do not push unless requested).
- Report only directly observed command/test results; unavailable compiler, GPU, or interactive UI verification must be labeled `NOT RUN`.
- Write code, comments, repository docs, and commit messages in English; communicate with the user in their chosen language.
