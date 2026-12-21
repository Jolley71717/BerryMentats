#pragma once

#include <string_view>

// The game this build is for, as the log and the replies name it. Each game has its own (src/<game>/game/Info.h).
namespace Trace::Game
{
	inline constexpr std::string_view NAME = "Skyrim Special Edition";
	inline constexpr std::string_view VERSION = "1.7.104";             // the version the probe table was read in
	inline constexpr std::string_view COMMONLIB = "CommonLibSSE-NG";  // whose names the shipped table has
	inline constexpr std::string_view EXTENDER = "SKSE";              // who loads the plugin, and sends its messages
	inline constexpr std::string_view DATA_READY = "kDataLoaded";     // its message once the game's data is loaded
}
