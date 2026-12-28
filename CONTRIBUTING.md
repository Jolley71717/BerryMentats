# Contributing

This is an F4SE plugin for Fallout 4 and an SKSE plugin for Skyrim Special Edition (a native C++23 DLL for each, built
from one source) that probes the engine's functions and
records their calls. This page says how to build, test and submit a change, and the few rules that keep the project
safe. AGENTS.md holds the maintainer's standing rules; they apply to people as much as to AI agents.

## Where things go

- **A bug:** open an issue with the bug form. It asks for the game and F4SE versions, the plugin's log and what you
  typed.
- **An idea:** open an issue with the idea form.
- **A change:** a pull request against `main`. Say what it does and how you tested it (the template asks). Small,
  focused pull requests get looked at faster.

Attach files with GitHub's own uploader (drag them into the text box). A comment that links a download hosted
elsewhere (a Discord upload, a file locker, a shortened link, or an archive or program on another site) is hidden as
spam by `.github/workflows/link-guard.yml`, and an issue with such a link gets the `suspicious-link` label, until the
maintainer has looked: that is how malware is spread on GitHub.

## Building

You need Visual Studio 2022 (the "Desktop development with C++" workload), Git and [xmake](https://xmake.io) 3.0 or
newer. Clone with submodules: [CommonLibF4](https://github.com/Jolley71717/commonlibf4) lives in `lib/commonlibf4`,
[CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG) (pinned to a commit) in `lib/commonlibsse-ng` and
[Zydis](https://github.com/zyantific/zydis) (the x64 decoder, pinned to its v4.1.1 tag) in `lib/zydis`, and each has a
submodule of its own, so `--recurse-submodules` matters (or, after a plain clone,
`git submodule update --init --recursive`).

```bat
xmake config -m releasedbg
xmake build
```

The first build fetches spdlog through xmake's package manager. The plugin lands in
`build\windows\x64\releasedbg\` (the DLL and its .pdb); copy the DLL to `Data\F4SE\Plugins\` to try it. A build never
copies itself into a game folder.

That is the Fallout 4 plugin. The Skyrim one is a configuration of its own, best kept in a folder of its own:

```bat
xmake config -c -m releasedbg --game=skyrim -o build-skyrim
xmake build
```

It lands in `build-skyrim\windows\x64\releasedbg\`, and its DLL goes to `Data\SKSE\Plugins\`. Both DLLs have the same
name; each script extender loads only its own. `xmake config -c -m releasedbg --game=fallout4 -o build` goes back.

Don't build while the game runs with the plugin loaded: the DLL is in use.

## Tests

```bat
xmake build -y
build\windows\x64\releasedbg\UnitTests.exe
```

`xmake build` builds the tests with everything else. They cover the trace core's game-free parts (the probe table, the
stubs, run as machine code against functions written as bytes, on Windows only; the recorder, the ring, the `order`
and `between` verdicts, the dump's format, the mark message) and the plugin's text handling (the console line, the
reply's lines, the ini), and they hold the plugin's name the same in `xmake.lua` and the C++. The exit code is the
number of failed tests; pass a substring as the first argument to run only the tests whose names contain it
(`UnitTests.exe Plugin`). A run that ends early prints the test that was running on stderr: `CRASHED in <test>` (a
crash, `abort()`, `std::terminate`; exit code 99) or `EXITED in <test>` (an `exit()` in a test; its own exit code).
`xmake config --analyze=y` turns on the MSVC code analyser for our own sources.

Each game's build has its own `UnitTests.exe`: the shared tests (`tests/*.cpp`) with that game's probe table, and the
game's own (`tests/<game>`).

Set `BM_GAME_EXE` to the path of the build's game, Fallout 4 1.11.240's `Fallout4.exe` or Skyrim 1.7.104's
`SkyrimSE.exe`, and the decoder's tests also plan every built-in
entry probe from the real exe, which must match the table; set `BM_SWEEP` as well to plan every function in it and
print the refusals by reason. Without it those checks are skipped. Nothing of the exe is written anywhere.

The tests also build and run on Linux with g++ 14 or newer (`xmake f -p linux --toolchain=gcc`: everything but the
plugin and the core, which need a CommonLib and MSVC; the decoder and Zydis build there too, so `lib/zydis` and its
Zycore are needed). GitHub runs them there for every pull request
(`.github/workflows/tests.yml`), and `.github/workflows/build.yml` builds the plugin and runs every test on Windows for
the maintainer's branches.

Anything that touches the game (`src/plugin`, `src/trace/Trace.cpp`, `src/<game>`) can only be tested in a game. Say in the pull
request whether you ran it in a game and what you saw; "not tested in a game" is a fine answer, as long as it is said.

## Engine work

A probe, a hook or an engine call is written only after reading what the game does in its own code (Fallout 4 1.11.240, Skyrim 1.7.104), and
its comment cites the function's `+RVA` and Address Library ID. A probe goes in the game's table,
`src/<game>/game/ProbeTable.h`, with that evidence and its ID is spelled out again in `src/<game>/Game.cpp` (a unit test holds the two together). Decompiled
game code never goes in the repository, a commit, a pull request or an issue: cite addresses, describe what the code
does in your own words.

The names that ship (`src/<game>/game/CommonLibNames.h`) come only from each game's CommonLib: after updating
`lib/commonlibf4` or `lib/commonlibsse-ng`, run `xmake l tools/names.lua` and commit the result (`--check` says whether it is up to date; the
Linux tests run it). Never add names from a decompile to it: those belong in a user's own `<plugin>-names.tsv`, which
is never committed.

## Code style

There is no formatter configuration; match the code around you. The things that are consistent:

- **Tabs** for indentation.
- **Function parameters are prefixed `a_`** (`a_str`, `a_value`), so locals and members are told apart from arguments
  at a glance. Members have no prefix.
- **Comments say why, not what.** The code says what it does; a comment explains the reason, the constraint from the
  game, or the bug it works around. A comment that restates the line below it gets removed.
- The standard library before hand-rolled helpers; `std::string_view` and `std::span` at the boundaries; no
  exceptions across the game's code or a stub.
- **The game's objects are touched from its main thread only.** The trace's command, its patching and its tick run
  there; a probe's recorder runs on any thread and takes no lock and allocates nothing.
- **A static game object is never destroyed.** A static `RE::BSFixedString` is made once and kept
  (`static const RE::BSFixedString& name = *new RE::BSFixedString{ "Speed" };`): a plain static's destructor runs when
  the plugin unloads, after the game's own exit handlers.

## Reviews

A pull request is merged only with the `reviewed` label, which says its code was read at its current head; the review
itself is a comment naming that commit ("Code review at <sha>"). New commits remove the label
(`.github/workflows/review-label.yml`) until they are reviewed too.

## Binaries and new dependencies

Every pull request from outside the project gets the `needs-vetting` label by itself. The owner then runs the vetting
workflow (`.github/workflows/vet.yml`) on its head: on GitHub's throwaway machines it lists the binary files (a DLL, an
archive, an image), the URLs and the sensitive changes (the build, the workflows, submodules, git hooks, and the config
that AI agents and editors load and run, such as `.claude/`, `.codex/`, `AGENTS.md`, `CLAUDE.md` and `.vscode/`), and
builds and tests the code, before anything from the pull request is built or run on the maintainer's machines. Only the
summary of the vet's "Trusted: report" job counts, and it names the commit it vetted. The untrusted job's summary and
annotations come from the pull request's own code and can say anything, and the run's report artifact is only a
convenience copy. After reading the report the owner adds `vetted`. The label workflow keeps it only while a passed vet
run exists for the pull request's current head, run from main's `vet.yml`, and then records "Vetted at `<commit>`" in a
comment. A merge checks for that comment naming the current head, not only the label. Adding the label to any other
head takes it off again, and so do new commits. The owner's own pull requests get `needs-vetting`, and the same rule,
only for a new or changed binary, a new download URL, a change under `.github/`, to the submodules, to git hooks, to
agents' or editors' config, to build files that IDEs act on, or to `xmake.lua`'s package requirements.

An outside pull request's code is never built with `build.yml` (it refuses pull requests' refs and commits that are not
on one of this repository's branches): it is vetted with `vet.yml`.

The owner starts a vet from the `vet-runner` branch, with main's commit put there just before:
`git push --force origin origin/main:refs/heads/vet-runner`, then
`gh workflow run vet.yml --ref vet-runner -f pr=<number> -f sha=<head commit>`. The vet refuses any other branch, and
refuses when its workflow or scripts differ from main's. A cache written by the pull request's code then lands in
`vet-runner`'s scope, which no other branch reads.

Nothing committed in binary form is shipped: whatever the plugin holds is built from source by the project's own
workflows. A change that needs a new tool or library says where it comes from and pins it: a version and a SHA-256,
and the signature where one is published.

## No personal data

Commits, diffs, commit messages, logs in issues and pull request descriptions must not carry personal data: no Steam
names or Steam ids, no Windows user names (watch for absolute paths like `C:\Users\...`), no machine names, no emails.
Git history is forever. The plugin's own log names no player and no path under the user's folder; keep it that way.

## License

The project is GPL-3.0-or-later with the modding exception ([LICENSE](LICENSE), [EXCEPTIONS](EXCEPTIONS)). By opening a
pull request you agree that your change is licensed the same way.
