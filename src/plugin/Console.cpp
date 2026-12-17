#include "plugin/Console.h"

#include "game/Console.h"
#include "plugin/Game.h"
#include "plugin/Text.h"
#include "trace/Trace.h"

#include <Windows.h>

#include <atomic>
#include <format>
#include <string_view>

// wingdi.h defines ERROR, which collides with the CommonLibs' names.
#undef ERROR

// The same for every game. How the game runs a console line, and what is the game's own here, is in
// src/<game>/game/Console.h.
namespace Plugin::Console
{
	namespace
	{
		constexpr auto        COMMAND = "enginetrace";
		constexpr auto        SHORT = "bm";
		constexpr auto        HELP = "Counts and orders the engine's calls: enginetrace (or bm) [status] | on [probe,...|all] | off | dump | clear | list | only | ring | order | between";
		constexpr std::size_t WIDTH = 200;  // a console line's characters, at most

		std::atomic<std::uint32_t> mainThread{ 0 };

		// The command of a_commands that answers to a_word by its name or its short name, or null.
		Game::Command* Find(std::span<Game::Command> a_commands, std::string_view a_word)
		{
			const auto same = [&](const char* a_name) { return a_name && Text::SameWord(a_name, a_word); };
			for (auto& command : a_commands) {
				if (same(command.functionName) || same(command.shortName)) {
					return &command;
				}
			}
			return nullptr;
		}

		void Print(std::string_view a_reply)
		{
			Plugin::Game::Info(std::format("{}: {}", COMMAND, a_reply));
			for (const auto& line : Text::ConsoleLines(a_reply, WIDTH)) {
				Game::PrintLine(line);
			}
		}

		void Run(std::string_view a_line)
		{
			// Run from the console's queue on the main thread (game/Console.h); anything else (a script's own call) is refused,
			// since Trace::Command patches the game's code.
			if (GetCurrentThreadId() != mainThread.load()) {
				Print("error: only from the console, on the game's main thread");
				return;
			}
			Print(Trace::Command(Text::ArgsOf(a_line)));
		}
	}

	std::string Install(std::uint32_t a_mainThread)
	{
		mainThread = a_mainThread;
		const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
		const auto commands = Game::ConsoleCommands();
		if (const auto table = reinterpret_cast<std::uintptr_t>(commands.data()) - image; table != Game::TABLE_RVA) {
			return std::format("the Address Library puts the console's commands at +{:X}, not {}'s +{:X}: no command", table, Trace::Game::VERSION, Game::TABLE_RVA);
		}
		for (const auto& spare : Game::SPARES) {
			const auto entry = Find(commands, spare.name);
			if (!entry) {
				continue;
			}
			if (reinterpret_cast<std::uintptr_t>(entry->executeFunction) != image + spare.execute || reinterpret_cast<std::uintptr_t>(entry->compileFunction) != Game::Compile()) {
				continue;  // another plugin's command already, or not the game's: left alone
			}
			const bool shortFree = !Find(Game::ScriptCommands(), SHORT) && !Find(commands, SHORT);
			auto       ours = *entry;
			ours.functionName = COMMAND;
			ours.shortName = shortFree ? SHORT : "";
			ours.helpString = HELP;
			ours.referenceFunction = false;
			Game::NoParameters(ours);
			ours.executeFunction = &Game::Execute<Run>;
			if (!Game::Write(*entry, ours)) {
				return std::format("{} could not be written: no command", spare.name);
			}
			return std::format("the console command {}{} takes {}'s place (unused: +{:X} does nothing)", COMMAND,
				shortFree ? std::format(" (or {})", SHORT) : std::format(" (not {}: another command has that name)", SHORT), spare.name, spare.execute);
		}
		return "neither GameComment nor BetaComment is the game's own any more (another plugin's commands?): no command";
	}
}
