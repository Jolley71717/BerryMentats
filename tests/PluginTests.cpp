#include "SourceTree.h"
#include "plugin/Text.h"
#include "trace/Mark.h"

#include <filesystem>
#include <regex>
#include <string>

namespace Text = Plugin::Text;

TEST("Plugin: the console line's arguments are what follows the command's word")
{
	CHECK(Text::ArgsOf("enginetrace on all") == "on all");
	CHECK(Text::ArgsOf("  enginetrace   order Actor_Reset3D JobList_MainStep \r\n") == "order Actor_Reset3D JobList_MainStep");
	CHECK(Text::ArgsOf("14.enginetrace status") == "status");  // with a reference picked in the console
	CHECK(Text::ArgsOf("enginetrace").empty());
	CHECK(Text::ArgsOf("").empty());
	CHECK(Text::ArgsOf("   ").empty());
}

TEST("Plugin: a reply becomes one console line per part, none wider than asked")
{
	const auto lines = Text::ConsoleLines("a on; b off; c", 80);
	REQUIRE(lines.size() == 3);
	CHECK(lines[0] == "a on");
	CHECK(lines[1] == "b off");
	CHECK(lines[2] == "c");
	const auto cut = Text::ConsoleLines("abcdefghij", 4);
	REQUIRE(cut.size() == 3);
	CHECK(cut[0] == "abcd");
	CHECK(cut[2] == "ij");
	CHECK(Text::ConsoleLines("", 80).empty());
	CHECK(Text::ConsoleLines("x", 0).empty());
}

TEST("Plugin: a fault's line reads as the log's own lines, and a short buffer cuts it, never overruns")
{
	Text::Fault fault{ .hour = 9, .minute = 5, .second = 7, .millis = 42, .thread = 812, .main = true, .code = 0xC0000005, .where = Text::Fault::Where::kGame, .at = 0xC45150,
		.recording = true, .frame = 4521, .rows = 1200, .dropped = 3 };
	std::array<char, 320> buffer{};
	std::string           line{ buffer.data(), Text::FaultLine(buffer, fault) };
	CHECK(line ==
		  "[09:05:07.042] [ 812 ] [W] EngineTrace: exception C0000005 at +C45150 in the game's exe, thread 812 (main), frame 4521, recording on, ring rows 1200 dropped 3 "
		  "(first chance: the game crashes unless a handler takes it)\r\n");
	// The same time stamp as spdlog's "[%T.%e] [%=5t]", so a reader sorting the log by time finds it in place.
	const std::regex stamp{ "^\\[\\d\\d:\\d\\d:\\d\\d\\.\\d\\d\\d\\] \\[ *\\d+ *\\] \\[W\\] " };
	CHECK(std::regex_search(line, stamp));

	fault.where = Text::Fault::Where::kElsewhere;
	fault.at = 0x7FF812345678;
	fault.thread = 123456;
	fault.main = false;
	fault.recording = false;
	line.assign(buffer.data(), Text::FaultLine(buffer, fault));
	CHECK(line.starts_with("[09:05:07.042] [123456] [W] EngineTrace: exception C0000005 at 0x7FF812345678 outside the game and this plugin, thread 123456 (not main)"));
	CHECK(line.find("recording off") != std::string::npos);
	fault.where = Text::Fault::Where::kStubs;
	fault.at = 0x40;
	line.assign(buffer.data(), Text::FaultLine(buffer, fault));
	CHECK(line.find("at +40 in the probes' stubs,") != std::string::npos);

	std::array<char, 20> small{};
	small.fill('#');
	CHECK(Text::FaultLine(std::span{ small }.first(16), fault) == 16);
	const std::string_view cut(small.data(), 16);
	CHECK(cut == "[09:05:07.042] [");
	CHECK(small[16] == '#');
}

TEST("Plugin: the ini's value is read from its section only, names in any case, comments skipped")
{
	const std::string ini =
		"\xEF\xBB\xBF; the plugin's settings\r\n"
		"[Other]\r\n"
		"sProbes = wrong\r\n"
		"[ trace ]\r\n"
		"# sProbes = commented\r\n"
		"SPROBES =  Actor_Reset3D,JobList_MainStep  \r\n";
	CHECK(Text::IniValue(ini, "Trace", "sProbes") == std::optional<std::string>{ "Actor_Reset3D,JobList_MainStep" });
	CHECK(Text::IniValue(ini, "Other", "sProbes") == std::optional<std::string>{ "wrong" });
	CHECK(!Text::IniValue(ini, "Trace", "sMissing"));
	CHECK(!Text::IniValue("sProbes = all\n", "Trace", "sProbes"));  // outside any section
	CHECK(Text::IniValue("[Trace]\nsProbes=\n", "Trace", "sProbes") == std::optional<std::string>{ "" });
}

TEST("Plugin: xmake.lua's NAME is Mark.h's RECEIVER, and the name is spelled nowhere else in the code")
{
	const auto root = SourceTree::Root();
	REQUIRE(root);
	const auto  xmake = SourceTree::Read(*root / "xmake.lua");
	std::smatch match;
	REQUIRE(std::regex_search(xmake, match, std::regex{ R"re(local NAME = "([^"]+)")re" }));
	CHECK(match[1].str() == Trace::RECEIVER);
	// The name as a string anywhere in src: only RECEIVER's own line (F4SE's name, the receiver, the log and rows files
	// all come from it or from xmake.lua). A rename is then xmake.lua, Mark.h and the README's title.
	const auto quoted = std::string{ "\"" } + std::string{ Trace::RECEIVER } + "\"";
	for (const auto& entry : std::filesystem::recursive_directory_iterator{ *root / "src" }) {
		if (!entry.is_regular_file()) {
			continue;
		}
		const auto text = SourceTree::Read(entry.path());
		const auto relative = std::filesystem::relative(entry.path(), *root).generic_string();
		std::size_t count = 0;
		for (auto at = text.find(quoted); at != std::string::npos; at = text.find(quoted, at + 1)) {
			++count;
		}
		if (count != (relative == "src/trace/Mark.h" ? 1u : 0u)) {
			Test::Fail(__FILE__, __LINE__, relative + " spells the plugin's name as a string " + std::to_string(count) + " times");
		}
	}
}
