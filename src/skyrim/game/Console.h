#pragma once

#include <array>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include <Windows.h>
#undef ERROR
#undef GetObject

// The console command's Skyrim Special Edition part, for src/plugin/Console.cpp (the only file that includes it).
//
// How the game runs a console line (1.7.104, read in its own code):
// - The console's commands are a table of 449 SCRIPT_FUNCTIONs of 0x50 bytes at +208D130 (ID 365650); the script
//   functions are 737 more at +207EA90 (ID 361120).
// - Each frame Main::Update +658870 (ID 36564) calls +90A2D0 (ID 442673) on the main thread, which runs the lines the
//   console has queued, each on a Script whose text (Script+0x38) is the line. +9928F0 (ID 52952) runs lines too, so ours
//   still checks its thread.
// - The compile step +34A4E0 (ID 21965) calls a command's compile function (+347AC0, ID 21956, shared by most) only when
//   the command's parameter list is not null. So for a command with none the rest of the line is never looked at and never
//   an error, and the command gets the whole line, as typed, in a_script->text when it runs.
// - GameComment (+3755C0, ID 22946) and BetaComment (+3755B0, ID 22945) do nothing: each is `mov al,1; ret`, a
//   developer's note the release game dropped. Ours takes one's entry, checked first to still be the game's own.
// - The word that starts a line is looked up by +34BE50 (ID 21973): the script keywords (+207E590), then the script
//   functions, then the console's table, each entry by its name (+0x0) or its short name (+0x8), case-insensitively; the
//   first match wins. So `bm`, the short name, works only while no command before ours has that name or short name:
//   Install checks both tables and leaves the short name off when one does.
namespace Plugin::Console::Game
{
	using Command = RE::SCRIPT_FUNCTION;
	static_assert(sizeof(Command) == 0x50);

	constexpr std::uint32_t TABLE_RVA = 0x208D130;  // ID 365650

	struct Spare
	{
		std::string_view name;
		std::uint32_t    execute;  // its execute function's RVA: `mov al,1; ret`
	};
	constexpr std::array SPARES{ Spare{ "GameComment", 0x3755C0 }, Spare{ "BetaComment", 0x3755B0 } };

	// The commands a script may use, looked up first, and the console's own: the counts 1.7.104 looks through (CommonLib's
	// are an older version's).
	inline std::span<Command> ScriptCommands() { return { Command::GetFirstScriptCommand(), 0x2E1 }; }
	inline std::span<Command> ConsoleCommands() { return { Command::GetFirstConsoleCommand(), 0x1C1 }; }

	// The compile function the spares share with most commands.
	inline std::uintptr_t Compile() { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)) + 0x347AC0; }  // ID 21956

	inline void NoParameters(Command& a_command)
	{
		a_command.numParams = 0;
		a_command.params = nullptr;
	}

	inline bool Write(Command& a_at, const Command& a_command)
	{
		DWORD was = 0;
		if (!VirtualProtect(&a_at, sizeof(a_at), PAGE_READWRITE, &was)) {
			return false;
		}
		std::memcpy(static_cast<void*>(&a_at), &a_command, sizeof(a_command));
		VirtualProtect(&a_at, sizeof(a_at), was, &was);
		return true;
	}

	// One line in the console's window, when there is one.
	inline void PrintLine(const std::string& a_line)
	{
		if (const auto console = RE::ConsoleLog::GetSingleton()) {
			console->Print("%s", a_line.c_str());
		}
	}

	// The command's execute function, as the game calls it: a_run is given the line as typed.
	template <void (*a_run)(std::string_view)>
	bool Execute(const RE::SCRIPT_PARAMETER*, Command::ScriptData*, RE::TESObjectREFR*, RE::TESObjectREFR*, RE::Script* a_script, RE::ScriptLocals*, double&, std::uint32_t&)
	{
		a_run(a_script && a_script->text ? a_script->text : "");
		return true;
	}
}
