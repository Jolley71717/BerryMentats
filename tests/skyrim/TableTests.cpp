// The Skyrim build's own tests: what its probe table tags calls with, and, with BM_GAME_EXE naming SkyrimSE.exe, the places
// the plugin patches or reads besides the probes: the frame call and the console commands it takes over.

#include "GameExe.h"
#include "Test.h"

#include "trace/Probes.h"
#include "trace/Stub.h"

#include <cctype>

namespace
{
	using Trace::Probes::As;
	using Trace::Probes::PROBES;

	constexpr std::uint64_t BASE = 0x140000000;  // the exe's preferred base, which the pointers in the file on disk have

	// What the E8 at a_rva calls, as an RVA.
	std::optional<std::uint32_t> Called(const GameExe::Loaded& a_exe, std::uint32_t a_rva)
	{
		const auto site = GameExe::At<std::array<std::uint8_t, 5>>(a_exe.image, a_rva);
		const auto target = Trace::Stub::CallTarget(site, BASE + a_rva);
		return target ? std::optional{ static_cast<std::uint32_t>(*target - BASE) } : std::nullopt;
	}

	// The string a command's pointer at a_rva names, in lower case: the game compares names in any case.
	std::string NameAt(const GameExe::Loaded& a_exe, std::uint32_t a_rva)
	{
		std::string out;
		const auto  pointer = GameExe::At<std::uint64_t>(a_exe.image, a_rva);
		for (auto at = pointer < BASE ? a_exe.image.size() : pointer - BASE; at < a_exe.image.size() && a_exe.image[at] != 0; ++at) {
			out += static_cast<char>(std::tolower(a_exe.image[at]));
		}
		return out;
	}
}

TEST("Skyrim: the head probes name the npc, never an actor, so the actor filter leaves them alone")
{
	for (const std::string_view name : { "NPC_LoadHead", "NPC_LoadHeadFile", "Head_Build", "Head_PrepareParts", "Head_PreparePart" }) {
		const auto i = Trace::Probes::Find(name);
		REQUIRE(i < Trace::Probes::COUNT);
		CHECK(PROBES[i].tag.as == As::kForm);
		CHECK(!PROBES[i].actor);
		CHECK(PROBES[i].ordered);
	}
}

TEST("Skyrim: on the game's own exe (BM_GAME_EXE), the frame call, the paint step's call and the console's spare commands are where the plugin takes them")
{
	const auto exe = GameExe::Load();
	if (!exe) {
		Test::Print("  skipped: BM_GAME_EXE does not name the game's exe\n");
		return;
	}
	// src/skyrim/Plugin.cpp's FRAME_CALL: Main::Update's call of the function that runs the console's lines.
	CHECK(Called(*exe, 0x659311) == 0x90A2D0u);
	// The chain the head probes follow: +43D490 calls the paint step Head_PreparePart is on.
	CHECK(Called(*exe, 0x43D58E) == PROBES[Trace::Probes::Find("Head_PreparePart")].rva);

	// src/skyrim/game/Console.h: the two tables, and the spares in the second.
	constexpr std::uint32_t SIZE = 0x50, SCRIPT = 0x207EA90, SCRIPT_COUNT = 0x2E1, CONSOLE = 0x208D130, CONSOLE_COUNT = 0x1C1;
	std::size_t             spares = 0;
	const auto              look = [&](std::uint32_t a_table, std::uint32_t a_count) {
        for (std::uint32_t i = 0; i < a_count; ++i) {
            const auto at = a_table + i * SIZE;
            const auto name = NameAt(*exe, at), shortName = NameAt(*exe, at + 8);
            CHECK(!name.empty());
            for (const std::string_view ours : { "enginetrace", "bm" }) {
                CHECK(name != ours);
                CHECK(shortName != ours);
            }
            const auto execute = name == "gamecomment" ? 0x3755C0u : name == "betacomment" ? 0x3755B0u : 0u;
            if (a_table == CONSOLE && execute != 0) {
                ++spares;
                CHECK(GameExe::At<std::uint64_t>(exe->image, at + 0x30) == BASE + execute);
                CHECK((GameExe::At<std::array<std::uint8_t, 3>>(exe->image, execute) == std::array<std::uint8_t, 3>{ 0xB0, 0x01, 0xC3 }));
                CHECK(GameExe::At<std::uint64_t>(exe->image, at + 0x38) == BASE + 0x347AC0);
            }
        }
	};
	look(SCRIPT, SCRIPT_COUNT);
	look(CONSOLE, CONSOLE_COUNT);
	CHECK(spares == 2);
}
