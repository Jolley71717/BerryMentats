#pragma once

#include "trace/Host.h"
#include "trace/Mark.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

// The engine trace (docs/ENGINE-TRACE.md): which of the engine's functions the game runs, how often, on which threads and
// in what order against each other and against other plugins' marks (Mark.h), counted while the game runs so a fix is
// proved on the rig rather than inferred from the decompile.
//
// Self-contained: it knows the game through Game.h and the game's own probe table (Probes.h) only, and everything else
// through its Host and its Command. Built as its own library (xmake's TraceCore) that the plugin links; the
// unit tests take its game-free headers.
// Nothing is patched until Command("on ...") names probes, and with recording off each probe costs one byte read.
namespace Trace
{
	class ModuleMap;
	class Ring;

	// At plugin load: the host, and the game's main thread (what the counts call `main`).
	void Init(Host& a_host, std::uint32_t a_mainThread);

	// The control language, on the main thread: on, off, dump, clear, list, only, ring, order, between, status. A reply
	// for the caller (the console command, src/plugin/Console.cpp).
	std::string Command(std::string_view a_args);

	// The game's data is loaded, so the other plugins' hooks are in (`ran` marks nothing before). Any thread.
	void SetDataReady();

	// Each frame, on the main thread: the line every 10 s while recording (each probe's calls, the ring's losses).
	void Tick();

	// The `players` filter: whether it wants the players' form IDs, and them, as the host knows them (the plugin: the player
	// character alone, src/plugin/Main.cpp).
	[[nodiscard]] bool WantsPlayers();
	void               SetPlayers(std::span<const std::uint32_t> a_formIds);

	// An F4SE or SKSE message for the trace (Mark.h), as the plugin's listener hands it over.
	void OnMessage(std::uint32_t a_type, const void* a_data, std::uint32_t a_length);

	// What the trace can say while the game crashes, on whatever thread faulted: plain reads, no lock, no allocation
	// (the plugin's exception line, src/plugin/Main.cpp).
	struct CrashFacts
	{
		bool           recording = false;
		std::uint32_t  frame = 0;      // BSGraphics::State's frameCount, 0 before the first probe went in
		std::uint64_t  rows = 0;       // ring rows written since the last clear
		std::uint64_t  dropped = 0;    // of them, written over
		std::uintptr_t stubs = 0;      // the probes' stubs' memory, 0 before the first `on`
		std::size_t    stubsSize = 0;

		// For what led up to it (CrashTail.h)
		const Ring*      ring = nullptr;     // null before the first `on`
		const ModuleMap* modules = nullptr;  // as last listed: never listed again here
		std::uint64_t    ticksPerSecond = 0;  // of Row::time
	};
	[[nodiscard]] CrashFacts Facts() noexcept;

	// A probe's name while the game crashes. A picked probe's is complete before the count that covers it is published and
	// never changes after (Picks::Table), so no lock is needed; empty for a number no probe has.
	[[nodiscard]] std::string_view CrashNameOf(std::size_t a_probe) noexcept;
}
