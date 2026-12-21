#pragma once

#include <cstdint>
#include <string_view>

// Fallout 4's probes and functions that the tests shared by the games use as examples. Each game's own has the same names.
namespace Samples
{
	inline constexpr std::string_view FOLDER = "fallout4";  // the game's own folder under src

	inline constexpr std::string_view ACTOR = "Actor_Reset3D";             // its tag is an actor; ordered
	inline constexpr std::string_view ACTOR2 = "AIProcess_Update3dModel";  // another
	inline constexpr std::string_view PLAIN = "TESQuest_SetStage";         // ordered, its tag no actor
	inline constexpr std::string_view COUNTED = "JobList_Wait";            // counted, not ordered

	// A function CommonLib names.
	inline constexpr std::uint32_t    NAMED_ID = 2229913;
	inline constexpr std::string_view NAMED = "Actor::Reset3D";

	// A function in no table, its place, and the bytes a probe picked there moves.
	inline constexpr std::uint32_t PICKED_ID = 2200919;
	inline constexpr std::uint32_t PICKED_RVA = 0x500BA0;
	inline constexpr std::size_t   PICKED_MOVED = 5;
}
