// The report (src/trace/Report.h): a recording as JSON and as a page, and one beside an earlier one.

#include "Test.h"

#include "trace/Host.h"

// The report is free of the game but built into the trace core, which only Windows builds: compiled in here, so these tests
// run on every platform.
#include "trace/Report.cpp"

#include <map>
#include <random>

using namespace Trace;

namespace
{
	constexpr std::uint64_t GAME = 0x140000000;
	constexpr std::uint64_t MOD = 0x7FF800000000;
	constexpr std::uint32_t MAIN = 100;
	constexpr std::uint32_t WORKER = 200;

	class FakeHost final : public Host
	{
	public:
		std::map<std::string, std::string, std::less<>> files;
		bool                                            full = false;  // nothing can be written

		std::uintptr_t StubMemory(std::size_t) override { return 0; }
		void           Info(std::string_view) override {}
		void           Warn(std::string_view) override {}
		void           Flush() override {}

		bool WriteRows(std::string_view a_name, std::span<const std::string> a_lines) override
		{
			if (full) {
				return false;
			}
			std::string text;
			for (const auto& line : a_lines) {
				text += line + '\n';
			}
			files[std::string{ a_name }] = text;
			return true;
		}

		std::optional<std::string> ReadRows(std::string_view a_name, std::size_t a_most) override
		{
			const auto at = files.find(a_name);
			return at != files.end() && at->second.size() <= a_most ? std::optional{ at->second } : std::nullopt;
		}
	};

	class FakeCore final : public Core
	{
	public:
		FakeHost  host;
		Recorder  recorder;
		ModuleMap modules;

		explicit FakeCore(std::size_t a_ring = 1024)
		{
			modules.Add(GAME, 0x4000000, "Game.exe", true);
			modules.Add(MOD, 0x10000, "SomeMod.dll", false);
			recorder.MakeRing(a_ring);
			recorder.on = 1;
		}

		// A call of probe a_probe at a_us microseconds, recorded as the plugin does (10 ticks a microsecond).
		void Call(std::size_t a_probe, std::uint32_t a_frame, std::uint32_t a_thread, std::uint64_t a_us, std::uint64_t a_caller = GAME + 0x1A2B, std::uint32_t a_tag = 0x14)
		{
			recorder.Select(a_probe, true);
			recorder.Order(a_probe, true);
			recorder.Record(a_probe, a_frame, a_thread, a_thread == MAIN, a_tag, 0, 1000 + a_us * 10, a_caller);
		}

		std::string Run(std::string_view a_line)
		{
			std::vector<Word> words;
			for (std::size_t at = 0; at < a_line.size();) {
				const auto end = (std::min)(a_line.find(' ', at), a_line.size());
				if (end > at) {
					words.push_back({ a_line.substr(at, end - at), a_line.substr(at) });
				}
				at = end + 1;
			}
			return Report::Command(*this, words);
		}

		Host&            GetHost() override { return host; }
		Recorder&        GetRecorder() override { return recorder; }
		const ModuleMap& Modules() override { return modules; }
		std::uint32_t    Frame() override { return 0; }
		std::uint32_t    MainThread() override { return MAIN; }
		double           TicksPerMicrosecond() override { return 10; }
		std::size_t      Probed() override { return Probes::COUNT + 1; }
		std::string_view NameOf(std::size_t a_probe) override { return a_probe < Probes::COUNT ? Probes::PROBES[a_probe].name : a_probe == Probes::COUNT ? "Picked::One" : ""; }
		std::string      StateOf(std::size_t a_probe) override { return a_probe == refused ? "refused" : recorder.Selected(a_probe) ? "on" : "off"; }
		std::string      WhereOf(std::size_t) override { return "id=1 +10"; }
		std::string      StackedOn(std::size_t) override { return {}; }
		const Decode::Image& GameImage() override { return image; }

