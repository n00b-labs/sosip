# Git hooks

No path of one machine goes into this repository: not in a file, not in a commit message. Enable once per clone:

    git config core.hooksPath .githooks

On Linux and macOS the hook files must be executable (`git update-index --chmod=+x .githooks/*` once, then they stay
so); Git for Windows runs them as they are. `.gitattributes` keeps them LF on every checkout. Any hook runs by hand from
the repository's root: `sh .githooks/pre-commit`.

| Hook | Refuses |
|---|---|
| `pre-commit` | an absolute machine path (a drive letter, a home or mount path, an MSYS drive path), a secrets file (`.env`, `*.key`, `*.pem`, `.keys/`), an API-key shape (OpenAI, Google, AWS, Hugging Face, GitHub, ...) -- in the index and the working tree; a scan of zero files |
| `commit-msg` | a machine path in the message, a subject that is not English, a subject that is not Conventional Commits |
| `pre-push` | a path or a key in any commit tree, a path in a commit message or an annotated tag being pushed; then it hands the push to `git lfs pre-push` when git-lfs is installed |
| `pre-merge-commit`, `pre-applypatch`, `applypatch-msg` | the same checks for `git merge` and `git am` |
| `post-rewrite` | nothing: warns after a rebase or amend; `pre-push` holds the line |
| `post-checkout`, `post-commit`, `post-merge` | nothing: they hand over to git-lfs when it is installed |

`core.hooksPath` replaces `.git/hooks`, where git-lfs installs its own hooks, so the hooks here call `git lfs ...`
themselves. Nothing is stored in LFS today; once `.gitattributes` routes a file there, `pre-push` refuses a push
without git-lfs. Do not run `git lfs install --force` here: it would overwrite `pre-push` and the three `post-*` hooks.

No file's language is checked. Only a commit subject must be English.

## Where a machine's path goes instead

- A path inside this repository is written relative to its root (`src/sip/engine.cpp`, `assets/ui`).
- A tool that needs a folder of this machine at run time takes it from an argument, from the environment, or from the
  git-ignored `.env`. Tracked code never holds a default that is one machine's folder.
- A record or a note spells the folder as its placeholder.

| Placeholder | The folder |
|---|---|
| `<REPO>` | this repository's root |
| `<HOME>`, `<DOWNLOADS>`, `<TEMP>` | the user's home, Downloads and temporary folders |

A placeholder passes: every pattern demands a real name after its prefix, and a `>` before a one-letter folder
(`<REPO>/x/bar/`) is not an MSYS drive.

## The patterns

`_paths.sh` holds the patterns and proves them on probe lines before every scan, so a broken pattern refuses instead
of passing; no literal path or key may appear in this folder, because the hooks scan it too. What the path patterns
let through on purpose: a format's `%s:` and a regex's inline flags (`(?i:`, `(?-i:`) before a backslash escape, a
`+/x/abc/` run inside base64 data, a URL's `scheme://`, a relative path that climbs out of the repository, a UNC share,
and binary files.

`git commit --no-verify` or `git push --no-verify` skips a hook.
