# The Skyrim build: what still has to be tried in the game

The Skyrim plugin builds, and its tests pass against 1.7.104's own exe on disk. It has never been loaded in the game. Until
these have been seen to work, say so wherever the build is offered. Use a save you can lose.

1. **It loads.** With the DLL in `Data\SKSE\Plugins` and nothing asked of it, the game reaches the main menu, and
   `BerryMentats.log` in `Documents\My Games\Skyrim Special Edition\SKSE` has `EngineTrace: for Skyrim Special Edition
   1.7.104`, the console command's line, and no line with `no frame call` or `no command`.
2. **The console command.** `bm` and `enginetrace list` answer in the console; `list` names eight probes.
3. **The first probe.** `bm on Main_Update`, wait, `bm status`, `bm dump`: calls climb about once a frame, all on the main
   thread, the `frame=` number moves, and the 10-second line comes (that line proves the frame call).
4. **The whole table.** `bm on all`, then load a save, walk into a town, `bm off`, `bm dump`: no `refused` line, rows in
   `BerryMentats.csv`.
5. **A function by ID and by name.** `bm on 24740` and `bm on Actor::SwitchRace` are both put in.
6. **The ini.** `sProbes = NPC_LoadHead` under `[Trace]` in `BerryMentats.ini`: put in by itself once the data is loaded.
7. **Another plugin's hook.** With a plugin that hooks one of the eight places, its probe says `stacked on` and both run.

## Does the face paint step run for a friend's head?

The first question for it, from a co-op mod that puts another player in the game:

```
bm on NPC_LoadHead,NPC_LoadHeadFile,Head_Build,Head_PrepareParts,Head_PreparePart
bm clear
  (the friend appears, or their look changes)
bm off
bm dump
```

In the CSV, `tag` is the friend's NPC form ID (not the actor's). In the order the rows come:

- `NPC_LoadHead`, `Head_Build` with extra 1, `Head_PrepareParts`, then a `Head_PreparePart` row for each head part: the
  step runs for that head.
- `NPC_LoadHead`, `NPC_LoadHeadFile` and no `Head_Build`: the head came ready-made from a file, and the step is skipped.
- no `NPC_LoadHead` row with that tag: the head was never loaded by this road.

A `Head_PreparePart` row says the step was entered for that part, not that the paint came out right.
