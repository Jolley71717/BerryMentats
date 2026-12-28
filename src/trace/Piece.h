#pragma once

#include "trace/Decode.h"
#include "trace/Modules.h"
#include "trace/Record.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What Trace.cpp hands a piece (docs/PIECES.md): a part of the trace with a file and a command word of its own. A piece
// reads the recorder through this and never reaches into Trace.cpp. Main thread only, but for what a piece says is called
// from Record.
namespace Trace
{
	class Host;

	namespace Decode
	{
		struct Image;
	}

	// One word of a command, and the line from it on (a probe list may have spaces in it).
	struct Word
	{
		std::string_view text;
		std::string_view rest;
	};

	// A stretch of the exe's mapped image that can be read, by its section's own flags in the exe's header (a DLL may have
	// changed the pages' since).
	struct Section
	{
		Decode::Range range;
		bool          code = false;      // executable
		bool          constant = false;  // initialized data nobody was meant to write: .rdata and the like
	};

	struct CodeRange
	{
		std::uintptr_t begin = 0;
		std::uintptr_t end = 0;
	};

	// A probe that is in: the address patched, and where the hook it is stacked on leads (0: none under it).
	struct Placed
	{
		std::uintptr_t at = 0;
		std::uintptr_t under = 0;
	};

	// The game's exe in memory and what is around it, for a piece that reads the game's code (Hooks.h).
	struct GameMemory
	{
		Decode::Image              image;
		std::vector<Section>       sections;
		std::vector<Decode::Range> loaderTables;  // the imports', the delayed imports' and the control flow guard's pointers
		std::vector<CodeRange>     code;          // the process's executable memory outside the exe, sorted
		Decode::Reader             read;          // any other memory, without faulting
		CodeRange                  stubs;         // the probes' stubs
		std::vector<Placed>        placed;
		std::uintptr_t             self = 0;      // an address in this plugin's DLL
	};

	class Core
	{
	public:
		virtual ~Core() = default;

		virtual Host&            GetHost() = 0;
		virtual Recorder&        GetRecorder() = 0;
		virtual const ModuleMap& Modules() = 0;      // listed again when a DLL has been loaded since
		virtual std::uint32_t    Frame() = 0;        // the game's drawn frames so far
		virtual std::uint32_t    MainThread() = 0;
		virtual double           TicksPerMicrosecond() = 0;  // of Row::time

		// The probes: the built-in table's, then the picked ones, numbered 0 up to Probed().
		virtual std::size_t      Probed() = 0;
		virtual std::string_view NameOf(std::size_t a_probe) = 0;
		virtual std::string      StateOf(std::size_t a_probe) = 0;  // on, idle, off, refused
		virtual std::string      WhereOf(std::size_t a_probe) = 0;  // "id=N +RVA", or "mark"
		virtual std::string      StackedOn(std::size_t a_probe) = 0;  // whose hook it went in on ("SomeMod.dll's hook"), or empty

		virtual const Decode::Image& GameImage() = 0;  // the game's code and .pdata (Decode.h)

		// The name the shipped table or the local names file gives an Address Library ID, or nothing.
		virtual std::string_view NameOfId(std::uint32_t) { return {}; }

		// Whether the game's data is loaded (SetDataReady): every plugin has hooked by then what it hooks at load.
		virtual bool DataReady() { return false; }

		// A probe list as the commands take it ("all", names, IDs). a_pick: one not probed yet is picked, as `on` does.
		// Nothing, and a_error a whole reply, when it can't be read.
		virtual std::optional<std::vector<std::size_t>> ProbeList(std::string_view a_text, bool a_pick, std::string& a_error) = 0;

		// Listed anew at each call (some milliseconds).
		virtual GameMemory GetGameMemory() { return {}; }

		// The game's function at an offset, "ID 2229913 Actor::Reset3D", the ID alone when it has no name, or nothing.
		virtual std::string FunctionAt(std::uint32_t) { return {}; }
	};
}
