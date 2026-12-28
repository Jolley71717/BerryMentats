# The trace's pieces

The trace records which of the game's functions ran, in what order and on which threads. The pieces explain a recording:
what led up to a crash, what was slow, who called, which thread was wrong, what other DLLs changed. This is the plan they
are built to.

## Rules for all of them

- Everything is in the plugin's DLL. What it writes is text: the log, a CSV, JSON, and a web page with no script in it.
  The download holds no .exe and no script, and nothing is drawn in the game.
- Both games. A piece knows the game only through `src/trace/Game.h`, and what a game answers is in `src/<game>/Game.cpp`.
- Recording must stay cheap, or the times it gives are its own. Nothing called from `Record` (Trace.cpp) takes a lock,
  allocates, formats text or asks Windows for more than the clock and the thread's number. Work is done at the command,
  over a copy of the ring (`Recorder::Take`).
- Nothing is said that the rows don't show. A ring that dropped or lost rows says so in the answer, as `order` and
  `between` do. Another DLL "changes" a function, it is not blamed.
- The CSV's columns stay where they are. New ones go at the end.
- File names only, never a folder: a path holds the player's name.

## The shared base

- A row (`Record.h`) has the clock as the call came (`time`) and the return address it came with (`caller`), beside its
  frame, thread, probe, tag and extra. A wrap's return row and a mark have no caller.
- `Modules.h` says whose an address is: `+1A2B` in the game's exe, `SomeMod.dll+1A2B` in a DLL.
- `Piece.h`'s `Core` is all a piece sees of `Trace.cpp`. Each piece has a command word and `src/trace/<Piece>.h/.cpp`.
- The arithmetic of a piece (rows in, answer out) goes in its header or a game-free source, so the unit tests run it on
  Linux too. Windows and the game stay at the edge.

## The pieces

| Piece | Command | Files | What it says |
| --- | --- | --- | --- |
| Timing | `time` | `Timing`, `Stub.h`, the probe kinds in `Trace.cpp` | how long each call took, the worst ones, and what filled the slowest frames |
| Threads | `threads` | `Threads` | each function's threads, what ran on two at once, and calls that break an expectation |
| Callers | `callers` | `Callers` | who called each function, the game or which DLL, how often |
| Crash tail | none | `CrashTail`, the fault handler in `src/plugin/Main.cpp` | the last recorded calls before the game went down, and whose code is on the stack |
| Form names | `names` | `FormNames`, `Game.h`, `src/<game>/Game.cpp` | the name and kind behind a form ID |
| Hooks | `hooks` | `Hooks` | the functions, calls and vtable slots that now lead into another DLL, by DLL |
| Coverage | `ran` | `Coverage`, `Marks.h` | every function of the game that ran during an action, in order, as a CSV |
| Report | `report` | `Report` | a recording as a page and as JSON, alone or beside an earlier one |
| Timeline | `timeline` | `Timeline` | the recording as a file ui.perfetto.dev draws, a track for each thread |
| Papyrus marks | none | `PapyrusMarks`, the probe `papyrus_mark` | a script's own named marks among the rows (Fallout 4) |

### Timing

`time <probe,...>` puts probes in that see the function return too. Today's wrap can do that only for a function with no
stack arguments whose first instructions leave the stack alone. A timed stub copies the stack arguments into a frame of
its own and calls the moved instructions from there, so any function can be timed whose arguments fit. It keeps the flags
and registers a wrap keeps, and has unwind data, so an exception passes through it. Its return row is the same as a wrap's
(extra 1), so `between` works over it. A call that never returned is counted, not guessed.

Nested calls are told apart: a function's own time leaves out the timed functions it called.

### Threads

Which thread is right can't be known from outside, so the piece has two halves. It flags by itself what is unusual: a
function that mostly runs on one thread and sometimes on another, one that runs off the main thread, two threads inside
one function at once (where it is timed), and another DLL's hook on a function that runs off the main thread, which is
where a hook written for the main thread goes wrong. And it can be told: `threads expect <probe> main|other|one` says what
should hold, and every call that breaks it is counted, with the first ones' frame, thread and caller.

### Coverage

The others look at functions somebody named. This one finds them: each function's first call in a stretch of play, with
its time, frame, thread and caller. What it gives is the list, not a verdict on it. An int3 on each function's first
byte is hit once, taken away by the exception handler and never costs again, so it can watch the whole exe where a probe
each could not. It has notes of its own and doesn't use the ring.

`Coverage.h` is the bookkeeping, `Marks.h` the exceptions and the stopped threads. While the marks are in, the pieces that
patch the game's code or compare it are refused (Trace.cpp's `Command`). Another that reads the game's code asks
`Coverage::MarksIn()` first.

### Report

The page and the JSON hold the same facts: the recording's header, each probe's counts, threads and callers, the times
where there are any, the flags, the hooks, and the last rows. Beside an earlier JSON, each figure has the earlier one next
to it and the differences come first. The other pieces give the report their part as data (their `Read`), not as text.
