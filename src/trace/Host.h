#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// What the trace asks of whoever loads it: memory for its stubs, and a place for its lines and its rows. The plugin's
// own host (src/plugin/Main.cpp) is one; a test or another plugin linking the core could be another. Called on the main
// thread only.
namespace Trace
{
	class Host
	{
	public:
		virtual ~Host() = default;

		// a_size bytes of executable memory within a rel32 jump (2 GB) of the game's code, for the probes' stubs; 0 when
		// there is none. Asked once.
		virtual std::uintptr_t StubMemory(std::size_t a_size) = 0;

		virtual void Info(std::string_view a_line) = 0;
		virtual void Warn(std::string_view a_line) = 0;
		virtual void Flush() = 0;

		// The ring's rows as a file named a_name beside the log, a line each; false when it can't be written.
		virtual bool WriteRows(std::string_view a_name, std::span<const std::string> a_lines) = 0;

		// The text of a file named a_name beside the log (an earlier report: Report.h), or nothing when there is none, it
		// can't be read, or it is larger than a_most bytes.
		virtual std::optional<std::string> ReadRows([[maybe_unused]] std::string_view a_name, [[maybe_unused]] std::size_t a_most) { return std::nullopt; }

		// The text of a file named a_name beside the plugin's DLL (the local names file, Picks::LocalNames), or nothing when
		// there is none. Read once, when a probe list first names something the shipped table doesn't.
		virtual std::optional<std::string> ReadBeside([[maybe_unused]] std::string_view a_name) { return std::nullopt; }
	};
}
