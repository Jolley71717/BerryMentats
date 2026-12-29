# Berry Mentats

*Boost your Intelligence and see what's really alive inside your game.*

One dose and the walls go thin: the engine's own functions light up as they run, with how often, in what order and
on which threads. An F4SE plugin for Fallout 4, and now an SKSE plugin for
Skyrim Special Edition too, that probes the game's code and records its calls. It began as the
engine trace of the F4Multiplayer mod (`src/trace` there) and is now a plugin of its own, for anyone who wants to see
what the engine actually runs rather than infer it from a decompile.

It is a developer's tool. Download it from the releases here or from Nexus Mods, or build it from source
(CONTRIBUTING.md). Version 0.1.0 was tested in Fallout 4 1.11.240 as a plugin of its own, next to other plugins' hooks.
Since 0.2.0 each release has a zip for each game, and the Skyrim one has a Nexus page of its own, "Berry Mentats -
Skyrim". The Skyrim build has passed its checks in Skyrim 1.7.104 (docs/SKYRIM-TO-TRY.md lists them).

A fan-made tool, not affiliated with or endorsed by Bethesda.

## What it needs

- Fallout 4 1.11.240 (F4SE loads the plugin on no other version), F4SE for it, and the Address Library for F4SE
  plugins.
- Every place a probe patches is checked first: a built-in probe's against 1.11.240's own bytes, a function picked by
  ID by decoding its code. A place another plugin has hooked with a jump is stacked on (their hook still runs);
  anything else is refused with a line in the log, never patched.

- For Skyrim: Skyrim Special Edition 1.7.104 (the plugin does nothing on any other version), SKSE64 2.3.1 and the
  Address Library for SKSE Plugins.

## In Skyrim

The plugin has the same name in both games, though mentats are a Fallout thing. The console command, the ini, the log
and the CSV work as below, with these differences:

- Its zip is `BerryMentats-Skyrim-X.Y.Z.zip` (from 0.2.0 on); `BerryMentats-X.Y.Z.zip` is Fallout 4's.
- The DLL goes in `Data\SKSE\Plugins`, the ini and the names file beside it. The log and the CSV are in
  `Documents\My Games\Skyrim Special Edition\SKSE`.
- It has a table of its own, 35 probes: `Main_Update`, `Actor_DoReset3D`, `AIProcess_Update3DModel`, the steps that
  make an NPC's head down to the face paint step (`NPC_LoadHead` to `Head_PreparePart`), and how a player swims, jumps
  and lands, mounts and sits, and a script's own marks (docs/ENGINE-TRACE.md lists them). Any other function goes by its Address Library ID, or by one of the 1007 names CommonLibSSE-NG gives.
- The table has no wrap probe and no marks from other plugins, so `between` has no spans to judge there yet.

## Using it

Install it with a mod manager, or copy the plugin's DLL into `Data\F4SE\Plugins`. Installing it patches nothing
by itself: probes go in only when asked.

- **The console** (`~`): `enginetrace on Actor_Reset3D,JobList_MainStep` puts those probes in and records;
  `enginetrace status`, `off`, `dump`, `clear`, `list`, `only`, `ring`, `order` and `between` do the rest. The reply is
  printed in the console and written to the log. `enginetrace list` names every probe. `bm` is short for
  `enginetrace` (`bm status`), unless another command already answers to it.
- **The ini** (optional): a file beside the DLL with the DLL's name and `.ini`, with
  ```ini
  [Trace]
  sProbes = Actor_Reset3D, 2200919, Actor::Reset3D
  ```
  puts those probes in at the first frame after the game's data is loaded, so a run counts from the main menu on. A
  word is a built-in probe, any game function by its Address Library ID, or a function by the name CommonLibF4 gives
  it (1307 of them ship in the plugin). The console's `enginetrace on` takes the same words.
- **Your own names** (optional): `BerryMentats-names.tsv` beside the DLL, one `ID<TAB>name` a line (or a header line
  naming `id` and `name` columns), names the IDs CommonLibF4 doesn't. It is yours: the plugin never ships one.
