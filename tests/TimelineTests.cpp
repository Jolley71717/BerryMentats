// The timeline file (Timeline.h): well-formed JSON whatever the rows hold, and slices that nest.

#include "Test.h"

#include "trace/Timeline.h"

#include <string>
#include <vector>

namespace
{
	using Trace::Row;
	using Trace::Timeline::Look;

	constexpr std::uint16_t WRAP = 0, PLAIN = 1, MARK = 2, OTHER = 3;

	// A JSON reader that only says whether the text is one whole value.
	struct Json
	{
		std::string_view text;
		std::size_t      at = 0;

		void Space()
		{
			while (at < text.size() && (text[at] == ' ' || text[at] == '\n')) {
				++at;
			}
		}
		bool Take(char a_c)
		{
			Space();
			if (at < text.size() && text[at] == a_c) {
				++at;
				return true;
			}
			return false;
		}
		bool String()
		{
			if (!Take('"')) {
				return false;
			}
			while (at < text.size() && text[at] != '"') {
				if (static_cast<unsigned char>(text[at]) < 0x20) {
					return false;
				}
				if (text[at] == '\\') {
					++at;
					if (at >= text.size() || std::string_view{ "\"\\u" }.find(text[at]) == std::string_view::npos) {
						return false;
					}
				}
				++at;
			}
			return Take('"');
		}
		bool Value()
		{
			Space();
			if (at >= text.size()) {
				return false;
			}
			const bool object = text[at] == '{';
			if (object || text[at] == '[') {
				const char close = object ? '}' : ']';
				++at;
				if (Take(close)) {
					return true;
				}
				do {
					if (object && !(String() && Take(':'))) {
						return false;
					}
					if (!Value()) {
						return false;
					}
				} while (Take(','));
				return Take(close);
			}
			if (text[at] == '"') {
				return String();
			}
			for (const std::string_view word : { "true", "false" }) {
				if (text.substr(at).starts_with(word)) {
					at += word.size();
					return true;
				}
			}
			const auto begin = at;
			while (at < text.size() && ((text[at] >= '0' && text[at] <= '9') || text[at] == '.')) {
				++at;
			}
			return at > begin;
		}
		bool Whole()
		{
			const bool value = Value();
			Space();
			return value && at == text.size();
		}
	};

	Trace::Timeline::Built Build(const std::vector<Row>& a_rows, Trace::Evidence a_evidence = {})
	{
		return Trace::Timeline::Build({ .rows = a_rows,
			.evidence = a_evidence,
			.ticksPerMicrosecond = 10.0,
			.mainThread = 100,
			.game = "A Game",
			.version = "1.0",
			.name = [](const Row& a_row) { return a_row.probe == OTHER ? std::string{ "odd \"\\\n\xFF name" } : std::format("p{}", a_row.probe); },
			.look = [](std::size_t a_probe) { return a_probe == WRAP ? Look::kPaired : a_probe == MARK ? Look::kMark : Look::kCall; },
			.caller = [](std::uint64_t a_caller) { return std::format("+{:X}", a_caller); } });
	}

	std::string File(const Trace::Timeline::Built& a_built)
	{
		std::string out;
		for (const auto& line : a_built.lines) {
			out += line + "\n";
		}
		CHECK(out.size() == a_built.bytes);
		CHECK(Json{ out }.Whole());
		return out;
	}

	bool Has(const std::string& a_file, std::string_view a_text) { return a_file.find(a_text) != std::string::npos; }

	Row At(std::uint64_t a_time, std::uint16_t a_probe, std::uint32_t a_extra, std::uint32_t a_thread = 100, std::uint32_t a_frame = 1, std::uint64_t a_caller = 0)
	{
		return { .frame = a_frame, .thread = a_thread, .tag = 0x14, .extra = a_extra, .probe = a_probe, .main = a_thread == 100, .time = a_time, .caller = a_caller };
	}
}

