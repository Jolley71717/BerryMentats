#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "game/Info.h"

// What the plugin around the trace core needs of its game and that game's script extender (F4SE, SKSE). Each game's own
// src/<game>/Plugin.cpp defines these beside its load entry point, which calls Plugin::Start; Main.cpp is the rest, the
// same for every game.
namespace Plugin
{
	namespace Game
	{
		using namespace Trace::Game;  // the game's names (game/Info.h)

		// The log the script extender's CommonLib made for the plugin.
		void Info(std::string_view a_line);
		void Warn(std::string_view a_line);

		// The folder that log is in, or nothing, and the name the script extender has for the plugin (the log's name).
		std::filesystem::path LogFolder();
		std::string           PluginName();

		// The call in the game's frame, on its main thread, that goes through ours: in the function with Address Library ID
		// `function`, `offset` bytes in (+rva), to the function `target` (+targetRva), which takes and returns nothing.
		struct FrameCall
		{
			std::uint32_t function = 0;
			std::uint32_t offset = 0;
			std::uint32_t rva = 0;
			std::uint32_t target = 0;
			std::uint32_t targetRva = 0;
		};
		extern const FrameCall FRAME_CALL;

		// The call at a_site written to go to a_hook, by the script extender's trampoline; where it went before.
		std::uintptr_t WriteCall(std::uintptr_t a_site, void (*a_hook)());
	}

	// At plugin load, on the main thread, the log being there.
	void Start();

	// The game's data is loaded: the script extender's message says so (Trace::Game::DATA_READY). Any thread.
	void DataReady();
}
