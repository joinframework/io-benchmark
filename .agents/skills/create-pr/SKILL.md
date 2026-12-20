---
name: create-pr
description: Branch, commit, push and open a PR with the project conventions. Use when asked to commit, push or open a PR.
---

# Branch, commit, push

**Ask the user before each of: creating the branch (propose the name), committing (show files and message), pushing (branch and remote), opening the PR (title and base).** One approval covers one action. Never merge, force-push or push to `main`.

1. **Inspect**: `git status`, `git diff`, current branch. Stage nothing unrelated, nothing under `build*/` or `results/runs/`.
2. **Validate**: the dev loop of `AGENTS.md` "Definition of done" passed; plots and README results are committed only from a closing run. Say what was not verified when asking.
3. **Branch**: on `main`, `git switch -c <prefix><kebab-name>`; on an existing feature branch, stay on it. Never commit on `main`.
   - `feature/`: additions (library, backend, scenario, counter, tool).
   - `bugfix/`: real bug, root cause fixed.
   - `hotfix/`: small quick fix, minimal diff.

   Ask once if bugfix vs hotfix is unclear.
4. **Commit**: explicit paths (no `git add -A`), one commit. Message: one capitalized imperative line, about 50 chars, no period, no body, no PR number, no trailer.
5. **Push**: `git push -u origin <branch>`. Never rewrite pushed history: once pushed, add a new commit (never amend or force-push); report a rejected push.
6. **PR**: skip if the branch already has an open PR. Title = commit line, no body. With `gh`: `gh pr create --base main --title "<Title>" --body ""`. Otherwise give `https://github.com/joinframework/io-benchmark/compare/main...<branch>?expand=1`.
7. **Report** branch, commit and the link; do not claim CI is green.
