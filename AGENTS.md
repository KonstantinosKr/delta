# AGENTS.md

Instructions for AI coding agents working in this repository.

## Report major updates in README.md

When your work introduces a **major update**, add an entry to the top of
`README.md` under the `## Major updates` section (create the section directly
below the `# Delta` title if it does not exist yet).

### What counts as a major update

- New solver, collision model, backend, or engine feature
- New or removed top-level directories, apps, or build configurations
- Changes to the documented project layout (e.g. moves like `build/` →
  `builds/build_main/`)
- New benchmark campaigns, reports, or significant performance changes
  (e.g. the December 2026 solver campaign in `docs/SOLVER-FINDINGS.md`,
  the Newton-iteration cap change in the hybrid models)
- Public API / CLI changes to the `delta` executables
- New test suites or large changes to what the test suite covers

### Entry format

One bullet, newest first, at the top of the list:

```
- YYYY-MM-DD: <one-line summary>. <Where to read more: docs file or results dir.>
```

Example:

```
- 2026-12-21: Benchmark campaign (SSE2/AVX2) — hybrid Newton cap reduced to 4,
  solver verdicts and roadmap documented. See docs/SOLVER-FINDINGS.md and
  tools/bench/results/20261221-162707/.
```

### What NOT to report

- Refactors with no behavior change
- Doc-only fixes, typo corrections, comment updates
- Benchmark result files, plots, or build-tree changes (results live under
  `tools/bench/results/`, git-ignored)
- Anything already covered by an existing entry — update that entry instead
  of adding a duplicate

## Other conventions

- Build tree: `builds/build_main/` (`cmake -S . -B builds/build_main`, then
  `cmake --build builds/build_main -j`). Benchmark build trees are created on
  demand under `builds/` by `tools/bench/run_all.sh`.
- Run the test suite before claiming completion: `(cd builds/build_main && ctest)`.
- Keep `docs/ARCHITECTURE.md` accurate when behavior or structure changes;
  solver-measurement conclusions go to `docs/SOLVER-FINDINGS.md`.
