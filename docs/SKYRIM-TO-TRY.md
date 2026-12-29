# The Skyrim build: the checks in the game

The first seven were seen to work in Skyrim Special Edition 1.7.104 (SKSE64 2.3.1), with SkyrimCoop and RaceMenu
loaded beside it. The same seven passed in Fallout 4 1.11.240 beside F4Multiplayer after the split (its frame check used a probe of its
own table: Fallout 4 has no `Main_Update`). Run them again after a change to the shared part or to a game's table.

1. **It loads.** With the DLL in `Data\SKSE\Plugins` and nothing asked of it, the game reaches the main menu, and
   `BerryMentats.log` in `Documents\My Games\Skyrim Special Edition\SKSE` has `EngineTrace: for Skyrim Special Edition
   1.7.104`, the console command's line, and no line with `no frame call` or `no command`.
2. **The console command.** `bm` and `enginetrace list` answer in the console; `list` names the table's 35 probes.
3. **The first probe.** `bm on Main_Update`, wait, `bm status`, `bm dump`: calls climb about once a frame, all on the main
   thread, the `frame=` number moves, and the 10-second line comes (that line proves the frame call).
4. **The whole table.** `bm on all`, then load a save, walk into a town, `bm off`, `bm dump`: no `refused` line, rows in
   `BerryMentats.csv`.
5. **A function by ID and by name.** `bm on 24740` and `bm on TESObjectREFR::GetScale` are both put in. (A function
   whose first bytes hold a branch, such as `Actor::SwitchRace`, is refused with that reason: that is right too.)
6. **The ini.** `sProbes = NPC_LoadHead` under `[Trace]` in `BerryMentats.ini`: put in by itself once the data is loaded.
7. **Another plugin's hook.** With a plugin that hooks one of the table's places, its probe says `stacked on` and
   both run (RaceMenu hooks `Head_PreparePart`'s place).

Seen in 1.7.104, beside SkyrimCoop and RaceMenu:

8. **A form's name.** `bm names 13BBF` answers `NPC_ Nazeem from Skyrim.esm`, and `bm names 14` says "the player" and not
   the character's name. With `bm names on`, a dump's last column has names for the rows whose tag is a form ID.
9. **A script's mark.** With `papyrus_mark` on, a script that runs `Debug.Trace("BM: my name")` leaves a row named
   `BM: my name` in the CSV. The game's own Papyrus log can stay off.
10. **A crash.** Record a few jumps, `bm dump`, then crash the game on purpose (SkyrimCoop has a test command for it).
    `BerryMentats-crash.txt` ends with the calls the dump's last rows show, SkyrimCoop still writes its own crash report,
    and SKSE its minidump.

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
