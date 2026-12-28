# The engine trace

A rig run can prove what the game runs, not only what the decompile says it would: which engine functions were
called, how often, on which threads, and in what order against each other and against other plugins' work (their
marks). The trace counts calls to engine functions (probes: a compiled-in table, and any function picked by its
Address Library ID) while the game runs, keeps an ordered record of the ones that matter for ordering, and writes both
out on demand, in lines a rig plan's checks read.

It is a developer's tool: installing the plugin is the opt-in. Even then nothing is patched until the console's
`enginetrace on`, or the ini's `sProbes` key, asks for probes by name or ID.

Below, `<plugin>` is the plugin's name, its DLL's file name without `.dll` (src/trace/Mark.h's `RECEIVER`). Its log
is `<plugin>.log` in `Documents\My Games\Fallout4\F4SE`, its ini `Data\F4SE\Plugins\<plugin>.ini`.

## The two games

The plugin is built for Fallout 4 1.11.240 (F4SE) or for Skyrim Special Edition 1.7.104 (SKSE) from one source, under
one name. What this page says of how a probe runs, the recorder, the verbs and the verdicts holds for both. Its examples
and addresses are Fallout 4's unless they say otherwise. What differs in Skyrim is in ["In Skyrim"](#in-skyrim).

## Probes

The built-in probes are compiled in (`src/<game>/game/ProbeTable.h`). Each was read in the game's own code (1.11.240,
decompiled) before it went in: its prologue, that no jump lands inside the bytes it moves, and what its arguments are.
The table's comment gives each one's evidence by +RVA. Any other function can be picked by ID
(["Probes picked by ID"](#probes-picked-by-id)). Kinds:

- **entry**: the function's first whole instructions (5 to 16 bytes) move to a stub of ours and a 5-byte jump takes
  their place. Every caller is seen, direct or through a vtable.
- **wrap**: as an entry, but the stub calls the rest of the function and records again as it returns: a row with
  extra 0 as it is entered and one with extra 1 as it returns, on the same thread. Only for code with no stack
  arguments whose moved instructions don't touch rsp. `JobList_MainStep` is one: +BD7240, wrapped at the 10-byte
  thunk +BD6D40 that is its only way in (DynamicJobList's handler table, an initialized pointer at +2F31048). Despite
  its name it doesn't run on the main thread (["JobList_MainStep's thread"](#joblist_mainsteps-thread)).
- **call**: one `call rel32` points at a stub instead. That caller only (used where the function itself is too small to
  patch: `Actor_GetLevel` is 16 bytes, so its two calls from the leveled-list code are probed).
- **slot**: one vtable slot points at a stub. Calls through that class's vtable only (`Actor_Update`: Actor's vtable,
  slot 0xCF; the player's own vtable has its own update and is not counted).
- **mark**: nothing patched. A point in another plugin's own code, sent as an F4SE message (["Marks"](#marks)).

`enginetrace list` shows them all, with their state. Today's table: `Actor_Reset3D` +C742F0, `Actor_Reset3DRun`
+CA2550, `AIProcess_Update3dModel` +D02600, `ReleaseList_4C18D0` +4C18D0, `TaskQueue_Drain` +C45150,
`JobList_MainStep` +BD7240 (wrap), `JobList_Wait` +16884A0, `Actor_Update` (slot 0xCF), `Actor_MoveStep` +C66910,
`Actor_ApplyMovementDelta` +CAB070, `Actor_SetPosition` +C60B50, `Actor_Swim` +CA5F90, `Actor_Subgraph_CB3560`,
`Actor_WeaponSubgraph_CB37A0`, `TESQuest_SetStage` +66B550, `TESQuest_SetCompleted` +66ACE0, `QuestEvent_668260`,
`Budget_AddObject` +3903E0, `Budget_RemoveObject` +3905A0, `Actor_GetLevel_31939B`, `Actor_GetLevel_317960`, the
engine's window-message pumps `Pump_C336B0`, `Pump_C33950`, `Pump_C3A010`, `Pump_C3B030`, `Pump_C42470`, and
F4Multiplayer's marks `f4mp_frame`, `f4mp_disable`, `f4mp_reset3d_queued` (and `f4mp_drop3d_hold`, `f4mp_drop3d_release`,
reserved for when it holds 3D drops).

### JobList_MainStep's thread

`JobList_MainStep` (+BD7240, ID 2227626) is the frame's job-list step, not a step of the main thread. A rig run showed
it: `calls=423904 main=0 threads=1`. The game's code says why:

- +BD44A0 (ID 2227533) starts one thread of its own, named "JobListManager", and makes the frame's job lists.
  DynamicJobList's handler is the thunk +BD6D40, which jumps to +BD7240.
- That thread's loop, +BD7430 (ID 2227631, JobListManager::ServingThread), waits to be woken, then starts each job list
  in turn, waits for it and calls its handler. So +BD7240 runs there, once a frame.
- Main::OnIdle (+C339D0, ID 2228917) wakes it at +C34035 (through +BD5190, ID 2227537), culls and updates while it
  runs, and waits for it at +C346BB (through +BD51C0, ID 2227538) before the console's queue and the plugin's frame call.

So the main thread and the step run at the same time, and nothing the main thread does is ever nested in the step.
`between` takes a span on the thread that ran it (["The command"](#the-command)), so `between JobList_MainStep ...`
counts spans on the JobListManager thread, and the main thread's rows while a span is open come out as `concurrent`.

`TaskQueue_Drain` follows it there. The step calls +C35690 (ID 2228933), which drains the task queue (+C356BA). OnIdle
drains it on the main thread itself (+C3488B) only in a frame where it didn't wake the job lists. So in play the
task queue, and F4SE's tasks after it (below), usually run on the JobListManager thread. The dump's `main=` and
`other=` for `TaskQueue_Drain` show the split.

### TaskQueue_Drain and F4SE's hook

F4SE hooks +C45150 (ID 2229181) itself, before any plugin loads: its task interface (the tasks other plugins hand F4SE
to run on the game's thread) writes a 6-byte `FF 25` jump over the function's start, to a function of its own in
`f4se_1_11_240.dll`. F4SE's public source names the function the game's message-queue task processing and hooks it the
same way. That hook calls the game's function first, through a trampoline that runs the moved bytes, and then runs
F4SE's own queued tasks, its permanent ones first, under its own lock. It hands the game's result back unchanged.

So `TaskQueue_Drain` always goes in stacked on F4SE's hook (`list` says `stacked on f4se_1_11_240.dll's hook`), and
its stub runs before both. Our `E9` takes the first five bytes of F4SE's jump, and the stub records, then jumps where
F4SE's jump went. Each call then runs in this order:

1. the probe's row (the arguments are the caller's, so the tag is still the queue);
2. the game's own messages, from F4SE's hook through its trampoline;
3. F4SE's queued tasks, other plugins' work handed to F4SE among them.

A `TaskQueue_Drain` row marks the start of all three, not of the game's drain alone. An entry probe has no row for the
return, so nothing in the ring says where the game's part ends and F4SE's begins. The count is the same either way:
one call of the hook is one call of the game's function.

### Probes picked by ID

A word of `enginetrace on` or `sProbes` that is no built-in probe is looked up, in this order, as:

- an Address Library ID (`2200919`, or `ID_2200919`, the name a picked probe without one lists as);
- a name CommonLibF4 gives one function (`Actor::Reset3D`). `src/fallout4/game/CommonLibNames.h` holds the 1307 functions
  CommonLibF4 calls by ID, generated from its headers by `xmake l tools/names.lua` (`--check` says whether it is up to
  date with `lib/commonlibf4`; the Linux tests run that). A name CommonLibF4 gives more than one ID is refused: pick one
  by ID;
- a name in `<plugin>-names.tsv` beside the DLL, if there is one: `ID<TAB>name` lines, `#` comments, or a first line
  naming `id` and `name` columns in any order. It is the user's own file, never shipped; the log says how many names it
  read.

An ID becomes an entry probe of the function the Address Library puts there, numbered after the table's (128 at most),
with the name CommonLibF4 or the names file gives it (`<name> picked: id=N +RVA (name from X)` in the log). An ID the
Address Library doesn't have is refused; one at a built-in entry probe's place is that probe. A picked probe's tag is
rcx's low 32 bits, its extra 0.

Its first instructions are planned from the exe as it is in memory (`src/trace/Decode.cpp`, with the Zydis decoder):

- The ID must start a function by the exe's .pdata. Refused: an address inside a function, a chained part of another
  function, and a leaf function (no unwind data, so no end to check against: `JobList_Wait`'s +16884A0).
- Whole instructions are decoded up to 5 bytes or more (24 at most) and moved to the stub. A rip-relative operand
  (`mov rax, [rip+x]`) has its displacement set again for the stub's place. Refused: a relative branch or call, an
  indirect jump, a return or an int3 (the padding after a function) among them; a function shorter than 5 bytes; an
  address-size-prefixed rip operand.
- No jump may land inside the moved bytes (the start itself is fine). The function's own code is followed from its
  start and from its chained parts by every branch, as far as a return or an unconditional jump, and every branch
  target and rip operand is checked. So is every 4-byte value in its code that, read as an RVA, points inside them: a
  switch's table of addresses. Code that can't be decoded on the path from the start refuses; after a call (it may
  not return), or in a part reached only through a table, it is read as data.
- Not checked: another function's jump into the first bytes. Compiled code has no reason to make one.

Over the whole 1.11.240 exe, 124,437 of its 129,016 functions plan in about half a second. Of the rest, 4,491 have a
relative branch among their first bytes, 86 are too short, one has an indirect branch there and one has a jump back
into them. Every built-in entry probe plans as the table has it. The unit tests check both when `BM_GAME_EXE` names the
exe (the sweep with `BM_SWEEP` set too).

### Stacking on other plugins' hooks

A place another plugin has hooked is probed on top of their hook, not refused, when their hook is one of these:

- a function's start that is a 5-byte `E9 rel32` or a 6-byte `FF 25 disp32` (F4SE's own form, Write6Branch: F4SE
  hooks `TaskQueue_Drain`'s +C45150 so): the stub records, then jumps where their jump went, read from their jump. Our
  `E9` takes their first five bytes; their hook runs as before, and the game's code through their trampoline;
- a call site whose `E8` calls code outside the game's exe: the stub records, then calls their target;
- a vtable slot that points outside the game's code: recorded, then passed on.

The log and `list` name whose hook it is: `stacked on f4se_1_11_240.dll's hook`, found by following their jump through
up to three trampolines (`E9`, `EB`, `FF 25`, `mov rax/r11, imm64; jmp`) to the module that owns the code (its file
name only). Only the game's own bytes are ever written, with the same thread stop and the same check: the bytes seen
when the stub was made must still be there when the patch is written, or it is refused. Nothing in another module's
memory or trampoline is changed.

### How a probe runs

An entry, call or slot stub never wraps the engine's function. It saves every volatile register and the flags, calls
the recorder with the probe's number and the four argument registers, puts everything back, runs the moved
instructions (an entry probe) and jumps on. The function then runs with exactly the arguments, stack and return
address its caller gave it, and returns its own value straight to that caller. So one stub serves every signature,
float and stack arguments included (the unit tests run stubs against functions written as bytes to prove it). A moved
instruction that reads memory relative to the instruction pointer (`Pump_C42470`'s) has its displacement set again for
the stub's place. A wrap's stub then calls the rest with a frame of its own (32 bytes of shadow space, 16-aligned),
keeps rax and xmm0 across its second record, and returns them.

Off, a stub reads one byte (`recording`) and goes straight on. The recorder takes no lock and allocates nothing: its
counters are relaxed atomics, and the ring is a fixed array of 262,144 rows (12 MB, made at the first `on`). A writer
claims its slot by compare-exchange, only from an older row, and writes its fields under that claim. A writer that
finds the slot already claimed, or holding a newer row (it was preempted while the ring went round), gives its row up
and counts it as `lost`, so no row is ever made of two calls. `clear` starts a new generation, so a write still in
flight from before it can't land in the cleared ring.

### Timing

`enginetrace time <probe,...>` says how long calls take. A timed probe has a stub of another kind (`src/trace/Stub.h`,
BuildTimed) that records as the function is entered (a row with extra 0) and again as it returns (extra 1), on the same
thread. Entry, call and slot probes can all be timed, picked ones too, and a function that starts with another plugin's
hook (its time is then the hook's and the function's together). `JobList_MainStep`, a wrap, and `f4mp_frame` have both
rows already and are only read. Any other mark is refused: it is one point in time.

The timed stub makes a frame of its own (328 bytes), copies the caller's shadow space and 16 stack arguments into it,
and calls the moved instructions from there. So a first instruction such as `mov [rsp+8],rbx`, which a wrap can't have,
finds what it expects. Every volatile register is kept on the way in and on the way out. The whole stretch has unwind
data, so an exception goes through it to the game's own handler. Off, it reads one byte as any stub does, and makes no
frame.

A probe that is in already is switched: its timed stub is written beside the plain one, and the jump (or the call, or
the slot) is pointed at it with every other thread stopped, as any patch is made. The old stub is left as it is, since a
thread may still be in it. The switch is made only over the trace's own jump. When another plugin has hooked the same
place since, it is refused with that reason and the probe stays as it was. `time off` switches back the same way.

While a probe is timed, its two rows carry the probe's usual tag, and its table `extra` (a quest's stage) is not recorded.
Each call is two rows and counts twice in `calls=` and `main=` of the dump and the 10-second line, as a wrap's always has.
`between` takes a timed probe as its span.

The reply is made from the ring's rows, a part each for the header, every timed probe and the five slowest frames:

```
time timed=2 rows=5120 frames=310 dropped=0 lost=0
Actor_Reset3DRun calls=12 total=30.10ms own=21.40ms avg=2.51ms worst=9.80ms frame=4533 tag=FF000801 unfinished=0 cut=0
slow frame 4533: 24.10ms from its first row to its last (61 rows), of it Actor_Reset3DRun calls=2 own=12.20ms main=12.20ms
```

- `own`: the total less the timed calls made inside it, on its thread. What it called that isn't timed is in it.
- `worst`: the longest call, with the frame it began in and its tag.
- `unfinished`: entered, with no return in the ring. It was still running, an exception went through it, recording was
  turned off in between, or it ran too near the end of its stack to be timed. Its time is not guessed.
- `cut`: a return whose entry the ring no longer has.
- A slow frame is measured from its first row to its last, of any probe on any thread. That is a weak measure: the frame
  began before its first row and went on after its last. With few probes on, a slow frame can look short. Its
  list holds the calls that began in it. `main` is the part on the main thread. Other threads run beside it, so the parts
  can add up to more than the frame.
- When the ring dropped or lost rows the reply says so, and the figures are of the calls still whole in it. A lost row can
  also pair a call wrongly, so ask again over a whole ring before trusting a single `worst`.

What the times hold:

- The clock (QueryPerformanceCounter) goes in steps, 0.1 microseconds on most PCs. A single call shorter than that reads 0 or
  one step. The average over many is right.
- The recorder's own work. A function that does nothing reads as the time between the entry's clock and the return's, which
  holds the ring's write and the copy of the arguments. Every timed call nested in another adds its whole cost to the
  outer one's time. Both are well under a microsecond, but not small beside a small function. Time a few functions, not
  the busiest ones.

The unit tests measure it and print it (`COST` lines in the Windows build's log): a call through a plain and through a
timed stub with recording off, on, and on with the row's clock and caller, and what a timed call of a function that does
next to nothing reads.

Limits, none of which the trace can see for itself:

- A function with more than 16 stack arguments (20 in all) would read wrong ones. Don't time one.
- Code that reads its own return address, to see who called it, finds the stub's.
- Two calls of one function with one tag, the inner one left by an exception: the inner gets the outer's return, and
  the outer is the one counted as unfinished.

### Safety

- Before every patch a built-in probe's place is checked against 1.11.240: the moved bytes, the call's target, the
  slot's function, and the Address Library's offset for its ID against the table's +RVA. A picked probe's function is
  planned from its code (["Probes picked by ID"](#probes-picked-by-id)). A place another plugin has hooked is stacked on
  (["Stacking on other plugins' hooks"](#stacking-on-other-plugins-hooks)): F4Multiplayer's Puppets hooks
  `Actor_Update`'s slot, and either order chains. Anything else is refused with a line in the log
  (`EngineTrace: <probe> refused: <why>`), never patched. The bytes seen then are compared again with every thread
  stopped, right before they are written: changed in between, the probe is refused.
- Patching happens with every other thread of the game suspended. The threads are listed by the kernel
  (NtQuerySystemInformation) into memory made beforehand, and listed again once all are stopped. A thread started
  since, a live one that couldn't be stopped, or one stopped inside the instructions being moved means everything is
  resumed and tried again, up to 50 times. A probe a thread keeps standing in is then refused by itself and the rest
  are put in. Between suspend and resume only system calls run.
- The stubs live in 256 KB of the trace's own, allocated near the game's code. F4SE's trampoline holds only the
  plugin's frame call (below).
- Each stub's framed stretches have x64 unwind data (RtlAddFunctionTable). The exception dispatch, debuggers and a
  crash dump's walker step from inside the recorder over the stub to the engine's caller (the unit tests walk one).
  RtlCaptureStackBackTrace and ETW's kernel-side walk don't read added tables and still stop at a stub, as they do at
  any code made at run time. So don't trust a WPR trace's stacks while the trace records.
- A form ID is read from an argument under `__try`: a stale pointer faults there and stops there.
- The ini's `sProbes` go in at the first frame after the game's data is loaded (F4SE's `kGameDataReady`), once every
  plugin has hooked what it hooks at load. A place another plugin has hooked by then is stacked on or refused, as
  above.
- Patches stay in once made; `enginetrace off` stops recording.

## The command

Type it in the game's console (the `~` key): `enginetrace <verb> ...`, or `bm <verb> ...` for short (left off, and the
log says so, when another command already answers to `bm`). The reply is printed in the console, one line
per `; `-separated part, and written to the log as `enginetrace: <reply>`. It runs on the main thread, from the
console's own queue (src/plugin/Console.cpp says how the game runs a console line). A line run on another thread (a
test tool's console line, which Skyrim can run on a job thread once in the world) waits for the next frame and runs
then, on the main thread.

| | |
|---|---|
| `enginetrace` / `status` | `enginetrace=on selected= in= refused= stacked= of= picked= filter= ring=rows/capacity dropped= lost= frame=` (`stacked`: put in on another plugin's hook; `picked`: probes picked by ID) |
| `enginetrace on [probe,...\|all]` | puts in the probes not in yet (all with no list), selects them, records. A probe is a built-in one's name, an Address Library ID or a function's name (["Probes picked by ID"](#probes-picked-by-id)), separated by commas or spaces; `all` is the built-in table and the picked ones |
| `enginetrace off` | stops recording; the counts and rows stay |
| `enginetrace dump` | one log line per probe, and the ring's rows to `<plugin>.csv` beside the log |
| `enginetrace clear` | every count and row gone |
| `enginetrace list` | each probe: name, kind, `id=N +RVA`, `on`/`idle`/`off`/`refused`, why it was refused or whose hook it is stacked on, `ordered`: `Actor_Reset3D entry id=2229913 +C742F0 on ordered; TaskQueue_Drain entry id=2229181 +C45150 on (stacked on f4se_1_11_240.dll's hook)` |
| `enginetrace only <formid>\|players\|all` | actor probes' calls for one actor, for the players (["The players filter"](#the-players-filter)), or everyone's. Probes whose tag is no actor (quests, job lists) and marks are never filtered |
| `enginetrace ring <probe,...\|all\|default\|none>` | which probes' calls become ring rows (`default`: the table's `ordered` ones). Busy probes (`JobList_Wait`, 39 callers, many a frame; `Actor_Update`; the movement probes) are counted only: named here, they fill the ring in seconds |
| `enginetrace order <a> <b> [same]` | over the ring: in each frame (with `same`, each frame and actor) where both ran, whether a's first call came before b's: `order a<b groups= held= broke= onlyA= onlyB= firstBroke= dropped= lost= verdict=` |
| `enginetrace between <span> <probe,...>` | over the ring: the listed probes' rows inside each of the span probe's spans, entered (extra 0) to returned (extra 1), on the thread that ran the span: `between span spans= inside= concurrent= split= open= stale= threads= onMain= firstInside= firstProbe= dropped= lost= verdict=`. The span is a wrap probe (`JobList_MainStep`, on the JobListManager thread) or `f4mp_frame` (on the main thread), or a probe timed with `time` |
| `enginetrace time [status]` | how long the timed probes' calls took, over the ring, and the slowest frames (["Timing"](#timing)) |
| `enginetrace time <probe,...>` | times these probes (names or IDs as `on` takes them): puts them in or switches them, has the ring keep them, and records. `timed= refused=`, the status, and why each refused one was |
| `enginetrace time off` | the timed probes are plain ones again; the rows stay, and `time` still reads them. `untimed= left=` and the status |

`verdict` is what a plan asserts:
- `pass`: there was evidence (`groups` or `spans` above 0) and the ring is whole (`dropped=0 lost=0`).
- `fail`: the rows show the order broken (`broke` or `inside` above 0).
- `empty`: there was nothing to judge.
- `unproven`: the ring dropped or lost rows (a row written over could hide a break, and a row lost could fake one),
  or, for `between`, a span never returned (`stale`).

Turn recording `off` before asking, so no row is mid-write while the ring is read.

`between`'s other numbers:
- `inside`: listed rows on a span's own thread while it was open, so nested in it.
- `concurrent`: listed rows from other threads while a span was open, by the ring's order (the order the rows were
  claimed in). The verdict leaves them out. A `pass` says none of the listed rows ran nested inside the span, not that
  none ran alongside it. For `JobList_MainStep`, whose spans are on the JobListManager thread, F4Multiplayer's
  main-thread marks are never inside. `concurrent` is the number that says whether they ran while the job lists did.
- `split`: spans in which `BSGraphics::State::frameCount` ticked. The frame count is not the anchor, so this shows the
  rig where the counter turns against the step.
- `open`: a span cut off by the ring's start or not yet returned.
- `stale`: a begin that never returned and isn't its thread's last, as when an exception unwinds out of the function
  past the stub. Every row after it on that thread would look inside, so the verdict is `unproven`.
- `threads`: the threads the span probe's rows came from (1 for both of today's spans).
- `onMain`: how many of the spans ran on the main thread (all of `f4mp_frame`'s, none of `JobList_MainStep`'s).

The dump's line for a probe:

```
EngineTrace: Actor_Reset3D on calls=12 main=10 other=2 threads=2 frames=4501-4620 filtered=0 ring=12
```

`main` is the game's main thread (the one F4SE loaded the plugin on); `other` is any other (the game's job threads,
Havok's). `threads` is how many distinct threads called it (`+` past 8).
`frames` is the first and last drawn frame (`BSGraphics::State::frameCount`) it was called in. While recording, a line
every 10 s gives the ring's losses so far and each selected probe's calls:
`EngineTrace: on at frame N, filter all, dropped=0 lost=0, calls: Actor_Reset3D=3 ...`.

The CSV's columns: `seq,frame,probe,thread,main,tag,extra,us,caller`. `tag` is the probe's subject (an actor's or a quest's form
ID, or a pointer's low bits). `extra` is a second number: a quest stage, a bool argument, a wrap's or `f4mp_frame`'s
0 for begin and 1 for end. A bool or a char argument is read at its own width (its register's low byte), and a stage at
its 16 bits, because the game's callers set only those bits and leave the rest of the register as it was. To confirm
the frame grouping `order` uses, look in the CSV: a `JobList_MainStep` pair (on the JobListManager thread) and the
`f4mp_frame` pair (on the main thread) of one frame should carry the same frame number, or `split` says how often they
don't.

## The ini

`Data\F4SE\Plugins\<plugin>.ini`, beside the DLL and named as it is. None ships with the plugin; without one nothing
is put in until the console asks.

```ini
[Trace]
; Probes put in at the first frame after the game's data is loaded, as `enginetrace on` takes them: names or Address
; Library IDs separated by commas or spaces, or all. Empty or missing: none.
sProbes = Actor_Reset3D,Actor_Reset3DRun,JobList_MainStep
```

The section and key names are case-insensitive (probe names are not), and only whole-line comments (`;` or `#`) are
skipped: a comment after the value is read as part of it. The log says what was put in
(`EngineTrace: sProbes: <reply>`), so a rig run counts from the main menu on.

## The players filter

`enginetrace only players` keeps the actor probes' calls for the players. The plugin knows one player, the player
character (form ID 14), so that is the list. F4Multiplayer's stand-ins are its own references, which this plugin
can't know: name one with `enginetrace only <formid>`. F4Multiplayer's own copy of the trace refreshes the list with its
stand-ins; taking them here as a message is a possible later step.

## Marks

Another plugin tells the trace about a point in its own code by an F4SE message: `F4SE::MessagingInterface::Dispatch`
to the receiver `<plugin>` (Mark.h's `RECEIVER`), message type `MARK_MESSAGE` (0x4B4D5254, "TRMK"), the data a 16-byte
`MarkMessage` `{ version = 1, mark (a MarkId), tag, extra }`. F4SE calls the receiver's listener at once on the
sender's thread, so the thread and frame recorded are the sender's. A sender copies `src/trace/Mark.h` (it needs
nothing else). `MarkId` numbers are fixed (frame 1, disable 2, queued reset 3, drop hold 4, drop release 5) and are
F4Multiplayer's today; a new mark takes the next number.

A mark is recorded only while recording is on and only if `enginetrace on` named it (or `all`), like any probe.

## In a rig plan

A plan turns the trace on, clears it right before its scene, runs the scene, stops recording, dumps, and checks the
dump's lines and the order replies. F4Multiplayer's rig plans (`tools/rig/plans/README.md` there) send these lines
through that mod's dev channel today, to its own copy of the trace; sending them to this plugin's console command is
work left for the rig. The lines themselves stay the same:

```
enginetrace on Actor_Reset3D,Actor_Reset3DRun,AIProcess_Update3dModel,JobList_MainStep,f4mp_frame,f4mp_disable,f4mp_reset3d_queued
enginetrace ring default
enginetrace only players
enginetrace clear
  (the scene)
enginetrace off
enginetrace dump
  expect in the log: 'EngineTrace: Actor_Reset3DRun on calls=[1-9]' -- the reset ran
  expect none:       'EngineTrace: .* refused' -- every probe went in
enginetrace order Actor_Reset3D AIProcess_Update3dModel same
  expect the reply:  'groups=[1-9][0-9]* .*dropped=0 lost=0 verdict=pass'
enginetrace between JobList_MainStep f4mp_disable,f4mp_reset3d_queued
  expect the reply:  'spans=[1-9][0-9]* .*dropped=0 lost=0 verdict=pass'
  read 'concurrent=': F4Multiplayer's marks that ran while the job lists did
```

The scene should fit in the ring: at the default probes' rate (a few rows a frame) that is over a minute. `status`
during the scene, and the 10-second line, show `dropped=` climbing if not. Every dump line is one regex away: a count
of `EngineTrace: Pump_C3A010 on calls=0 ` checks that no nested pump ran, and so on.

`enginetrace on all` with the ring left at `default` doesn't fit a long scene. The busiest of the default ring's probes
were called about 4 million times an hour each on the rig, and over an hour about 12.8 million rows were written over:
the 262,144-row ring went round about every 75 seconds. Every `order` and `between` over such a ring says `dropped=`
with that count and `verdict=unproven`, so neither order is proven over the scene. The count is in every place a
reader looks: `status`, the 10-second line, the dump's first line, and the `order` and `between` replies. For a long
scene, turn on only the probes it needs, narrow the ring (`enginetrace ring <probe,...>`), or `clear` right before
the moment that matters and ask soon after it.

## The log at a crash

The plugin's log lines are written through one by one (CommonLibF4's `F4SE::Init` flushes spdlog at every line of the
log's level), so whatever the plugin wrote survives a crash. But between the 10-second lines, and with recording off,
it writes nothing, so a crash could come with no line of the plugin's near it.

So the plugin also puts in a vectored exception handler at load, first in line. When the game takes an exception a
crash ends with (an access violation, an illegal instruction or an `int3`, a divide by zero, heap
corruption and the like), the handler writes one line to the log before the game's own handlers run, and before a crash
logger's unless that one put its own vectored handler first in line after this plugin loaded:

```
[09:05:07.042] [ 812 ] [W] EngineTrace: exception C0000005 at +C45150 in the game's exe, thread 812 (main), frame 4521, recording on, ring rows 1200 dropped 3 (first chance: the game crashes unless a handler takes it)
```

The place is a +RVA in the game's exe, in the probes' stubs, or in the plugin's DLL, or an address elsewhere. The time
stamp is laid out as the log's other lines, so a view of the log's last seconds before the crash finds it.

- It is safe in a crashing process. It writes through a handle to the log of its own, opened at load (appends from it
  and from spdlog don't overwrite each other). It takes no lock (spdlog's may be held by the thread that faulted),
  allocates nothing and formats with `std::to_chars` into a buffer on the stack. One thread writes at a time, and a
  fault inside the handler doesn't write again. A stack overflow gets no line: the handler would run on the thread that
  overflowed, with only the guard page's slack left, and a second overflow there would end the game before a crash
  logger could write its report.
- It sees an exception before anyone has handled it, so it can't tell a crash from a fault someone catches (the game's
  own `__try`, the trace's form ID read). The line says "first chance", and each faulting address gets one line, then
  past 32 addresses one line a second at most, so a fault the game catches over and over doesn't fill the log.
- A fast fail (`__fastfail`) ends the process without any exception handler, and so without a line.
- It isn't the crash flight recorder of the roadmap: it says where and when, not the calls before.

## In Skyrim

- The log and the CSV are in `Documents\My Games\Skyrim Special Edition\SKSE`, the ini beside the DLL in
  `Data\SKSE\Plugins`. The ini's probes go in at the first frame after SKSE's `kDataLoaded`.
- The table has 34 probes, each read in 1.7.104's own code (`src/skyrim/game/ProbeTable.h` has the evidence): `Main_Update` +658870 (counted, not ordered), `Actor_DoReset3D` +739A40, `AIProcess_Update3DModel` +6F6720,
  and an NPC's head, step by step: `NPC_LoadHead` +3C3B70, `NPC_LoadHeadFile` +3C2EC0, `Head_Build` +3E7D10,
  `Head_PrepareParts` +433050 and `Head_PreparePart` +433120 (the face paint step, once for each head part).
- And how a player swims, jumps and lands, mounts, and sits: `Actor_Update` +67A7E0, `Actor_UpdateMovement`
  +67BAC0, `Actor_MoveStep` +67C380 and `Water_HeldByWater` +2F5930 (counted, not ordered); the calls of SetSwimming
  +6AE890 (`Swim_In` +67B337, `Swim_Out` +67B5DB, `Swim_WaterWalk` +67B713, and two of the player's, +744699 and
  +75DE28); the jump (`JumpHandler_Button` +7B3150, `Actor_Jump` +675110, its controller jump `Jump_ByActor` +6752BA,
  `JumpAnim_Event` +7CF1E0 and its `Jump_ByAnimEvent` +7CF269, `CharState_Jumping` +10C8030); the landing
  (`Controller_Land` +10C7D71, `Actor_FallDamage` +6BD530); `Actor_CanMount` +6D3720, `Actor_Mount` +6ABE40,
  `Actor_Dismount` +6AC260; and furniture (`Furniture_Activate` +26F340, `Player_UseFurniture` +749750, `Actor_GetUp`
  +691370, `Player_GetUp` +749990, and the sit state's setters `Actor_SetSitState` +6C2CC0, NPCs', and
  `Player_SetSitState` +75E4A0). The actor probes take the actor in rcx (`only` filters them); the controller's are
  tagged with the controller.
- The head probes are tagged with the NPC's form ID (its actor base: the player's is 7), not the actor's, so
  `enginetrace only` leaves them alone. A head loaded by `NPC_LoadHeadFile` is a ready-made one from a file and never
  reaches the paint step; one built by `Head_Build` does when its `extra` is 1.
- No wrap probe, and no marks: other plugins' messages are listened to, but no mark number is in the table. So `between`
  has no spans to judge. Examples elsewhere on this page that use them are Fallout 4's.
- 90,561 of 1.7.104's 93,770 functions plan when picked by ID; nearly all the rest have a branch among their first bytes.
  The shipped names are the 1007 functions CommonLibSSE-NG calls by ID.
- The frame call: Main::Update +658870 (ID 36564) runs once a frame on the main thread, and at +659311 (+0xAA1) calls
  +90A2D0 (ID 442673), which runs the console's queued lines. That call goes through the plugin.
- The console command takes the place of `GameComment` (or `BetaComment`), as in Fallout 4: their execute functions,
  +3755C0 and +3755B0, are `mov al,1; ret`.
- The checks in the game, and what they showed, are in [SKYRIM-TO-TRY.md](SKYRIM-TO-TRY.md).
- Anywhere but in 1.7.104, or with no Address Library file for it, the plugin says so in its log and patches nothing.

## How the plugin is built

- `src/trace/` is the trace core, the static library `TraceCore` (xmake.lua). It includes nothing of the plugin's and
  names no game: only Windows and the standard library. What it asks of the game is `src/trace/Game.h`.
  What it needs from whoever loads it is `Trace::Host` (`src/trace/Host.h`): memory near the game's code for its stubs,
  log lines, a flush, a file for the rows, and the local names file's text.
- `src/fallout4/` and `src/skyrim/` are each game's part, the same files in both: `game/ProbeTable.h` (the probes and
  their evidence), `game/Info.h` (the game's name and version), `game/CommonLibNames.h` (the shipped names),
  `game/Console.h` (the console's command tables), `Game.cpp` (the core's questions, through the game's CommonLib) and
  `Plugin.cpp` (the script extender's load, log and messages, and the place of the frame call). `xmake f --game=` picks
  the folder; CommonLibF4 and CommonLibSSE-NG are never in one build.
- `src/trace/Decode.cpp` is the static library `TraceDecode`: the exe's .pdata, the plan of a picked probe's first
  instructions and the stacking forms, with the Zydis decoder (`lib/zydis`, its decoder only). It knows nothing of
  the game but bytes, so the unit tests build it on Linux too. `src/trace/Names.h` and `Picks.h` (the name tables, the
  local names file, a probe list's words) are game-free headers.
- `src/plugin/` is the plugin: `Main.cpp` (the host, the ini, the frame call and the exception line), `Console.cpp`
  (the console command) and `Text.h` (their
  text handling, covered by the unit tests).
- The frame call in Fallout 4: Main::OnIdle +C339D0 (ID 2228917) runs once a frame on the main thread, and at +C34799 (+0xDC9) calls
  +BB91E0 (ID 4483602) right after the console's queue has run. That call goes through the plugin (its bytes checked
  first): the game's function, then the ini's probes once the data is in, then the trace's 10-second line.
  F4Multiplayer hooks the call before it (+C34794) and another place in OnIdle, never this one.
- The console command takes the place of `GameComment` (or `BetaComment`), commands the release game left doing nothing
  (their execute functions, +5F0170 and +5F0160, are `mov al,1; ret`), after checking the entry is still the game's.
  Its short name `bm` is set only when no script function or console command already has that name or short name: the
  game looks a line's first word up with +5BBE00 (ID 2204359), table by table, name or short name, and the first match
  wins.
- The unit tests (`tests/`) cover the core's game-free headers (the probe table, stubs run as machine code on Windows,
  the recorder, the ring, the verdicts, the dump's format), the decoder (real prologues of the game as bytes, each
  refusal on a made-up image, a picked function's stub and stubs stacked on `E9`, `FF 25` and `E8` hooks run as machine
  code on Windows), the name tables and the plugin's text handling. With `BM_GAME_EXE` naming 1.11.240's exe they also
  plan every built-in entry probe from the real exe (and, with `BM_SWEEP`, every function in it). Anything that
  touches the game is only tested in a game.
