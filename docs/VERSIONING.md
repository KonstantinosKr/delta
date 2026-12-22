# Versioning: one documented version per commit on master

`docs/VERSIONS.md` holds one entry per commit reachable from `master`, in
reverse chronological order. It is generated from git history — do not edit
it by hand.

## Version scheme

- Version IDs are `vNNNN` (`v0001` is the oldest commit on `master`,
  `v1179` the newest entry at the time of writing). IDs are assigned
  chronologically as commits enter `master` and are never reused or rewritten.
- Each entry is immutable once written and carries: version ID, date, short
  label, the full commit SHA, the commit subject, a `changed` summary
  (file/line counts) and the touched paths (first 12 listed, remainder
  counted).
- Version IDs are documentation ordering IDs, not semantic releases. The
  authoritative identity of a version is always its full commit SHA.

## Appending new commits (incremental)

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

## Implementation

- Generator: `tools/docs/update_changelog.py` (Python 3 + git only; reads
  `git log --reverse --topo-order --numstat master`).
- Output: `docs/VERSIONS.md`, referenced from the docs index
  [README.md](README.md).
