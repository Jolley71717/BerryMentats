#pragma once

#include <cctype>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The plugin's text handling, game-free so the unit tests cover it: the console line's arguments, a reply cut into
// console lines, and one value from the plugin's ini.
namespace Plugin::Text
{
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
