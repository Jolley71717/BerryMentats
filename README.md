# Berry Mentats

*Boost your Intelligence and see what's really alive inside your game.*

One dose and the walls go thin: the engine's own functions light up as they run, with how often, in what order and
on which threads. An F4SE plugin for Fallout 4 that probes the game's code and records its calls. It began as the
engine trace of the F4Multiplayer mod (`src/trace` there) and is now a plugin of its own, for anyone who wants to see
what the engine actually runs rather than infer it from a decompile.

It is a developer's tool. There is no release yet: build it from source (CONTRIBUTING.md). It has not yet been tested
in a game as a plugin of its own.

A fan-made tool, not affiliated with or endorsed by Bethesda.

## What it needs

- Fallout 4 1.11.240 (F4SE loads the plugin on no other version), F4SE for it, and the Address Library for F4SE
  plugins.
- Every place a probe patches is checked against 1.11.240's own code first: a place another plugin has changed is
  refused with a line in the log, never patched.

## Using it

Copy the plugin's DLL into `Data\F4SE\Plugins`. Installing it patches nothing by itself: probes go in only when asked.

- **The console** (`~`): `enginetrace on Actor_Reset3D,JobList_MainStep` puts those probes in and records;
  `enginetrace status`, `off`, `dump`, `clear`, `list`, `only`, `ring`, `order` and `between` do the rest. The reply is
  printed in the console and written to the log. `enginetrace list` names every probe. `bm` is short for
  `enginetrace` (`bm status`), unless another command already answers to it.
- **The ini** (optional): a file beside the DLL with the DLL's name and `.ini`, with
  ```ini
  [Trace]
  sProbes = Actor_Reset3D,Actor_Reset3DRun,JobList_MainStep
  ```
  puts those probes in at the first frame after the game's data is loaded, so a run counts from the main menu on.
- **The log**: F4SE's log folder, `Documents\My Games\Fallout4\F4SE`, a `.log` named as the plugin. While recording, a
  line every 10 seconds gives each probe's calls; `enginetrace dump` writes one line per probe, such as
  `EngineTrace: Actor_Reset3D on calls=12 main=10 other=2 threads=2 frames=4501-4620 filtered=0 ring=12`, and the
  ordered record's rows to a `.csv` beside the log (`seq,frame,probe,thread,main,tag,extra`).

Other plugins can mark points in their own code in the same record with an F4SE message (F4Multiplayer's frame and its
teardowns today). docs/ENGINE-TRACE.md has the probes, how a probe runs and why it is safe, every verb, the verdicts a
test plan asserts, the marks and how the plugin is built.

## Known issues

- `TaskQueue_Drain` is refused when another plugin already detours the start of that function (most likely F4SE
  itself): its first bytes are not the game's, so the probe is never put in.
- `JobList_MainStep` runs on one of the game's job threads, not the main thread, so `enginetrace between
  JobList_MainStep ...` finds no spans on the main thread (`spans=0`, `offMain` above 0, verdict `empty`).
- `enginetrace on all` with the default ring loses rows over a long scene: the busiest ordered probes fill the ring, and
  `status` shows `dropped=` climbing. Name only the probes a scene needs, or narrow the ring with `enginetrace ring`.

## Roadmap

Ideas for after the first version, not promises:

- Probes from the ini by Address Library ID or CommonLibF4 name, not only the compiled-in table.
- Stacking on other plugins' hooks rather than refusing a place another plugin has changed.
- "What ran while I did that": one-shot coverage of every function in the game's .pdata.
- "What does mod X touch": the game's code in memory compared with the exe on disk.
- A timeline export for Chrome's trace viewer and Perfetto.
- A crash flight recorder: the last calls before a crash, in the log.
- Marks from Papyrus scripts.
- Class-wide probes from RTTI: every override of a virtual function at once.

## Building and contributing

CONTRIBUTING.md: Visual Studio 2022, xmake, `xmake build`, and the unit tests (the exit code is the number of failed
tests). AGENTS.md holds the project's rules for every contributor and every AI agent.

Licensed under the GPL v3 with the modding exception in EXCEPTIONS.