		std::optional<std::vector<std::size_t>> ProbeList(std::string_view, bool, std::string&) override { return std::nullopt; }

		std::size_t refused = SIZE_MAX;
		Decode::Image image;
	};

	// A probe called a_calls times over the recording, all of them on the main thread.
	Report::Probe Called(std::string_view a_name, std::uint64_t a_calls)
	{
		return { .name = std::string{ a_name }, .kind = "entry", .where = "id=1 +10", .state = "on", .calls = a_calls, .main = a_calls, .firstFrame = 1, .lastFrame = 100, .threads = 1 };
	}

	// A hundred frames in ten seconds, all of them in the rows.
	Report::Data Recording(std::vector<Report::Probe> a_probes)
	{
		return { .written = "2027-01-02 03:04 UTC", .game = "Some Game", .version = "1.2.3", .filter = "all", .firstFrame = 1, .lastFrame = 100, .rows = 100, .capacity = 1024,
			.rowsFirstFrame = 1, .rowsLastFrame = 100, .rowsUs = 9'900'000, .probes = std::move(a_probes) };
	}

	// Something in every member there is.
	Report::Data Full(const std::string& a_text = "a name")
	{
		const Report::RowLine row{ .seq = 7, .frame = 9, .us = 1234567, .probe = a_text, .thread = 5, .main = true, .tag = { 0xFF000801 }, .extra = 3, .caller = a_text };
		auto                  probe = Called(a_text, 1'234'567);
		probe.kind = probe.where = a_text;
		probe.both = probe.form = probe.moreThreads = true;
		probe.other = 4;
		probe.filtered = 9;
		probe.rows = 50;
		probe.byThread = { { 5, true, 49 }, { 6, false, 1 } };
		probe.callers = 14;
		probe.byCaller = { { a_text, 50 } };
		auto off = Called(a_text + "2", 0);
		off.state = a_text;
		off.firstFrame.reset();
		off.lastFrame.reset();
		auto data = Recording({ probe, off });
		data.written = data.game = data.version = data.filter = a_text;
		data.recording = true;
		data.dropped = 18'446'744'073'709'551'615u;
		data.lost = 2;
		data.last = { row, row };
		data.times = std::vector<Report::Time>{ { .probe = a_text, .calls = 3, .totalUs = 1.5, .ownUs = 0.1, .averageUs = 1e-7, .worstUs = 12345.678, .worstFrame = 8, .neverReturned = 1 } };
		data.flags = std::vector<Report::Flag>{ { .probe = a_text, .what = a_text, .count = 2, .frame = 3, .thread = 4, .caller = a_text }, { .probe = "b", .what = "c" } };
		data.crash = Report::Crash{ .what = a_text, .stack = { a_text, "+10" }, .rows = { row } };
		data.names = std::vector<Report::FormName>{ { .id = { 0xFF000801 }, .name = a_text, .kind = a_text } };
		data.hooks = std::vector<Report::Hook>{ { .where = a_text, .name = a_text, .how = a_text, .by = a_text } };
		data.comparison = Report::Comparison{ .file = a_text, .written = a_text, .game = a_text, .version = a_text, .filter = a_text, .figures = { { a_text, 1.5, std::nullopt } },
			.probes = { { a_text, 2.0, true, { { a_text, 1.0, 2.0 } } }, { "b", std::nullopt, false, {} } }, .onlyNow = { a_text }, .onlyBefore = { a_text, "x" } };
		return data;
	}

	std::string Why(std::string_view a_text)
	{
		std::string error;
		return Report::FromJson(a_text, error) ? std::string{ "read" } : error;
	}

	std::string Replaced(std::string a_text, std::string_view a_from, std::string_view a_to)
	{
		const auto at = a_text.find(a_from);
		REQUIRE(at != std::string::npos);
		return a_text.replace(at, a_from.size(), a_to);
	}

