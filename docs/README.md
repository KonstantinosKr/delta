# Documentation index

Summaries of every Markdown guide under `docs/`. Start with
[ARCHITECTURE.md](ARCHITECTURE.md) for how the code is structured and
[SOLVER-FINDINGS.md](SOLVER-FINDINGS.md) for the current benchmark story;
[ROADMAP.md](ROADMAP.md) is the live work list.

| File | Scope | Summary |
|---|---|---|
| [README.md](README.md) | This index | Entry point summarising every Markdown file under `docs/`, plus the versioning policy (§ Versioning). |
| [ARCHITECTURE.md](ARCHITECTURE.md) | Current code | Authoritative map of the 3D/2D cores, narrowphase/broadphase models (`sphere`, `convex`, `bruteforce`, `penalty`, `penalty-boundary-aware`, `hybrid`, `hybrid2d`), dynamics, serial and AMReX backends, apps and test suites; notes the current 47/47 AMReX-MPI ctest baseline (GPU off by default; 42/42 serial/GPU). |
| [SPEC.md](SPEC.md) | Replication contract | Translation of the thesis algorithms into implementable rules: common conventions, thesis 6.3–6.4 grid morphologies, broadphase, contact/force laws, time-step controller and module contracts. |
| [SOLVER-FINDINGS.md](SOLVER-FINDINGS.md) | Current benchmarks | December 2026 AVX2 campaign report (latest run `20261222-120623`): per-pair regimes, wrapper calls, thread scaling, `hybrid2d`'s SIMD 2D fallback, verdicts and ordered roadmap; §8 carries the former RESULTS.md publication note. Primary source for performance claims. |
| [THESIS-MAPPING.md](THESIS-MAPPING.md) | Thesis ↔ code | Maps implementation units to thesis sections/algorithms, states what is replicated vs approximated vs out of scope, records known discrepancies (D1–D5), and ends with the thesis-match/performance plan status (§9). |
| [ROADMAP.md](ROADMAP.md) | Open work | Prioritised P0/P1/P2 usability, correctness and performance goals (CLI completeness, distributed hierarchy performance, broadphase/triangle models, output/CI). |
| [HISTORY.md](HISTORY.md) | Historical archive | Combined archived material: AMReX backend work report (2026-11-12), Parallel/SIMD plan and measurements, and the pre-gate plot audit notes. |
| [CONTACT-DETECTION-NOTES.md](CONTACT-DETECTION-NOTES.md) | Historical investigation | Working notes from the hopper bug investigation: six fixed contact-path defects; kept separate because the hopper bug report PDF links to it. |
| [VERSIONS.md](VERSIONS.md) | Version history | Generated one-entry-per-commit changelog for every commit reachable from `master`, with sequential `vNNNN` IDs, dates, SHAs, change stats and touched paths. |
| [full_documentation/README.md](full_documentation/README.md) | LaTeX manual | Guide to the chapter-per-code-area LaTeX documentation (`main.tex` → `main.pdf`), chapter-to-module/thesis-anchor table and build commands. |

Binary PDFs in `docs/` (`thesis_kk.pdf`, `penalty-boundary-aware.pdf`,
`hopper-bug-report.pdf`, `full_documentation/main.pdf`) are companions to the
Markdown guides and are not summarised here.

---

## Versioning

`docs/VERSIONS.md` holds one entry per commit reachable from `master`, in
reverse chronological order. It is generated from git history — do not edit
it by hand.

### Version scheme

- Version IDs are `vNNNN` (`v0001` is the oldest commit on `master`,
  `v1179` the newest entry at the time of writing). IDs are assigned
  chronologically as commits enter `master` and are never reused or rewritten.
- Each entry is immutable once written and carries: version ID, date, short
  label, the full commit SHA, the commit subject, a `changed` summary
  (file/line counts) and the touched paths (first 12 listed, remainder
  counted).
- Version IDs are documentation ordering IDs, not semantic releases. The
  authoritative identity of a version is always its full commit SHA.

### Appending new commits (incremental)

After committing on `master`, run:

```sh
python3 tools/docs/update_changelog.py
```

The script parses the existing `docs/VERSIONS.md`, finds commits in
`git log master` not yet recorded, assigns the next `vNNNN` IDs, and prepends/
merges only those new entries. Existing blocks and IDs are preserved, so it is
safe and idempotent to run repeatedly. Commit the updated
`docs/VERSIONS.md` (this naturally records the commit it was generated from;
the current tip is appended on the next run).

Optional git hook (runs the updater after each commit on `master`):

```sh
cp tools/docs/post-commit .git/hooks/post-commit
chmod +x .git/hooks/post-commit
```

The hook only updates the working-tree file; review and commit
`docs/VERSIONS.md` yourself (or include it in your next commit).

### Implementation

- Generator: `tools/docs/update_changelog.py` (Python 3 + git only; reads
  `git log --reverse --topo-order --numstat master`).
- Output: `docs/VERSIONS.md`, referenced from the docs index
  [README.md](README.md).
