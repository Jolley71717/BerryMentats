// The callers piece (src/trace/Callers.h): the ring's return addresses grouped by module and call site, the function a
// call is in, and the reply.

#include "Test.h"

#include "trace/Callers.h"

namespace
{
	using namespace Trace;

	constexpr std::uint64_t GAME = 0x140000000, MOD = 0x180000000, STUBS = 0x150000000;

	Row From(std::uint64_t a_caller, bool a_main = true, std::size_t a_probe = 0)
	{
		return { .thread = a_main ? 1u : 2u, .probe = static_cast<std::uint16_t>(a_probe), .main = a_main, .caller = a_caller };
	}

	ModuleMap Map()
	{
		ModuleMap map;
		map.Add(GAME, 0x1000000, "Game.exe", true);
		map.Add(MOD, 0x10000, "SomeMod.dll", false);
		return map;
	}

	std::string Reply(std::span<const Row> a_rows, std::size_t a_probe, const Evidence& a_evidence = {})
	{
		const auto                         map = std::make_unique<ModuleMap>(Map());
		const std::array<std::size_t, 1>   probes{ a_probe };
		const Callers::Places              places{ .modules = map.get(),
						 .functionOf = [](std::uint32_t a_rva) -> std::optional<Callers::Function> {
                if (a_rva >= 0x100 && a_rva < 0x200) {
                    return Callers::Function{ .rva = 0x100, .name = "Actor::Example" };
                }
                return a_rva < 0x800 ? std::optional{ Callers::Function{ .rva = 0x200 } } : std::nullopt;
            },
						 .stubs = STUBS,
						 .stubsSize = 0x1000 };
		Callers::Summary summary{ .probes = Callers::Group(a_rows, probes, places), .evidence = a_evidence };
		summary.probes[0].name = "P";
		return Callers::Describe(summary);
	}

	std::size_t FirstOf(Probes::Kind a_kind)
	{
		return static_cast<std::size_t>(std::ranges::find(Probes::PROBES, a_kind, &Probes::Probe::kind) - Probes::PROBES.begin());
	}
}

TEST("Callers: calls are grouped by module and call site, most first, with the game's functions named")
{
	std::vector<Row> rows{ From(MOD + 0x1A2B, false), From(GAME + 0x300), From(0), From(GAME + 0x150, true, 1) };
	for (int i = 0; i < 6; ++i) {
		rows.push_back(From(GAME + 0x150, i != 0));
	}
	CHECK(Reply(rows, 0) ==
		  "callers probes=1 dropped=0 lost=0; P calls=8 callers=3; P from the game: 7 (87.5%) main=6 other=1; "
		  "- +150 in Actor::Example (+100): 6 (75.0%) main=5 other=1; - +300 in +200: 1 (12.5%) main=1 other=0; "
		  "P from SomeMod.dll: 1 (12.5%) main=0 other=1; - SomeMod.dll+1A2B: 1 (12.5%) main=0 other=1");
	CHECK(Reply(rows, 0, { .dropped = 2, .lost = 1 }).find("dropped=2 lost=1; the ring is missing rows") != std::string::npos);
	CHECK(Reply({}, 0).ends_with("; P has no calls in the ring"));
}

TEST("Callers: the function is the call's, not the one after a call that ends it")
{
	const std::vector<Row> rows{ From(GAME + 0x200) };
	CHECK(Reply(rows, 0).find("+200 in Actor::Example (+100)") != std::string::npos);
}

TEST("Callers: code in no module is a trampoline, or the trace's own stub, and no DLL is blamed")
{
	const std::vector<Row> rows{ From(0x777000), From(STUBS + 0x20), From(STUBS + 0x20) };
	const auto             reply = Reply(rows, 0);
	CHECK(reply.find("; P from the trace's own stub: 2 ") != std::string::npos);
	CHECK(reply.find("; P from a trampoline (code in no module): 1 ") != std::string::npos);
	CHECK(reply.find("- ?777000: 1 ") != std::string::npos);
}

TEST("Callers: a module lists its eight busiest call sites and says how many more there are")
{
	std::vector<Row> rows;
	for (std::uint64_t i = 0; i < 11; ++i) {
		rows.push_back(From(MOD + 0x100 + i));
	}
	const auto reply = Reply(rows, 0);
	CHECK(reply.ends_with("; - and 3 more"));
	CHECK(reply.find("callers=11;") != std::string::npos);
}

TEST("Callers: a call probe's caller is said to be always the same, and a mark has none")
{
	const auto call = FirstOf(Probes::Kind::kCall);
	REQUIRE(call < Probes::COUNT);
	CHECK(Reply(std::vector<Row>{ From(GAME + 0x150, true, call), From(GAME + 0x150, false, call) }, call) ==
		  "callers probes=1 dropped=0 lost=0; P is a probe of one call, so its caller is always +150 in Actor::Example (+100): calls=2 main=1 other=1");
	if (const auto mark = FirstOf(Probes::Kind::kMark); mark < Probes::COUNT) {
		CHECK(Reply({}, mark).ends_with("; P is a mark: it has no caller"));
	}
}

TEST("Callers: an address's function is found by .pdata, a chained part's being the function it is a part of")
{
	const std::array<Decode::Function, 3> functions{ { { 0x100, 0x180, 0 }, { 0x180, 0x200, 0 }, { 0x400, 0x440, 0 } } };
	const std::array<Decode::Part, 1>     parts{ { { 0x100, { 0x400, 0x440 } } } };
	const Decode::Image                   image{ .functions = functions, .parts = parts, .partsKnown = true };
	CHECK(!Callers::Enclosing(image, 0xFF));
	CHECK(Callers::Enclosing(image, 0x100) == std::optional<std::uint32_t>{ 0x100 });
	CHECK(Callers::Enclosing(image, 0x17F) == std::optional<std::uint32_t>{ 0x100 });
	CHECK(Callers::Enclosing(image, 0x180) == std::optional<std::uint32_t>{ 0x180 });
	CHECK(!Callers::Enclosing(image, 0x200));  // a leaf function, or padding
	CHECK(Callers::Enclosing(image, 0x420) == std::optional<std::uint32_t>{ 0x100 });
	CHECK(!Callers::Enclosing(image, 0x440));
}
