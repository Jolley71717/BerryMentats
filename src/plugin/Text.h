#pragma once

#include <cctype>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The plugin's text handling, game-free so the unit tests cover it: the console line's arguments, a reply cut into
// console lines, one value from the plugin's ini, and the line the plugin writes when the game faults.
namespace Plugin::Text
{
	// An exception the game took, as the plugin's exception handler saw it (src/plugin/Main.cpp).
	struct Fault
	{
		enum class Where : std::uint8_t
		{
			kGame,       // `at` is an RVA in the game's exe
			kStubs,      // `at` is an offset in the probes' stubs
			kPlugin,     // `at` is an RVA in the plugin's DLL
			kElsewhere,  // `at` is the address: another module's, or memory no module owns
		};

		std::uint16_t hour = 0, minute = 0, second = 0, millis = 0;  // local time, as the log's own lines have it
		std::uint32_t thread = 0;
		bool          main = false;
		std::uint32_t code = 0;
		Where         where = Where::kElsewhere;
		std::uint64_t at = 0;
		bool          recording = false;
		std::uint32_t frame = 0;
		std::uint64_t rows = 0;
		std::uint64_t dropped = 0;
		std::string_view tail;  // the file with what led up to it (CrashTail.h), or nothing
	};

	// The fault's line for the log, laid out as the log's other lines are (both CommonLibs' spdlog pattern
	// "[%T.%e] [%=5t] [%L] %v", Windows' line end), into a_out; its length. Written while the game may be crashing, so no
	// allocation, no locale and no lock: std::to_chars and copies only. Cut short, never overrun, when a_out is small.
	inline std::size_t FaultLine(std::span<char> a_out, const Fault& a_fault) noexcept
	{
		std::size_t n = 0;
		const auto  put = [&](std::string_view a_text) {
			for (const auto c : a_text) {
				if (n < a_out.size()) {
					a_out[n++] = c;
				}
			}
		};
		// a_value in a_base (10, or 16 in capitals), with zeros in front up to a_width digits.
		const auto number = [&](std::uint64_t a_value, int a_base, std::size_t a_width) {
			char       digits[24]{};
			const auto end = std::to_chars(digits, digits + sizeof(digits), a_value, a_base).ptr;
			for (auto i = static_cast<std::size_t>(end - digits); i < a_width; ++i) {
				put("0");
			}
			for (auto* c = digits; c != end; ++c) {
				const char u = *c >= 'a' && *c <= 'f' ? static_cast<char>(*c - 'a' + 'A') : *c;
				put({ &u, 1 });
			}
		};
		const auto upperHex = [&](std::uint64_t a_value, std::size_t a_width) { number(a_value, 16, a_width); };

		put("[");
		number(a_fault.hour, 10, 2);
		put(":");
		number(a_fault.minute, 10, 2);
		put(":");
		number(a_fault.second, 10, 2);
		put(".");
		number(a_fault.millis, 10, 3);
		put("] [");
		// %=5t: the thread id centred in five
		char       tid[16]{};
		const auto tidSize = static_cast<std::size_t>(std::to_chars(tid, tid + sizeof(tid), a_fault.thread).ptr - tid);
		const auto pad = tidSize < 5 ? 5 - tidSize : 0;
		for (std::size_t i = 0; i < pad / 2; ++i) {
			put(" ");
		}
		put({ tid, tidSize });
		for (std::size_t i = 0; i < pad - pad / 2; ++i) {
			put(" ");
		}
		put("] [W] EngineTrace: exception ");
		upperHex(a_fault.code, 8);
		put(" at ");
		switch (a_fault.where) {
		case Fault::Where::kGame:
			put("+");
			upperHex(a_fault.at, 0);
			put(" in the game's exe");
			break;
		case Fault::Where::kStubs:
			put("+");
			upperHex(a_fault.at, 0);
			put(" in the probes' stubs");
			break;
		case Fault::Where::kPlugin:
			put("+");
			upperHex(a_fault.at, 0);
			put(" in this plugin's DLL");
			break;
		case Fault::Where::kElsewhere:
			put("0x");
			upperHex(a_fault.at, 0);
			put(" outside the game and this plugin");
			break;
		}
		put(", thread ");
		number(a_fault.thread, 10, 0);
		put(a_fault.main ? " (main)" : " (not main)");
		put(", frame ");
		number(a_fault.frame, 10, 0);
		put(a_fault.recording ? ", recording on" : ", recording off");
		put(", ring rows ");
		number(a_fault.rows, 10, 0);
		put(" dropped ");
		number(a_fault.dropped, 10, 0);
		if (!a_fault.tail.empty()) {
			put(", what led up to it in ");
			put(a_fault.tail);
		}
		put(" (first chance: the game crashes unless a handler takes it)\r\n");
		return n;
	}

