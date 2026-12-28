#pragma once

#include <cstdint>
#include <optional>

#include "game/Info.h"

// The little the trace core asks of the game itself, answered by each game's own src/<game>/Game.cpp with its CommonLib.
// Everything else in src/trace is the same for every game.
namespace Trace::Game
{
	// The game's own count of rendered frames, or null while there is none yet.
	const volatile std::uint32_t* FrameCount();

	// A form's ID, read from the TESForm* a_form. It may fault on a stale pointer: the caller guards it.
	std::uint32_t FormId(std::uint64_t a_form);

	// The text of the script string a native function was given (a BSFixedString const*), ended by a 0. It may fault on a
	// stale pointer: the caller guards it.
	const char* ScriptText(std::uint64_t a_string);

	// The Address Library's offset for an ID, exactly, or nothing for an ID it lacks (CommonLib's own lookup ends the game
	// for one): what a picked ID is looked up with.
	std::optional<std::uint32_t> OffsetOf(std::uint32_t a_id);

	// The offset for an ID of the built-in table's, or nothing when the library lacks it.
	std::optional<std::uint32_t> BuiltInOffset(std::uint32_t a_id);

	// The Address Library's ID for an offset, exactly, or nothing when it has none there (the lowest, when it has more).
	std::optional<std::uint32_t> IdAt(std::uint32_t a_offset);
}
