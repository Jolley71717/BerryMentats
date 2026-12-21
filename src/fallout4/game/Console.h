#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>

// The console command's Fallout 4 part, for src/plugin/Console.cpp (the only file that includes it).
//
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
namespace Plugin::Console::Game
{
	using Command = RE::SCRIPT_FUNCTION;

	constexpr std::uint32_t TABLE_RVA = 0x2EFA130;  // ID 901511

	struct Spare
	{
		std::string_view name;
		std::uint32_t    execute;  // its execute function's RVA: `mov al,1; ret`
	};
	constexpr std::array SPARES{ Spare{ "GameComment", 0x5F0170 }, Spare{ "BetaComment", 0x5F0160 } };

	// The commands a script may use, looked up first, and the console's own.
	inline std::span<Command> ScriptCommands() { return Command::GetScriptFunctions(); }
	inline std::span<Command> ConsoleCommands() { return Command::GetConsoleFunctions(); }

	// The compile function the spares share with most commands.
	inline std::uintptr_t Compile() { return REL::Relocation<std::uintptr_t>{ RE::ID::SCRIPT_FUNCTION::CompileFunction }.address(); }

	inline void NoParameters(Command& a_command)
	{
		a_command.paramCount = 0;
		a_command.parameters = nullptr;
	}

	inline bool Write(Command& a_at, const Command& a_command) { return REL::WriteSafe(reinterpret_cast<std::uintptr_t>(&a_at), &a_command, sizeof(a_command)); }

	// One line in the console's window, when there is one.
	inline void PrintLine(const std::string& a_line)
	{
		if (const auto console = RE::ConsoleLog::GetSingleton()) {
			console->Log("{}", a_line);
		}
	}

	// The command's execute function, as the game calls it: a_run is given the line as typed.
	template <void (*a_run)(std::string_view)>
	bool Execute(const RE::SCRIPT_PARAMETER*, const char*, RE::TESObjectREFR*, RE::TESObjectREFR*, RE::Script* a_script, RE::ScriptLocals*, float&, std::uint32_t&)
	{
		a_run(a_script && a_script->text ? a_script->text : "");
		return true;
	}
}
