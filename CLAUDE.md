# Project Instructions for AI Agents

This file provides instructions and context for AI coding agents working on this project.

## Project rules

The maintainer's standing rules for every agent are in AGENTS.md ("Project rules"). Read them before any change,
merge, rig test or message to anyone.

@AGENTS.md

## Build & Test

See CONTRIBUTING.md. In short:

```bash
xmake config -m releasedbg
xmake build -y
build/windows/x64/releasedbg/UnitTests.exe   # exit code = failed tests; a substring runs only matching tests
```

Anything that touches the game (`src/plugin`, `src/trace/Trace.cpp`) is only tested in a game.

## Architecture Overview

See docs/ENGINE-TRACE.md (the probes, how a probe runs and why it is safe, the command, the marks, how the plugin is
built) and README.md.

Maintainer-local instructions, if present, are in CLAUDE.local.md (not committed).
