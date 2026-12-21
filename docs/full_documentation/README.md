# Full documentation (LaTeX) and thesis mapping

`main.tex` is a detailed LaTeX document covering every part of the code base.
Each chapter corresponds to one code area (directory or module) and cites the
matching sections, algorithms and equations of the thesis:

> K. Krestenitis, *Parallel Multiscale Contact Dynamics for Rigid Non-spherical
> Bodies*, PhD thesis, Durham University, 2018,
> <https://etheses.durham.ac.uk/id/eprint/13035/>

A local copy of the thesis PDF is in `docs/thesis_kk.pdf`.

## Structure

| File | Code area | Thesis anchors |
|---|---|---|
| `chapters/01_overview.tex` | whole repo, build, coverage summary | thesis overall |
| `chapters/02_core.tex` | `src/core/` | ch. 2.1, 5.8, 7.2 |
| `chapters/03_geometry.tex` | `src/dim3/geometry/` | ch. 2.1, 5.3, 5.1 |
| `chapters/04_contact_detection.tex` | `src/dim3/contact/detection/` | ch. 5.4–5.6, Alg. 2–6 |
| `chapters/05_contact_forces.tex` | `src/dim3/contact/forces/` | ch. 2.3.1–2.3.2, eq. (2.1) |
| `chapters/06_dynamics.tex` | `src/dim3/dynamics/` | ch. 5.1, Alg. 1 |
| `chapters/07_world.tex` | `src/dim3/world/` | ch. 3, 6.4.1, 7.3 |
| `chapters/08_backends_serial.tex` | `src/dim3/backends/serial/` | ch. 5.4–5.6, 6.3, 7.3 |
| `chapters/09_backends_amrex.tex` | `src/dim3/backends/amrex/` | ch. 6.1–6.4, 7.1–7.2, ch. 8 |
| `chapters/10_io_apps.tex` | `src/core/io/`, `src/dim3/io/`, `apps/` | thesis figures/validation |
| `chapters/11_dim2.tex` | `src/dim2/` | extension (not in thesis) |
| `chapters/12_tests_bench.tex` | `tests/`, `tools/bench/` | ch. 5–7 validation, Fig. 7.3 |
| `chapters/13_gaps.tex` | discrepancies, out-of-scope, open work | D1–D5, ch. 3, ch. 8 |

## Build

With a TeX distribution:

```sh
cd docs/full_documentation
pdflatex main.tex
bibtex main
pdflatex main.tex
pdflatex main.tex
```

The short source-of-truth files remain `docs/THESIS-MAPPING.md`,
`docs/SPEC.md` and `docs/ARCHITECTURE.md`; this directory expands them into a
chapter-per-code-area reference.

`thesis_kk.pdf` (downloaded from Durham e-Theses) lives in `docs/` as requested.
