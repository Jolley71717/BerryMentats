# Agent Instructions

## Project rules (every agent, every tool)

These are the maintainer's standing wishes. They hold for Claude Code, Codex, cloud sessions, API harnesses and
subagents alike, and a task brief can narrow them but never loosen them. When a task seems to need breaking one, stop
and ask. They are F4Multiplayer's rules, adapted: the two projects share a maintainer, a test rig and an issue tracker.

### Changes and merges

- Work on a branch, open a pull request against `main`, never push to `main` directly. A PR that is reviewed (below)
  and tested may be merged without asking the maintainer: keep things moving.
- Every PR gets a code review at its current head before it merges: a PR comment starting "Code review at <sha>" and
  the `reviewed` label. New commits remove the label (`.github/workflows/review-label.yml`); review again.
- Every outside PR, and every `needs-vetting` PR, merges only with `vetted` at its head and a "Vetted at `<that head>`"
  comment from the label workflow (CONTRIBUTING.md, "Binaries and new dependencies"). Only the "Trusted: report" job's
  summary of a vet counts; the untrusted job's summary can say anything. An outside PR's code is never built or run
  on the maintainer's PC or the rig before it is vetted and reviewed, and never with `build.yml`.
- Merge locally (`git merge --no-ff origin/<branch>`, then push `main`), not with `gh pr merge`.
- Say how a change was tested. "Not tested in a game" is a fine answer when it's true; never imply a game test that
  didn't happen.
- A fresh checkout or worktree needs `git submodule update --init --recursive` before it builds.
- Whoever makes a git worktree removes it once its branch is merged (`git worktree remove <path>`, then
  `git branch -d <branch>`). Each holds a build of its own; never leave them behind. Never remove one with uncommitted
  changes, untracked source files or unmerged commits: report it instead.

### Releases

- The maintainer has decided there will be releases (docs/RELEASING.md has the commands). F4Multiplayer's rule applies:
  a GitHub pre-release `vX.Y.Z-rcN` first (packaged by `package.yml`), then the test of that rc's zip (the zip's DLL,
  tested in the game, not a rebuild), and only then the release. Release notes go to
  the maintainer before anything is published, and hold no issue-tracker ids or internal tooling.
- Nexus uploads go only through `nexus-upload.yml`, never by hand in the browser, right after the GitHub release. The
  one exception is the first file: the upload action can only add a version to a file that already exists, so that one
  is uploaded by hand once on the mod's Files page, and its file ID and the mod's API ID then go into the repository
  variables `NEXUS_FILE_ID` and `NEXUS_MOD_ID` (Fallout 4) or `NEXUS_SKYRIM_FILE_ID` and `NEXUS_SKYRIM_MOD_ID` (the
  Skyrim page). A release candidate never goes to Nexus.
- Don't tag, release or run either workflow unless the maintainer asked for that release.

### Secrets, privacy and other people

- Never read, print, log, store or ask for a secret: repository secrets, API keys, tokens, passwords.
- No real names, handles, emails, Windows usernames, Steam ids or IP addresses in commits, PRs, comments, logs or
  docs. Players in logs are `player N`.
- Never post, reply or message anyone (Nexus, GitHub issues of other projects, Discord, email) on the maintainer's
  behalf without their approval of that exact text.
- Never copy code, assets or data from a project without a GPL-compatible license. In particular, never use anything
  from Commonwealth Online (no license): comparing features is fine, reading its code to reuse is not.
- Never permanently delete the maintainer's own files outside the repo, and never change system or security settings.

### The test rig (F4Multiplayer's host PC and Hyper-V VM)

- Only a DLL this repository's own GitHub builds made goes on the rig: a `build.yml` build of one of the maintainer's
  own pull requests, whose sha256 that build printed (`BUILD-HASH` lines). Never a file from anywhere else: not one
  uploaded or attached by someone, not a local build, not a DLL from an outside PR, even a vetted one. To test an
  outside PR on the rig, the maintainer opens it as a pull request of their own first.