- **The log**: F4SE's log folder, `Documents\My Games\Fallout4\F4SE`, a `.log` named as the plugin. While recording, a
  line every 10 seconds gives each probe's calls; `enginetrace dump` writes one line per probe, such as
  `EngineTrace: Actor_Reset3D on calls=12 main=10 other=2 threads=2 frames=4501-4620 filtered=0 ring=12`, and the
  ordered record's rows to a `.csv` beside the log (`seq,frame,probe,thread,main,tag,extra,us,caller`). When the game takes
  an exception a crash ends with, the plugin writes a line saying where and when, as the exception is raised.

Other plugins can mark points in their own code in the same record with an F4SE message (F4Multiplayer's frame and its
teardowns today). docs/ENGINE-TRACE.md has the probes, how a probe runs and why it is safe, every verb, the verdicts a
test plan asserts, the marks and how the plugin is built.

## What ran, and what changed

New in 0.3.0, in both games (docs/ENGINE-TRACE.md has each):

- **Coverage**: `enginetrace ran` lists every function of the game that ran while you did one thing.
- **Hooks**: `enginetrace hooks` lists the game's code that other DLLs have changed, by DLL.
- **Timeline**: `enginetrace timeline` writes the recording as a file for Perfetto or Chrome's trace viewer.
- **Crash recorder**: after a crash, `<plugin>-crash.txt` beside the log has the last recorded calls before it.
  Not yet seen at work in a game: only the unit tests have tried it.
- **Marks from Papyrus scripts**: `Debug.Trace("BM: my name")` in a script leaves a named row, while `papyrus_mark` is on.

## Known issues

- A leaf function (one with no unwind data in the exe, such as `JobList_Wait`'s) can't be picked by ID: the exe gives
  no end to check its code against. The built-in table probes the ones read by hand.
- A picked function's own code is checked for jumps back into its first bytes; another function's jumps into them are
  not (compiled code has no reason to, but hand-written code could).
- `JobList_MainStep` is the frame's job-list step, run on the game's JobListManager thread, not on the main thread.
  `enginetrace between` takes each span on the thread that ran it, so the main thread's rows during the step are
  counted as `concurrent`, never `inside`.
- `enginetrace on all` with the default ring loses rows over a long scene: the busiest ordered probes fill the ring
  (on the rig, about 12.8 million rows written over in an hour), and every `order` and `between` over it is then
  `unproven`. `status`, the 10-second line and those replies say how many with `dropped=`. Name only the probes a
  scene needs, or narrow the ring with `enginetrace ring`.
- `TaskQueue_Drain` is always stacked on F4SE's own hook there. Its row comes before the game's drain and F4SE's tasks
  both (docs/ENGINE-TRACE.md says why).

## Roadmap

Ideas, not promises:

- Class-wide probes from RTTI: every override of a virtual function at once.

## Building and contributing

CONTRIBUTING.md: Visual Studio 2022, xmake, `xmake build`, and the unit tests (the exit code is the number of failed
tests). AGENTS.md holds the project's rules for every contributor and every AI agent.

Licensed under the GPL v3 with the modding exception in EXCEPTIONS.

Built with others' code:

- [CommonLibF4](https://github.com/Jolley71717/commonlibf4) (`lib/commonlibf4`), GPL-3.0-or-later with the Modding
  Exception and the GPL-3.0 Linking Exception. The shipped table of function names (`src/fallout4/game/CommonLibNames.h`) is
  generated from its headers by `tools/names.lua` and carries the same license.
- [CommonLibSSE-NG](https://github.com/alandtse/CommonLibSSE-NG) (`lib/commonlibsse-ng`), in the Skyrim build:
  GPL-3.0-or-later with the same two exceptions. `src/skyrim/game/CommonLibNames.h` is generated from its sources likewise.
- [Zydis](https://github.com/zyantific/zydis) and [Zycore](https://github.com/zyantific/zycore-c) (`lib/zydis`), MIT:
  the x64 decoder that checks a function's first instructions before a probe moves them. From 0.2.0 on,
  each release zip carries their license texts as `LICENSE-Zydis` and `LICENSE-Zycore` (`lib/zydis/LICENSE`,
  `lib/zydis/dependencies/zycore/LICENSE`).
