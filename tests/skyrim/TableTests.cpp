// The Skyrim build's own tests: what its probe table tags calls with, and, with BM_GAME_EXE naming SkyrimSE.exe, the places
// the plugin patches or reads besides the probes: the frame call and the console commands it takes over.

#include "GameExe.h"
#include "Test.h"

#include "trace/FormNames.h"
#include "trace/PapyrusMarks.h"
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

	// The text at a_rva, 64 bytes of it at most.
	std::string TextAt(const GameExe::Loaded& a_exe, std::uint64_t a_rva)
	{
		std::string out;
		while (out.size() < 64 && a_rva + out.size() < a_exe.image.size() && a_exe.image[a_rva + out.size()] != 0) {
			out += static_cast<char>(a_exe.image[a_rva + out.size()]);
		}
		return out;
	}

	// What the 7-byte lea at a_rva points to, as an RVA. a_opcode has the register it goes in.
	std::optional<std::uint32_t> Pointed(const GameExe::Loaded& a_exe, std::uint32_t a_rva, std::array<std::uint8_t, 3> a_opcode)
	{
		if (GameExe::At<std::array<std::uint8_t, 3>>(a_exe.image, a_rva) != a_opcode) {
			return std::nullopt;
		}
		return a_rva + 7 + GameExe::At<std::uint32_t>(a_exe.image, a_rva + 3);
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

TEST("Skyrim: a script's mark is in the table, ordered, for no actor, and only its text says what it is")
{
	auto i = Trace::Probes::Find("papyrus_mark");
	REQUIRE(i < Trace::Probes::COUNT);
	CHECK(Trace::PapyrusMarks::Is(i));
	CHECK(PROBES[i].kind == Trace::Probes::Kind::kEntry);
	CHECK(PROBES[i].ordered);
	CHECK(!PROBES[i].actor);
	CHECK(PROBES[i].tag.from == Trace::Probes::From::kNone);
	CHECK(!Trace::FormNames::TagIsForm(i));
}

TEST("Skyrim: on the game's own exe (BM_GAME_EXE), papyrus_mark is on the function Papyrus knows as Debug.Trace, before it asks whether the log is on")
{
	const auto exe = GameExe::Load();
	if (!exe) {
		Test::Print("  skipped: BM_GAME_EXE does not name the game's exe\n");
		return;
	}
	auto i = Trace::Probes::Find("papyrus_mark");
	REQUIRE(i < Trace::Probes::COUNT);
	const auto& probe = PROBES[i];
	// +A1FBF0 makes the native: its class and name, then the function it calls (kept at +0x50).
	const auto script = Pointed(*exe, 0xA20F8F, { 0x4C, 0x8D, 0x05 }), name = Pointed(*exe, 0xA20F96, { 0x48, 0x8D, 0x15 });
	REQUIRE(script && name);
	CHECK(TextAt(*exe, *script) == "Debug");
	CHECK(TextAt(*exe, *name) == "Trace");
	CHECK(Pointed(*exe, 0xA20FA8, { 0x48, 0x8D, 0x05 }) == probe.rva);
	// cmp byte [bEnableTrace's value],0 comes after the bytes the probe moves.
	const auto test = probe.rva + 0xD;
	CHECK((GameExe::At<std::array<std::uint8_t, 2>>(exe->image, test) == std::array<std::uint8_t, 2>{ 0x80, 0x3D }));
	const auto value = test + 7 + GameExe::At<std::uint32_t>(exe->image, test + 2);
	CHECK(GameExe::At<std::uint8_t>(exe->image, value) == 0);  // off by default
	CHECK(TextAt(*exe, GameExe::At<std::uint64_t>(exe->image, value + 8) - BASE) == "bEnableTrace:Papyrus");
}

TEST("Skyrim: on the game's own exe (BM_GAME_EXE), the record types' table is in the order of their numbers")
{
	const auto exe = GameExe::Load();
	if (!exe) {
		Test::Print("  skipped: BM_GAME_EXE does not name the game's exe\n");
		return;
	}
	// What Describe takes a form's kind from: +2078210 (ID 359120), 138 of { number, name, code }.
	constexpr std::uint32_t TABLE = 0x2078210, SIZE = 0x18, COUNT = 138;
	const auto              kind = [&](std::uint32_t a_type) { return TextAt(*exe, GameExe::At<std::uint64_t>(exe->image, TABLE + a_type * SIZE + 8) - BASE); };
	for (std::uint32_t i = 0; i < COUNT; ++i) {
		CHECK(GameExe::At<std::uint32_t>(exe->image, TABLE + i * SIZE) == i);
		CHECK(kind(i).size() == 4);
	}
	CHECK(kind(43) == "NPC_");
	CHECK(kind(61) == "REFR");
	CHECK(kind(62) == "ACHR");
}