TEST("Timeline: pairs are slices, calls moments, marks stand across the height, in microseconds since the first row")
{
	const auto built = Build({ At(1000, WRAP, 0, 100, 1, 0x10), At(1015, PLAIN, 7, 100, 1, 0x20), At(1020, MARK, 0, 204), At(1100, WRAP, 1), At(1200, PLAIN, 0, 204, 2, 0x20) });
	const auto file = File(built);
	CHECK(built.slices == 1 && built.marks == 1 && built.threads == 2 && built.frames == 2 && built.noEnd == 0 && built.noBegin == 0);
	CHECK(Has(file, R"({"name":"p0","ph":"X","ts":0.0,"dur":10.0,"pid":1,"tid":100,"args":{"frame":1,"tag":"00000014","extra":0,"caller":"+10"}})"));
	CHECK(Has(file, R"({"name":"p1","ph":"i","s":"t","ts":1.5,"pid":1,"tid":100,"args":{"frame":1,"tag":"00000014","extra":7,"caller":"+20"}})"));
	CHECK(Has(file, R"({"name":"p2","cat":"mark","ph":"i","s":"g","ts":2.0,"pid":1,"tid":204)"));
	CHECK(Has(file, R"("tid":100,"args":{"name":"main"})") && Has(file, R"("tid":204,"args":{"name":"thread 204"})"));
	CHECK(Has(file, R"({"name":"frame 1","ph":"X","ts":0.0,"dur":20.0)") && Has(file, R"({"name":"frame 2","ph":"X","ts":20.0,"dur":0.0)"));
	CHECK(Has(file, R"("dropped":0,"lost":0,"whole":true)") && !Has(file, "rows missing"));
}

TEST("Timeline: a begin with no end and an end with no begin are moments, and the slices around them still nest")
{
	// Thread 100: an end cut off by the ring's start; then a wrap around a timed call that never returned.
	const auto built = Build({ At(1000, WRAP, 1), At(1010, WRAP, 0, 100, 1, 1), At(1020, PLAIN, 0, 100, 1, 1), At(1030, PLAIN, 0, 100, 1, 1), At(1040, PLAIN, 1), At(1050, WRAP, 1),
		At(1060, WRAP, 0, 100, 1, 1), At(1070, WRAP, 1, 204) });
	const auto file = File(built);
	CHECK(built.slices == 2);
	CHECK(built.noEnd == 2);    // the outer PLAIN, and the WRAP still running
	CHECK(built.noBegin == 2);  // the first row, and the other thread's end
	CHECK(Has(file, R"("name":"p0","ph":"X","ts":1.0,"dur":4.0)") && Has(file, R"("name":"p1","ph":"X","ts":3.0,"dur":1.0)"));
	CHECK(Has(file, R"("return":"not in the rows")") && Has(file, R"("begin":"not in the rows")"));
}

TEST("Timeline: an entry probe whose argument is 1 is no return, and a thread's late row starts no new frame")
{
	const auto built = Build({ At(1000, PLAIN, 0, 100, 5, 1), At(1010, PLAIN, 1, 100, 6, 1), At(1005, PLAIN, 1, 204, 5, 1), At(1020, PLAIN, 0, 100, 6, 1) });
	File(built);
	CHECK(built.slices == 0 && built.noEnd == 0 && built.noBegin == 0);
	CHECK(built.frames == 2);
}

TEST("Timeline: names are escaped, missing rows are said, and no rows is still a whole file")
{
	const auto file = File(Build({ At(1000, OTHER, 0, 100, 1, 1) }, { .dropped = 3, .lost = 2 }));
	CHECK(Has(file, R"(odd \"\\\u000a\ufffd name)"));
	CHECK(Has(file, R"("dropped":3,"lost":2,"whole":false)") && Has(file, "rows missing: dropped=3 lost=2"));
	File(Build({}));
}

TEST("Timeline: a full ring's file is whole, in few lines, and under 50 MB")
{
	std::vector<Row> rows;
	rows.reserve(Trace::RING_SIZE);
	for (std::size_t i = 0; i < Trace::RING_SIZE; ++i) {
		rows.push_back(At(1000 + i * 3, static_cast<std::uint16_t>(i % 2 ? WRAP : PLAIN), static_cast<std::uint32_t>((i / 2) % 2), 100, static_cast<std::uint32_t>(i / 4000), 0x123456));
	}
	const auto built = Build(rows);
	File(built);
	CHECK(built.slices == Trace::RING_SIZE / 4);
	CHECK(built.lines.size() < 2000);
	CHECK(built.bytes < 50'000'000);
	Test::Print("  a full ring: %.1f MB in %zu lines\n", static_cast<double>(built.bytes) / 1e6, built.lines.size());
}
