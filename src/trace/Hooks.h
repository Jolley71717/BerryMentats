#pragma once

#include "trace/Piece.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What of the game's code other DLLs have changed (docs/ENGINE-TRACE.md, "What other DLLs changed"), read from the game's
// memory alone: function starts that jump out of the exe, calls and jumps inside functions that lead out of it, and
// pointers among the exe's constant ones (a vtable's slots) that do. It reads and lists. A change is not a fault, and
// several DLLs on one place is common and often fine.
//
// Game-free (Trace.cpp fills the GameMemory), so the unit tests run the scan on images written as bytes, on Linux too.
namespace Trace::Hooks
{
	enum class Kind : std::uint8_t
	{
		kFunction,  // a function's first instructions are a jump out of the exe
		kCall,      // a call inside a function leads out of the exe
		kJump,      // likewise a jump
		kSlot,      // a vtable's slot, or a pointer in another constant table of the exe's code pointers
	};

	struct Change
	{
		Kind          kind = Kind::kFunction;
		std::uint32_t place = 0;       // the +RVA changed
		std::uint32_t function = 0;    // the +RVA of the function it is in; a slot: where its table starts
		std::uint32_t index = 0;       // a slot: its number in the table
		bool          vtable = false;  // a slot: the table is a C++ class's vtable, by the type information before it
		bool          under = false;   // a probe of this plugin's sits on the place: this is the hook under it
		std::uint64_t target = 0;      // where the place leads
		std::uint64_t code = 0;        // and from there through trampolines: the hook's own code, as far as it can be told
		std::string   owner;           // the file name of the DLL that code is in; empty: memory no module owns
		std::string   goes;            // `code` as ModuleMap::Describe has it
		std::string   name;            // the function's, as Core::FunctionAt has it (Read fills it), or empty
	};

	struct Found
	{
		std::vector<Change> changes;           // by place
		std::size_t         functions = 0;     // how many functions .pdata has
		std::size_t         own = 0;           // places changed by this plugin itself, with nobody else's hook under it
		std::size_t         unproven = 0;      // bytes that read as such a call but aren't known to be an instruction: not listed
		double              milliseconds = 0;  // what the scan took
	};

	// One DLL's changes, counted.
	struct Owner
	{
		std::string name;  // empty: memory no module owns
		std::size_t functions = 0;
		std::size_t calls = 0;  // and jumps
		std::size_t slots = 0;

		[[nodiscard]] std::size_t Places() const { return functions + calls + slots; }
	};

	// The scan. It decodes only the functions that hold a call or a jump whose target is code outside the exe.
	Found Scan(const GameMemory& a_memory, const ModuleMap& a_modules);

	// The scan of the running game: for the report, and the command. The game stands still for it. Main thread.
	Found Read(Core& a_core);

	// The DLLs, the one with the most places first.
	std::vector<Owner> ByOwner(const Found& a_found);

	// What was changed, without where it leads: "call in +1A00".
	std::string How(const Change& a_change);

	// One place in words: "+1A2B call in +1A00 -> SomeMod.dll+30".
	std::string Line(const Change& a_change);

	// The command's reply: every DLL's counts with no a_which, else the places of the DLL it names (its extension may be
	// left out), of "memory" (what no module owns) or of "all", to a_host's log, or to a file beside it when they are many.
	std::string Answer(const Found& a_found, std::string_view a_which, Host& a_host);

	// `enginetrace hooks [dll|memory|all]`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
