#pragma once

#include <cstdint>
#include <string_view>

// Skyrim's probes and functions that the tests shared by the games use as examples. Each game's own has the same names.
namespace Samples
{
	inline constexpr std::string_view FOLDER = "skyrim";  // the game's own folder under src

	inline constexpr std::string_view ACTOR = "Actor_DoReset3D";           // its tag is an actor; ordered
	inline constexpr std::string_view ACTOR2 = "AIProcess_Update3DModel";  // another
	inline constexpr std::string_view PLAIN = "Head_PreparePart";          // ordered, its tag no actor (an npc)
	inline constexpr std::string_view COUNTED = "Main_Update";             // counted, not ordered

	// A function CommonLib names.
	inline constexpr std::uint32_t    NAMED_ID = 37925;
	inline constexpr std::string_view NAMED = "Actor::SwitchRace";

	// A function in no table, its place, and the bytes a probe picked there moves.
	inline constexpr std::uint32_t PICKED_ID = 24740;
	inline constexpr std::uint32_t PICKED_RVA = 0x3C4DC0;
	inline constexpr std::size_t   PICKED_MOVED = 5;
}