- The rig's scripts live in F4Multiplayer (`tools/rig`), and check each DLL's sha256 against the hashes its build
  printed before it goes on. Until they also take this repository's builds' hashes, this plugin doesn't go on the rig.
- One user at a time: take and free `rig.lock`. Back up the ini and session files first and restore them byte for
  byte after; put F4Multiplayer main's build back on both machines, and take this plugin off again.
- Exercise real movement. Never teleport or inject movement to make a test pass. Console placement to reach a scene
  is fine if the report says so.
- Don't steer the game by screenshots (too slow and unreliable); script input and read the plugin's log.
- Never run two traces or soaks at once on the same machines.

### Engine work

- Read what the game does in its own code before writing or changing a probe, a hook, an engine call, a struct offset
  or a workaround, and cite `+RVA` and the Address Library ID in comments and PRs. F4Multiplayer's
  tools/engine-audit/README.md says how to get the decompiled text; it never goes in this repository, a commit, a PR or
  anywhere public.
- A probe is never an address typed in: it goes in the game's table, `src/<game>/game/ProbeTable.h`, with its evidence, and
  `src/<game>/Game.cpp` spells its ID out again with its +RVA (a unit test holds the two together).
- A change that maps a Fallout 4 structure CommonLibF4 lacks also adds it to F4Multiplayer's
  `tools/engine-audit/types/F4MPTypes.h` (rules in its header), in a pull request there, so the typed decompile grows
  where either project works.

### Cost and scale

- Routine work (merges, builds, reviews of small changes, replies) runs on Sonnet. Opus is for engine reverse
  engineering, crashes, and changes that could crash the game (a probe, a stub, the patching). Fable only when the
  maintainer asks.
- A few agents at a time, not a fleet, unless the maintainer asks for one.
- The repository is private on GitHub's free plan: Actions minutes are limited, and Windows minutes count double. Keep
  workflows lean (no matrix, nothing run twice), and don't re-run a job without a reason.

### Product constraints

- Two games, one repository, one plugin name: Fallout 4 (no Fallout 76), the current next-gen version (1.11.240), and
  Skyrim Special Edition (no VR), 1.7.104. What both share names neither: a game's own goes in `src/<game>`. A change to
  the shared part builds, and passes its tests, for both. No Vortex-specific features. The project is
  GPL with the modding exception (EXCEPTIONS).

### New bugs and requests go on the tracker

- This repository uses F4Multiplayer's private tracker (the maintainer's tracker): every item for it carries the label
  `engine-trace`. Nothing in this repository (commits, PRs, docs, comments, release notes) names the tracker's tool or
  its item ids: a bug is described in words.
- Every new bug, crash or feature request, wherever it comes from (a GitHub issue, a rig run, a review, something
  noticed in passing), gets an item on that tracker the moment it is found, not at the end of the task, and moves
  through its stages as the work moves, as F4Multiplayer's AGENTS.md says.
- An agent that can't reach the tracker (a cloud session) lists the new bugs in its hand-off, not in a PR here, so they
  get filed.
- Close or update the matching item when work lands; a GitHub issue that a fix covers gets a comment and is closed.

### Reporting

- Status updates are short: 2-4 lines, plain words, no tables or internals unless asked.

## Non-Interactive Shell Commands

**ALWAYS use non-interactive flags** with file operations to avoid hanging on confirmation prompts.

Shell commands like `cp`, `mv`, and `rm` may be aliased to include `-i` (interactive) mode on some systems, causing the agent to hang indefinitely waiting for y/n input.

**Use these forms instead:**
```bash
# Force overwrite without prompting
cp -f source dest           # NOT: cp source dest
mv -f source dest           # NOT: mv source dest
rm -f file                  # NOT: rm file

# For recursive operations
rm -rf directory            # NOT: rm -r directory
cp -rf source dest          # NOT: cp -r source dest
```

**Other commands that may prompt:**
- `scp` - use `-o BatchMode=yes` for non-interactive
- `ssh` - use `-o BatchMode=yes` to fail instead of prompting
- `apt-get` - use `-y` flag
- `brew` - use `HOMEBREW_NO_AUTO_UPDATE=1` env var
