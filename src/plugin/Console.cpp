#include "plugin/Console.h"

#include "plugin/Text.h"
#include "trace/Trace.h"

#include <Windows.h>

#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <string_view>

// wingdi.h defines ERROR, which collides with REX::ERROR.
#undef ERROR

// How the game runs a console line (1.11.240, read in its own code):
// - The console's commands are a table of 523 SCRIPT_FUNCTIONs of 0x50 bytes at +2EFA130 (ID 901511, CommonLibF4's
//   ConsoleFunctions).
// - Console_ExecuteCommand +1036250 (ID 2248537) only queues the line. Each frame Main::OnIdle +C339D0 (ID 2228917) calls
//   Console_RunQueuedCommands +1036880 (ID 2248538) on the main thread, which runs each queued line with
//   Script::CompileAndRun +5B2690 (ID 2204287) on a Script of the queue's own whose text (Script+0x38) is the line.
// - A command's compile function, the shared SCRIPT_FUNCTION::CompileFunction +5B6480 (ID 2204343), reads as many words
//   after the name as the command has parameters, and with none reads none: the rest of the line is never looked at and
//   never an error. So a command with no parameters gets the whole line, as typed, in a_script->text when it runs.
// - GameComment (+5F0170) and BetaComment (+5F0160) do nothing: each is `mov al,1; ret` (B0 01 C3), a developer's note
//   the release game dropped. Ours takes one's entry, checked first to still be the game's own.
// - The word that starts a line is looked up by +5BBE00 (ID 2204359): the script keywords (+2EE9BF0: Begin, End and the
//   like), then ScriptFunctions (+2EEA120), then the console's table, each entry by its name (+0x0) or its short name
//   (+0x8), case-insensitively; the first match wins. So `bm`, the short name, works only while no command before ours
//   has that name or short name: Install checks both tables and leaves the short name off when one does.
namespace Plugin::Console
{
	namespace
	{
		constexpr auto        COMMAND = "enginetrace";
		constexpr auto        SHORT = "bm";
		constexpr auto        HELP = "Counts and orders the engine's calls: enginetrace (or bm) [status] | on [probe,...|all] | off | dump | clear | list | only | ring | order | between";
		constexpr std::size_t WIDTH = 200;  // a console line's characters, at most

		constexpr std::uintptr_t TABLE_RVA = 0x2EFA130;  // ID 901511

		struct Spare
		{
			std::string_view name;
			std::uintptr_t   execute;  // its execute function's RVA: `mov al,1; ret`
		};
		constexpr std::array SPARES{ Spare{ "GameComment", 0x5F0170 }, Spare{ "BetaComment", 0x5F0160 } };

		std::atomic<std::uint32_t> mainThread{ 0 };

		// Whether a command of the game's, or one another plugin put in, already answers to a_word.
		bool Taken(std::string_view a_word)
		{
			const auto same = [&](const char* a_name) { return a_name && Text::SameWord(a_name, a_word); };
			for (const auto& command : RE::SCRIPT_FUNCTION::GetScriptFunctions()) {
				if (same(command.functionName) || same(command.shortName)) {
					return true;
				}
			}
			for (const auto& command : RE::SCRIPT_FUNCTION::GetConsoleFunctions()) {
				if (same(command.functionName) || same(command.shortName)) {
					return true;
				}
			}
			return false;
		}

		void Print(std::string_view a_reply)
		{
			REX::INFO("{}: {}", COMMAND, a_reply);
			const auto console = RE::ConsoleLog::GetSingleton();
			if (!console) {
				return;
			}
			for (const auto& line : Text::ConsoleLines(a_reply, WIDTH)) {
				console->Log("{}", line);
			}
		}

		bool Execute(const RE::SCRIPT_PARAMETER*, const char*, RE::TESObjectREFR*, RE::TESObjectREFR*, RE::Script* a_script, RE::ScriptLocals*, float&, std::uint32_t&)
		{
			// Run from the console's queue on the main thread (above); anything else (a script's own call) is refused,
			// since Trace::Command patches the game's code.
			if (GetCurrentThreadId() != mainThread.load()) {
				Print("error: only from the console, on the game's main thread");
				return true;
			}
			const std::string_view line = a_script && a_script->text ? a_script->text : "";
			Print(Trace::Command(Text::ArgsOf(line)));
			return true;
		}
	}

	std::string Install(std::uint32_t a_mainThread)
	{
		mainThread = a_mainThread;
		const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
		if (RE::ID::SCRIPT_FUNCTION::ConsoleFunctions.offset() != TABLE_RVA) {
			return std::format("the Address Library puts the console's commands at +{:X}, not 1.11.240's +{:X}: no command",
				RE::ID::SCRIPT_FUNCTION::ConsoleFunctions.offset(), TABLE_RVA);
		}
		const auto compile = REL::Relocation<RE::SCRIPT_FUNCTION::CompileFunction_t*>{ RE::ID::SCRIPT_FUNCTION::CompileFunction }.get();
		for (const auto& spare : SPARES) {
			const auto entry = RE::SCRIPT_FUNCTION::LocateConsoleCommand(spare.name);
			if (!entry) {
				continue;
			}
			if (reinterpret_cast<std::uintptr_t>(entry->executeFunction) != image + spare.execute || entry->compileFunction != compile) {
				continue;  // another plugin's command already, or not the game's: left alone
			}
			const bool shortFree = !Taken(SHORT);
			auto       ours = *entry;
			ours.functionName = COMMAND;
			ours.shortName = shortFree ? SHORT : "";
			ours.helpString = HELP;
			ours.referenceFunction = false;
			ours.paramCount = 0;
			ours.parameters = nullptr;
			ours.executeFunction = &Execute;
			if (!REL::WriteSafe(reinterpret_cast<std::uintptr_t>(entry), &ours, sizeof(ours))) {
				return std::format("{} could not be written: no command", spare.name);
			}
			return std::format("the console command {}{} takes {}'s place (unused: +{:X} does nothing)", COMMAND,
				shortFree ? std::format(" (or {})", SHORT) : std::format(" (not {}: another command has that name)", SHORT), spare.name, spare.execute);
		}
		return "neither GameComment nor BetaComment is the game's own any more (another plugin's commands?): no command";
	}
}
