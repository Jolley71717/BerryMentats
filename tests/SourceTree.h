#pragma once

// The repository's own source, for the tests that guard it (the probe table's IDs spelled out in Trace.cpp, the
// plugin's name the same in xmake.lua and the C++): those rules are on code and build files that only run in the game
// or the build, so they are checked where they are written.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace SourceTree
{
	// The repository the tests were built in (they run from its build folder), or else the one they run inside.
	inline std::optional<std::filesystem::path> Root()
	{
		std::vector<std::filesystem::path> starts;
#ifdef _WIN32
		if (char* exe = nullptr; _get_pgmptr(&exe) == 0 && exe && *exe) {
			starts.emplace_back(std::filesystem::path{ exe }.parent_path());
		}
#else
		std::error_code error;
		if (const auto exe = std::filesystem::read_symlink("/proc/self/exe", error); !error) {
			starts.emplace_back(exe.parent_path());
		}
#endif
		starts.emplace_back(std::filesystem::current_path());
		for (auto at : starts) {
			for (;; at = at.parent_path()) {
				std::error_code error;
				if (std::filesystem::exists(at / "src" / "trace" / "Trace.cpp", error) && std::filesystem::exists(at / "xmake.lua", error)) {
					return at;
				}
				if (at == at.parent_path()) {
					break;
				}
			}
		}
		return std::nullopt;
	}

	inline std::string Read(const std::filesystem::path& a_file)
	{
		std::ifstream      file{ a_file, std::ios::binary };
		std::ostringstream text;
		text << file.rdbuf();
		return text.str();
	}
}