	inline bool Space(char a_c)
	{
		return a_c == ' ' || a_c == '\t' || a_c == '\r' || a_c == '\n';
	}

	inline std::string_view Trim(std::string_view a_text)
	{
		while (!a_text.empty() && Space(a_text.front())) {
			a_text.remove_prefix(1);
		}
		while (!a_text.empty() && Space(a_text.back())) {
			a_text.remove_suffix(1);
		}
		return a_text;
	}

	// What follows the command's own word in a console line ("enginetrace on all" gives "on all"). The word itself is
	// whatever the console matched (the name, or a reference's "ref.name"), so it is skipped, not compared.
	inline std::string_view ArgsOf(std::string_view a_line)
	{
		a_line = Trim(a_line);
		std::size_t i = 0;
		while (i < a_line.size() && !Space(a_line[i])) {
			++i;
		}
		return Trim(a_line.substr(i));
	}

	// A reply as console lines: one per "; "-separated part (the trace's list and dump replies are long), each cut to
	// a_width characters at most.
	inline std::vector<std::string> ConsoleLines(std::string_view a_reply, std::size_t a_width)
	{
		std::vector<std::string> lines;
		if (a_width == 0) {
			return lines;
		}
		while (!a_reply.empty()) {
			const auto  end = a_reply.find("; ");
			auto        part = a_reply.substr(0, end);
			a_reply = end == std::string_view::npos ? std::string_view{} : a_reply.substr(end + 2);
			do {
				lines.emplace_back(part.substr(0, a_width));
				part.remove_prefix(part.size() < a_width ? part.size() : a_width);
			} while (!part.empty());
		}
		return lines;
	}

	inline bool SameWord(std::string_view a_a, std::string_view a_b)
	{
		if (a_a.size() != a_b.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a_a.size(); ++i) {
			if (std::tolower(static_cast<unsigned char>(a_a[i])) != std::tolower(static_cast<unsigned char>(a_b[i]))) {
				return false;
			}
		}
		return true;
	}

	// The value of a_key in a_section of an ini's text, as Windows' own ini files read: names case-insensitive, spaces
	// around them and the value trimmed, whole-line comments (; or #) skipped, a UTF-8 byte order mark (Notepad's)
	// ignored. Nothing when the key isn't there.
	inline std::optional<std::string> IniValue(std::string_view a_text, std::string_view a_section, std::string_view a_key)
	{
		if (a_text.starts_with("\xEF\xBB\xBF")) {
			a_text.remove_prefix(3);
		}
		bool in = false;
		while (!a_text.empty()) {
			const auto end = a_text.find('\n');
			auto       line = Trim(a_text.substr(0, end));
			a_text = end == std::string_view::npos ? std::string_view{} : a_text.substr(end + 1);
			if (line.empty() || line.front() == ';' || line.front() == '#') {
				continue;
			}
			if (line.front() == '[') {
				const auto close = line.find(']');
				in = close != std::string_view::npos && SameWord(Trim(line.substr(1, close - 1)), a_section);
				continue;
			}
			const auto equals = line.find('=');
			if (in && equals != std::string_view::npos && SameWord(Trim(line.substr(0, equals)), a_key)) {
				return std::string{ Trim(line.substr(equals + 1)) };
			}
		}
		return std::nullopt;
	}
}
