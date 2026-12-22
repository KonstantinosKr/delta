# Documentation index

Summaries of every Markdown guide under `docs/`. Start with
[ARCHITECTURE.md](ARCHITECTURE.md) for how the code is structured and
[SOLVER-FINDINGS.md](SOLVER-FINDINGS.md) for the current benchmark story;
[ROADMAP.md](ROADMAP.md) is the live work list.

| File | Scope | Summary |
|---|---|---|
| [README.md](README.md) | This index | Entry point summarising every Markdown file under `docs/` with links and status notes. |
| [ARCHITECTURE.md](ARCHITECTURE.md) | Current code | Authoritative map of the 3D/2D cores, narrowphase/broadphase models (`sphere`, `convex`, `bruteforce`, `penalty`, `penalty-boundary-aware`, `hybrid`, `hybrid2d`), dynamics, serial and AMReX backends, apps and test suites; notes the current 18/18 ctest baseline. |
| [SPEC.md](SPEC.md) | Replication contract | Translation of the thesis algorithms into implementable rules: common conventions, thesis 6.3–6.4 grid morphologies, broadphase, contact/force laws, time-step controller and module contracts. |
| [SOLVER-FINDINGS.md](SOLVER-FINDINGS.md) | Current benchmarks | December 2026 AVX2 campaign report (latest run `20261222-120623`): per-pair regimes, wrapper calls, thread scaling, `hybrid2d`'s SIMD 2D fallback, verdicts and ordered roadmap. Primary source for performance claims. |
| [THESIS-MAPPING.md](THESIS-MAPPING.md) | Thesis ↔ code | Maps implementation units to thesis sections/algorithms, states what is replicated vs approximated vs out of scope, and records known discrepancies (D1–D5). |
| [THESIS-MATCH-PLAN.md](THESIS-MATCH-PLAN.md) | Status plan | Ordered thesis-match and performance plan; done items (narrowphase, broadphase, convex/BVH, docs) and what remains open. |
| [ROADMAP.md](ROADMAP.md) | Open work | Prioritised P0/P1/P2 usability, correctness and performance goals (CLI completeness, multi-rank AMReX, broadphase/triangle models, output/CI). |
| [RESULTS.md](RESULTS.md) | Historical placeholder | States that benchmark tables were removed; points to `tools/bench/run_all.sh` for reproducible runs. Its 15/15 ctest baseline predates the current 18/18 tree. |
| [CONTACT-DETECTION-NOTES.md](CONTACT-DETECTION-NOTES.md) | Historical investigation | Working notes from the hopper bug investigation: six fixed contact-path defects (NaN inertia, wall contacts, depth/normal, pre-load, etc.); historical branch notes, current behaviour is in ARCHITECTURE. |
| [REPORT-amrex-backend.md](REPORT-amrex-backend.md) | Historical report | 2026-11-12 work report on making AMReX default and porting the four grid morphologies; commit table and design decisions at that time. |
| [PARALLEL-PLAN.md](PARALLEL-PLAN.md) | Historical plan | Original OpenMP/SIMD rollout plan and 8-CPU measurements predating the Verlet cache and convex/BVH work; test counts and speedups are historical. |
| [PLOT-AUDIT-NOTES.md](PLOT-AUDIT-NOTES.md) | Historical audit | Review of the committed benchmark plots/README before the AABB-gate/hoist era; marked superseded by SOLVER-FINDINGS and run `20261222-095004`. |
| [VERSIONS.md](VERSIONS.md) | Version history | Generated one-entry-per-commit changelog for every commit reachable from `master`, with sequential `vNNNN` IDs, dates, SHAs, change stats and touched paths. |
| [VERSIONING.md](VERSIONING.md) | Versioning policy | Explains the `vNNNN` scheme and how to append new commits incrementally with `tools/docs/update_changelog.py` (optional git hook included). |
| [full_documentation/README.md](full_documentation/README.md) | LaTeX manual | Guide to the chapter-per-code-area LaTeX documentation (`main.tex` → `main.pdf`), chapter-to-module/thesis-anchor table and build commands. |

Binary PDFs in `docs/` (`thesis_kk.pdf`, `penalty-boundary-aware.pdf`,
`hopper-bug-report.pdf`, `full_documentation/main.pdf`) are companions to the
Markdown guides and are not summarised here.
