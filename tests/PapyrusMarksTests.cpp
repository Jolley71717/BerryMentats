// A script's own marks (PapyrusMarks.h): what is kept of a text no one vouches for, and the table of names.

#include "Test.h"

#include "trace/PapyrusMarks.h"

#include <array>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace
{
	namespace Marks = Trace::PapyrusMarks;

	std::string Parsed(std::string_view a_raw)
	{
		const auto text = Marks::Parse(a_raw);
		return text ? std::string{ text->View() } : std::string{ "(none)" };
	}
}

TEST("PapyrusMarks: only a text with the prefix and a name is a mark, in any case")
{
	CHECK(Parsed("BM: my quest starts") == "my quest starts");
	CHECK(Parsed("bm:x") == "x");
	CHECK(Parsed("BM:   padded  ") == "padded");
	CHECK(Parsed("BM:") == "(none)");
	CHECK(Parsed("BM:   ") == "(none)");
	CHECK(Parsed("BM my quest") == "(none)");
	CHECK(Parsed(" BM: late") == "(none)");
	CHECK(Parsed("B") == "(none)");
	CHECK(Parsed("") == "(none)");
}

TEST("PapyrusMarks: a script's text is cut on a whole character, its control characters dropped, what isn't UTF-8 replaced")
{
	CHECK(Parsed("BM: a\r\nb\tc\x1B[2J\x7F") == "abc[2J");
	CHECK(Parsed("BM: a\xC2\x9B" "b") == "ab");              // a C1 control
	CHECK(Parsed("BM: caf\xC3\xA9") == "caf\xC3\xA9");
	CHECK(Parsed("BM: a\xFF\xC3") == "a??");                  // no character, and one cut short
	CHECK(Parsed("BM: \xC0\xAF\xED\xA0\x80") == "?????");     // overlong, a surrogate
	CHECK(Parsed("BM: " + std::string(200, 'x')) == std::string(Marks::KEPT, 'x'));
	CHECK(Parsed("BM: " + std::string(Marks::KEPT - 1, 'x') + "\xC3\xA9") == std::string(Marks::KEPT - 1, 'x'));
	CHECK(Marks::Csv("BM: a,\"b\"") == "BM: a;'b'");
}

TEST("PapyrusMarks: a name keeps its number, and a full table says so without losing the names it has")
{
	const auto table = std::make_unique<Marks::Table>();
	const auto one = table->Number(*Marks::Parse("BM: one"));
	const auto two = table->Number(*Marks::Parse("BM: two"));
	CHECK(one != 0 && two != 0 && one != two);
	CHECK(table->Number(*Marks::Parse("bm:one ")) == one);
	CHECK(Marks::Shown(*table, one) == "BM: one");
	CHECK(table->At(0).empty() && table->At(Marks::NAMES + 1).empty());
	for (std::size_t i = 2; i < Marks::NAMES; ++i) {
		CHECK(table->Number(*Marks::Parse(std::format("BM: step {}", i))) != 0);
	}
	CHECK(table->Number(*Marks::Parse("BM: one too many")) == 0);
	CHECK(table->Number(*Marks::Parse("BM: two")) == two);
	CHECK(table->At(two) == "two");
	CHECK(Marks::Shown(*table, 0).find("no room") != std::string::npos);
}

TEST("PapyrusMarks: threads bringing the same names at once agree on their numbers")
{
	constexpr std::size_t THREADS = 4, TEXTS = 200;
	const auto            table = std::make_unique<Marks::Table>();
	std::array<std::array<std::uint32_t, TEXTS>, THREADS> numbers{};
	std::vector<std::thread>                              threads;
	for (std::size_t t = 0; t < THREADS; ++t) {
		threads.emplace_back([&, t] {
			for (std::size_t i = 0; i < TEXTS; ++i) {
				numbers[t][i] = table->Number(*Marks::Parse(std::format("BM: name {}", i)));
			}
		});
	}
	for (auto& thread : threads) {
		thread.join();
	}
	for (std::size_t i = 0; i < TEXTS; ++i) {
		CHECK(table->At(numbers[0][i]) == std::format("name {}", i));
		for (std::size_t t = 1; t < THREADS; ++t) {
			CHECK(numbers[t][i] == numbers[0][i]);
		}
	}
}

TEST("PapyrusMarks: the dump counts the marks by name, and a table without the probe has no such rows")
{
	const auto table = std::make_unique<Marks::Table>();
	const auto number = table->Number(*Marks::Parse("BM: go"));
	const std::vector<Trace::Row> rows{ { .tag = number, .probe = static_cast<std::uint16_t>(Marks::PROBE) }, { .tag = number, .probe = static_cast<std::uint16_t>(Marks::PROBE) } };
	const auto                    lines = Marks::Lines(*table, rows);
	if constexpr (Marks::PROBE < Trace::Probes::COUNT) {
		REQUIRE(lines.size() == 1);
		CHECK(lines[0] == "EngineTrace: papyrus_mark rows=2 BM: go");
	} else {
		CHECK(lines.empty());  // that number is the first picked probe's
		CHECK(!Marks::Is(Trace::Probes::COUNT));
	}
}
