#include "plugin/Console.h"

#include "game/Console.h"
#include "plugin/Game.h"
#include "plugin/Text.h"
#include "trace/Trace.h"

#include <Windows.h>

#include <atomic>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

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
		bool                       frameCall{ false };  // set once at load: RunQueued runs each frame, so a line can wait for it
		std::mutex                 queueLock;
		std::vector<std::string>   queued;  // lines run on another thread, put off to the next frame on the main thread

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
			// Trace::Command patches the game's code, so it runs only on the main thread. A line run on another thread (a
			// test tool's console line, which Skyrim's job threads can run in the world) waits for the next frame's call
			// (RunQueued) and prints its reply then. With no frame call nothing would run it, so it is refused at once.
			if (GetCurrentThreadId() != mainThread.load()) {
				if (!frameCall) {
					Print("error: only on the game's main thread (no frame call to run it later)");
					return;
				}
				std::scoped_lock lock{ queueLock };
				queued.emplace_back(Text::ArgsOf(a_line));
				return;
			}
			Print(Trace::Command(Text::ArgsOf(a_line)));
		}
	}

	void RunQueued()
	{
		std::vector<std::string> lines;
		{
			std::scoped_lock lock{ queueLock };
			lines.swap(queued);
		}
		for (const auto& line : lines) {
			Print(Trace::Command(line));
		}
	}

	std::string Install(std::uint32_t a_mainThread, bool a_frameCall)
	{
		mainThread = a_mainThread;
		frameCall = a_frameCall;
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
