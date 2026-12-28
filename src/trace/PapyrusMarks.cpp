#include "trace/PapyrusMarks.h"

#include "trace/Game.h"

#include <Windows.h>

namespace Trace::PapyrusMarks
{
	namespace
	{
		Table table;

		// The script's text copied to a_out, READ bytes at most, and how many. Under __try, as Trace.cpp's FormIdAt is: a
		// string that isn't there faults here and stops here.
		std::size_t Copy(std::uint64_t a_text, char* a_out)
		{
			if (a_text < 0x10000) {
				return 0;
			}
			__try {
				const auto  text = Game::ScriptText(a_text);
				std::size_t size = 0;
				while (text && size < READ && text[size] != 0) {
					a_out[size] = text[size];
					++size;
				}
				return size;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return 0;
			}
		}
	}

	std::optional<std::uint32_t> Take(std::uint64_t a_text) noexcept
	{
		std::array<char, READ> raw{};
		const auto             size = Copy(a_text, raw.data());
		const auto             text = Parse({ raw.data(), size });
		return text ? std::optional{ table.Number(*text) } : std::nullopt;
	}

	std::string NameOf(const Row& a_row, std::string_view a_probe)
	{
		return Is(a_row.probe) ? Shown(table, a_row.tag) : std::string{ a_probe };
	}

	std::vector<std::string> Lines(std::span<const Row> a_rows) { return Lines(table, a_rows); }
}