	// Every tag closed in turn, and none but those the page is made of.
	bool WellFormed(std::string_view a_html)
	{
		constexpr std::string_view VOID = " !DOCTYPE meta ";
		constexpr std::string_view KNOWN = " html head title style body h1 h2 p small span dl dt dd div table thead tbody tr th td details summary ";
		std::vector<std::string>   open;
		for (std::size_t at = a_html.find('<'); at != std::string_view::npos; at = a_html.find('<', at + 1)) {
			auto       name = a_html.substr(at + 1, a_html.find_first_of(" >", at) - at - 1);
			const bool closing = name.starts_with('/');
			name.remove_prefix(closing ? 1 : 0);
			const auto word = std::format(" {} ", name);
			if (VOID.contains(word)) {
				continue;
			}
			if (!KNOWN.contains(word)) {
				Test::Print("  an unknown tag: %s\n", word.c_str());
				return false;
			}
			if (!closing) {
				open.emplace_back(name);
			} else if (open.empty() || open.back() != name) {
				Test::Print("  </%s> closes nothing\n", std::string{ name }.c_str());
				return false;
			} else {
				open.pop_back();
			}
		}
		return open.empty();
	}
}

TEST("report: a recording's counts, threads, callers and last rows")
{
	FakeCore core;
	for (std::uint32_t i = 0; i < 10; ++i) {
		core.Call(0, 50 + i, MAIN, i * 1000);
	}
	core.Call(0, 60, WORKER, 10'000, MOD + 0x20);
	core.Call(Probes::COUNT, 49, WORKER, 10'500, 0x99);  // a picked one, from memory of no module; an earlier frame than the rows before it
	core.Call(Probes::COUNT, 60, WORKER, 11'000, 0);     // no caller known
	core.refused = 1;

	const auto data = Report::Gather(core, "now");
	CHECK(data.game == Game::NAME);
	CHECK(data.recording);
	CHECK(data.firstFrame == 49u);
	CHECK(data.lastFrame == 60u);
	CHECK(data.Frames() == 12);
	CHECK(data.rows == 13);
	CHECK(data.capacity == 1024);
	CHECK(data.dropped == 0);
	CHECK(data.rowsUs == 11'000);
	REQUIRE(data.probes.size() == 3);  // one that is off and was never called isn't there
	const auto& first = data.probes[0];
	CHECK(first.name == Probes::PROBES[0].name);
	CHECK(first.calls == 11);
	CHECK(first.main == 10);
	CHECK(first.other == 1);
	CHECK(first.threads == 2);
	REQUIRE(first.byThread.size() == 2);
	CHECK(first.byThread[0] == (Report::ThreadRows{ MAIN, true, 10 }));
	CHECK(first.byThread[1] == (Report::ThreadRows{ WORKER, false, 1 }));
	CHECK(first.callers == 2);
	REQUIRE(first.byCaller.size() == 2);
	CHECK(first.byCaller[0] == (Report::CallerRows{ "+1A2B", 10 }));
	CHECK(first.byCaller[1] == (Report::CallerRows{ "SomeMod.dll+20", 1 }));
	CHECK(data.probes[1].state == "refused");
	CHECK(!data.probes[1].Measured());
	const auto& picked = data.probes[2];
	CHECK(picked.name == "Picked::One");
	CHECK(picked.rows == 2);
	CHECK(picked.callers == 1);
	CHECK(picked.byCaller[0].from == "?99");
	REQUIRE(data.last.size() == 13);
	CHECK(data.last[1].us == 1000);
	CHECK(data.last[10].caller == "SomeMod.dll+20");
	CHECK(data.last[10].tag.value == 0x14);
	CHECK(data.last[12].caller.empty());
}

TEST("report: only the busiest callers are named and only the newest rows listed, and both say how many there were")
{
	FakeCore core;
	for (std::uint32_t caller = 0; caller < 20; ++caller) {
		for (std::uint32_t i = 0; i <= caller * 2; ++i) {
			core.Call(0, i, MAIN, 0, GAME + caller);
		}
	}
	const auto data = Report::Gather(core, "now");
	REQUIRE(data.probes.size() == 1);
	CHECK(data.probes[0].callers == 20);
	REQUIRE(data.probes[0].byCaller.size() == Report::MOST);
	CHECK(data.probes[0].byCaller[0] == (Report::CallerRows{ "+13", 39 }));
	CHECK(data.rows == 400);
	REQUIRE(data.last.size() == Report::LAST_ROWS);
	CHECK(data.last.back().seq == 399);
	CHECK(data.last.front().seq == 100);
}

TEST("report: a ring that went round is said plainly, on the page and in the JSON")
{
	FakeCore core{ 16 };
	for (std::uint32_t i = 0; i < 1016; ++i) {
		core.Call(0, i, MAIN, i * 10'000);
	}
	const auto data = Report::Gather(core, "now");
	CHECK(data.rows == 16);
	CHECK(data.dropped == 1000);
	CHECK(data.probes[0].calls == 1016);
	CHECK(data.PerFrame(1016) == 1.0);
	CHECK(!data.PerSecond(1016));  // the rows held are the last 16 frames of 1016
	const auto page = Report::ToHtml(data);
	CHECK(page.contains("1,000 older rows were written over: the recorder keeps the newest 16 only."));
	CHECK(page.contains("The number of calls is complete all the same."));
	CHECK(page.contains("No calls a second:"));
	CHECK(Report::ToJson(data).contains("\"rowsDropped\": 1000,"));
}

TEST("report: calls a second only where the rows reach over the frames counted")
{
	auto data = Recording({});
	CHECK(data.PerFrame(200) == 2.0);
	REQUIRE(data.PerSecond(200));
	CHECK(std::abs(*data.PerSecond(200) - 20) < 0.001);  // 99 frames in 9.9 s, 2 calls a frame
	data.rowsFirstFrame = 6;
	CHECK(data.PerSecond(200));  // 95 of 100
	data.rowsFirstFrame = 7;
	CHECK(!data.PerSecond(200));
	data.rowsFirstFrame = data.rowsLastFrame;
	CHECK(!data.FramesPerSecond());
	data = Recording({});
	data.rowsUs = 0;
	CHECK(!data.PerSecond(200));
	data.firstFrame.reset();
	CHECK(data.Frames() == 0);
	CHECK(!data.PerFrame(200));
}

TEST("report: the JSON read back is the same recording, whatever the text in it")
{
	for (const std::string text : { "plain", "\"\\/<b>&'", "tab\tline\nbell\a", "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x90\x89", "", "\x7F" }) {
		const auto  data = Full(text);
		std::string error;
		const auto  read = Report::FromJson(Report::ToJson(data), error);
		CHECK(error == "");
		REQUIRE(read);
		CHECK(*read == data);
	}
	const auto  bare = Recording({});
	std::string error;
	CHECK(Report::FromJson(Report::ToJson(bare), error) == bare);
}

TEST("report: the JSON says whose it is, has a line for each probe and row, and is UTF-8 even where a name isn't")
{
	auto data = Recording({ Called("One", 5) });
	data.last = { { .seq = 1, .frame = 2, .us = 3, .probe = "One", .thread = 4, .main = true, .tag = { 0xAB }, .extra = 6, .caller = "caf\xE9.dll+1" } };
	const auto json = Report::ToJson(data);
	CHECK(json.starts_with("{\n\t\"kind\": \"enginetrace-report\",\n\t\"format\": 1,\n"));
	CHECK(json.contains("\n\t\t{\"seq\": 1, \"frame\": 2, \"us\": 3, \"probe\": \"One\", \"thread\": 4, \"main\": true, \"tag\": \"000000AB\", \"extra\": 6, \"caller\": \"caf\xEF\xBF\xBD.dll+1\"}\n"));
	CHECK(!json.contains("comparison"));  // what isn't there isn't written
	CHECK(!json.contains("times"));
	CHECK(Why(json) == "read");
}

TEST("report: a file that is no JSON is refused, with the line")
{
	for (const std::string_view text : { "", " ", "{", "}", "[1,]", "{\"a\":1,}", "{a:1}", "{\"a\" 1}", "{\"a\":1 \"b\":2}", "{\"a\":1,\"a\":2}", "01", "1.", ".5", "+1", "1e", "-", "0x10", "tru",
			 "NaN", "'a'", "\"a", "\"\\x\"", "\"\\u12\"", "\"\\u12G4\"", "\"\\uD800\"", "\"\\uD800\\u0041\"", "\"\\uDC00\"", "\"\t\"", "\"\xFF\"", "\"\xC0\x80\"", "\"\xED\xA0\x80\"", "\"\xE2\x82\"",
			 "\"\\", "{} {}", "[1] // a", "\x01" }) {
		if (const auto why = Why(text); !why.starts_with("line 1: ")) {
			Test::Fail(__FILE__, __LINE__, std::format("{}: {}", text, why));
		}
	}
	CHECK(Why("{\n\"a\": 1,\n}").starts_with("line 3: "));
	CHECK(Why(std::string(100'000, '[')) == "line 1: nested too deep");
	CHECK(Why(std::string(17, '[') + std::string(17, ']')) == "not a report of enginetrace's");
	CHECK(Why(std::string(18, '[') + std::string(18, ']')) == "line 1: nested too deep");
	CHECK(Why("[" + std::string(2 * Report::Parser::MAX_VALUES, '1') + "]") == "not a report of enginetrace's");
	std::string many = "[1";
	for (std::size_t i = 0; i < Report::Parser::MAX_VALUES; ++i) {
		many += ",1";
	}
	CHECK(Why(many + "]") == "line 1: too many values");
	CHECK(Why(std::string(Report::Parser::MAX_SIZE + 1, ' ')) == "larger than 16 MB");
	// JSON, but nothing of ours.
	for (const std::string_view text : { "null", "[]", "{}", "3", "\"kind\"", "{\"kind\": 1}", "{\"kind\": \"another\", \"format\": 1}", " [1.5e-3, -0, true, \"\\u00e9\\uD83D\\uDC09\"] " }) {
		CHECK(Why(text) == "not a report of enginetrace's");
	}
}

TEST("report: a report with something wrong in it is refused by the thing's name")
{
	const auto good = Report::ToJson(Full());
	CHECK(Why(good) == "read");
	CHECK(Why("\xEF\xBB\xBF" + good) == "read");  // saved again by Notepad
	CHECK(Why(Replaced(good, "\"format\": 1", "\"format\": 1, \"later\": [{\"x\": null}]")) == "read");
	CHECK(Why(Replaced(good, "\"format\": 1", "\"format\": 2")) == "a report of format 2, and this plugin reads format 1");
	CHECK(Why(Replaced(good, "\"format\": 1,", "")) == "no format number");
	CHECK(Why(Replaced(good, "\"format\": 1", "\"format\": \"1\"")) == "no format number");
	CHECK(Why(Replaced(good, "\"probes\": [\n\t\t{\"name\"", "\"probes\": [\n\t\t{\"nam\"")) == "no probes[0].name");
	CHECK(Why(Replaced(good, "\"calls\": 1234567", "\"calls\": -1")) == "probes[0].calls is not what it should be");
	CHECK(Why(Replaced(good, "\"calls\": 1234567", "\"calls\": 1.5")) == "probes[0].calls is not what it should be");
	CHECK(Why(Replaced(good, "\"calls\": 1234567", "\"calls\": 18446744073709551616")) == "probes[0].calls is not what it should be");
	CHECK(Why(Replaced(good, "\"calls\": 1234567", "\"calls\": null")) == "probes[0].calls is not what it should be");
	CHECK(Why(Replaced(good, "\"averageUs\": 1e-07", "\"averageUs\": 1e999")) == "times[0].averageUs is not what it should be");
	CHECK(Why(Replaced(good, "\"averageUs\": 1e-07", "\"averageUs\": 0e999999999999")) == "read");
	CHECK(Why(Replaced(good, "\"tag\": \"FF000801\"", "\"tag\": \"FF00080\"")) == "crash.rows[0].tag is not what it should be");
	CHECK(Why(Replaced(good, "\"tag\": \"FF000801\"", "\"tag\": \"FF00080G\"")) == "crash.rows[0].tag is not what it should be");
	CHECK(Why(Replaced(good, "\"recording\": true", "\"recording\": 1")) == "recording is not what it should be");
}

TEST("report: a cut or damaged report never does worse than an error, and what still reads makes a sound page")
{
	const auto good = Report::ToJson(Full());
	for (std::size_t size = 0; size + 2 < good.size(); ++size) {
		if (Why(std::string_view{ good }.substr(0, size)) == "read") {
			Test::Fail(__FILE__, __LINE__, std::format("cut at {} it was read", size));
		}
	}
	std::mt19937 random{ 20261228 };
	int          read = 0;
	for (int round = 0; round < 3000; ++round) {
		auto text = good;
		for (int i = 0; i < 1 + round % 3; ++i) {
			constexpr std::string_view BYTES = "\"\\{}[]:,0919-.eEtfnu <>&/\n\x80\xFF";
			text[random() % text.size()] = BYTES[random() % BYTES.size()];
		}
		std::string error;
		if (const auto data = Report::FromJson(text, error)) {
			++read;
			auto now = Recording({ Called("a name", 5) });
			now.comparison = Report::Compare(now, *data, "x.json");
			CHECK(WellFormed(Report::ToHtml(now)));
			CHECK(WellFormed(Report::ToHtml(*data)));
		} else {
			CHECK(!error.empty());
		}
	}
	CHECK(read > 100);  // a digit or a letter changed is still a report
}

TEST("report: beside an earlier one, the biggest difference comes first, more or less alike")
{
	const auto before = Recording({ Called("Same", 1000), Called("Double", 1000), Called("Fifth", 1000), Called("Gone", 1000), Called("Rare", 1), Called("Old", 50) });
	auto       now = Recording({ Called("Same", 2000), Called("New", 9), Called("Double", 4000), Called("Fifth", 400), Called("Gone", 0), Called("Rare", 19) });
	now.lastFrame = 200;  // twice as long: twice the calls are no difference
	const auto out = Report::Compare(now, before, "C:\\Users\\somebody\\old.json");
	CHECK(out.file == "old.json");
	std::string order;
	for (const auto& probe : out.probes) {
		order += probe.name + " ";
	}
	CHECK(order == "Gone Fifth Double Same Rare ");
	CHECK(!out.probes[0].times);
	CHECK(out.probes[1].times == 0.2);
	CHECK(out.probes[2].times == 2.0);
	CHECK(out.probes[3].times == 1.0);
	CHECK(out.probes[4].few);
	CHECK(!out.probes[3].few);
	CHECK(out.onlyNow == std::vector<std::string>{ "New" });
	CHECK(out.onlyBefore == std::vector<std::string>{ "Old" });
	const auto rate = Report::Find(out.probes[2].figures, "calls a frame");
	REQUIRE(rate);
	CHECK(rate->now == 20.0);
	CHECK(rate->before == 10.0);
	const auto second = Report::Find(out.probes[2].figures, "calls a second");
	REQUIRE(second);
	CHECK(!second->now);  // now's rows reach over half its frames
	CHECK(second->before);
	CHECK(!Report::Find(out.probes[2].figures, "average us"));
}

TEST("report: a function that was off or refused in one recording is not one called 0 times")
{
	auto refused = Called("A", 0);
	refused.state = "refused";
	auto stopped = Called("B", 7);
	stopped.state = "idle";  // recorded, then left out
	const auto out = Report::Compare(Recording({ Called("A", 50), stopped }), Recording({ refused, Called("B", 7) }), "x.json");
	CHECK(out.onlyNow == std::vector<std::string>{ "A" });
	CHECK(out.onlyBefore.empty());
	REQUIRE(out.probes.size() == 1);
	CHECK(out.probes[0].name == "B");
}

TEST("report: a time that grew counts as a difference as the calls do")
{
	auto now = Recording({ Called("Often", 3000), Called("Slow", 1000) });
	auto before = Recording({ Called("Often", 1000), Called("Slow", 1000) });
	now.times = std::vector<Report::Time>{ { .probe = "Slow", .calls = 1000, .averageUs = 50 } };
	before.times = std::vector<Report::Time>{ { .probe = "Slow", .calls = 1000, .averageUs = 10 } };
	const auto out = Report::Compare(now, before, "x.json");
	CHECK(out.probes[0].name == "Slow");
	CHECK(out.probes[1].name == "Often");
	for (const auto& figure : out.probes[0].figures) {
		CHECK(std::ranges::find(Report::COLUMNS, std::string_view{ figure.name }) != Report::COLUMNS.end());  // each has a column on the page
	}
	auto beside = now;
	beside.comparison = out;
	CHECK(Report::ToHtml(beside).contains("50 <small>was 10</small>"));
	now.times.reset();
	CHECK(Report::Compare(now, before, "x.json").probes[0].name == "Often");
}

TEST("report: the page is plain and whole, with no script and nothing from the net, whatever the text in it")
{
	for (const std::string text : { "plain", "</style></td><script>alert(1)</script>", "\" onmouseover=\"x", "' <!-- &lt; ]]>", "javascript:x", "\x01\xFF\xC3" }) {
		const auto page = Report::ToHtml(Full(text));
		CHECK(WellFormed(page));
		CHECK(!page.contains("<script"));
		CHECK(!page.contains("onmouseover=\""));
		for (const std::string_view never : { "src=", "href=", "url(", "@import", "http:", "https:", "<!--" }) {
			CHECK(!page.contains(never));
		}
		CHECK(page.contains("default-src 'none'"));
		CHECK(page.contains("prefers-color-scheme: dark"));
		CHECK(page.contains("width=device-width"));
	}
	const auto page = Report::ToHtml(Full("a&<>\"'b"));
	CHECK(page.contains("a&amp;&lt;&gt;&quot;&#39;b"));
	CHECK(!page.contains("a&<"));
	CHECK(Report::ToHtml(Full("caf\xE9")).contains("caf\xEF\xBF\xBD"));
	CHECK(WellFormed(Report::ToHtml(Recording({}))));
}

TEST("report: the page has the figures of the data")
{
	auto probe = Called("Some_Function", 1234567);
	probe.main = 1234567 - 308642;
	probe.other = 308642;
	probe.rows = 3;
	probe.byThread = { { 77, true, 3 } };
	probe.callers = 1;
	probe.byCaller = { { "SomeMod.dll+20", 3 } };
	probe.form = true;
	auto data = Recording({ probe });
	data.last = { { .seq = 1, .frame = 42, .us = 1234567, .probe = "Some_Function", .thread = 77, .main = true, .tag = { 0x14 }, .extra = 6, .caller = "+1A2B" } };
	data.names = std::vector<Report::FormName>{ { .id = { 0x14 }, .name = "Player", .kind = "NPC" } };
	const auto page = Report::ToHtml(data);
	for (const std::string_view text : { "1,234,567", "12,346", "25.0%", "SomeMod.dll+20", "1,234.567", "00000014</span> Player", "77 <small>main</small>", "about 10 frames a second", ">The last calls<" }) {
		if (!page.contains(text)) {
			Test::Fail(__FILE__, __LINE__, std::string{ text });
		}
	}
	CHECK(!page.contains("written over: "));
	CHECK(!page.contains("How long they took"));  // no section that wasn't given
	CHECK(!page.contains("The crash"));
}

TEST("report: figures are written with the digits that matter")
{
	CHECK(Report::Number(0) == "0");
	CHECK(Report::Number(3) == "3");
	CHECK(Report::Number(12.345) == "12.3");
	CHECK(Report::Number(1234.6) == "1,235");
	CHECK(Report::Number(0.01234) == "0.012");
	CHECK(Report::Number(0.00001) == "under 0.0001");
	CHECK(Report::Number(-2.5) == "-2.5");
	CHECK(Report::Number(1.5e308) == "1.500e+308");
	CHECK(Report::Count(999) == "999");
	CHECK(Report::Count(1000) == "1,000");
	CHECK(Report::ToDouble("-12.5e-1") == -1.25);
	CHECK(Report::ToDouble("9850.75") == 9850.75);
	CHECK(Report::ToDouble("1E+3") == 1000);
}

TEST("report: the command writes the page and the JSON, and compares with one it wrote before")
{
	FakeCore core;
	CHECK(core.Run("report").starts_with("error: nothing has been recorded"));
	CHECK(core.host.files.empty());
	core.Call(0, 1, MAIN, 0);
	core.Call(0, 10, MAIN, 90'000);
	const auto html = std::format("{}-report.html", RECEIVER), json = std::format("{}-report.json", RECEIVER);
	CHECK(core.Run("report") == std::format("report: probes=1 frames=10 rows=2 dropped=0 lost=0 -> {}, {}", html, json));
	CHECK(core.host.files.size() == 2);
	CHECK(core.host.files[html].starts_with("<!DOCTYPE html>"));
	CHECK(Why(core.host.files[json]) == "read");

	// Kept under a name of its own, with a space in it.
	core.host.files["the first one.JSON"] = core.host.files[json];
	core.Call(0, 11, MAIN, 100'000);
	CHECK(core.Run("report compare the first one.JSON").contains(" compared=the first one.JSON -> "));
	CHECK(core.host.files[html].contains("the first one.JSON"));
	std::string error;
	const auto  written = Report::FromJson(core.host.files[json], error);
	REQUIRE(written && written->comparison);
	CHECK(written->comparison->probes.size() == 1);
	CHECK(core.Run("report compare \"the first one.JSON\"  ").contains(" compared=the first one.JSON -> "));
	// And with the last report, which this one then takes the place of.
	CHECK(core.Run("report compare " + json).contains(" compared="));
}

TEST("report: a compare that can't be done is an error line, and the files stay as they are")
{
	FakeCore core;
	core.Call(0, 1, MAIN, 0);
	core.host.files["bad.json"] = "{\n\"kind\":";
	core.host.files["other.json"] = "{\"name\": \"a mod's own\"}";
	const auto files = core.host.files;
	CHECK(core.Run("report compare bad.json") == "error: bad.json: line 2: not a value");
	CHECK(core.Run("report compare other.json") == "error: other.json: not a report of enginetrace's");
	CHECK(core.Run("report compare none.json") == "error: none.json can't be read beside the log");
	for (const std::string_view name : { "../bad.json", "C:\\bad.json", "C:bad.json", "bad.json:stream.json", "bad.txt", ".json", "a\x01.json" }) {
		CHECK(core.Run(std::format("report compare {}", name)).starts_with("error: compare takes the name of a .json file"));
	}
	CHECK(core.Run("report compare").starts_with("error: usage:"));
	CHECK(core.Run("report bad.json").starts_with("error: usage:"));
	CHECK(core.host.files == files);
	core.host.full = true;
	CHECK(core.Run("report") == std::format("error: {}-report.json could not be written", RECEIVER));
}
