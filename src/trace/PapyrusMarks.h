#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "trace/Probes.h"
#include "trace/Record.h"

// A script's own marks (docs/ENGINE-TRACE.md, "Marks from a script"): Debug.Trace("BM: my name") in Papyrus becomes a row
// of the papyrus_mark probe, an entry probe of the game's native Debug.Trace. The row's tag is the text's number in a
// table here, 0 when the table was full. Any other Debug.Trace leaves no row and no count.
//
// The text is a script's, so nothing about it is trusted: it is cut, its control characters are dropped, and what isn't
// UTF-8 becomes '?'. This header is free of the game; PapyrusMarks.cpp reads the game's string.
namespace Trace::PapyrusMarks
{
	inline constexpr std::string_view PREFIX = "BM:";  // in any case: the game keeps one spelling of strings that differ only in case
	inline constexpr std::size_t      KEPT = 48;       // bytes of a name that are kept
	inline constexpr std::size_t      READ = 256;      // bytes of the script's text looked at
	inline constexpr std::size_t      NAMES = 1024;    // names kept until the game quits, first come

	// The probe's number, or COUNT in a game whose table has none (Skyrim's, today).
	inline constexpr std::size_t PROBE = Probes::Find("papyrus_mark");

	// COUNT is also the first picked probe's number, so a table without the probe has to answer no here.
	constexpr bool Is(std::size_t a_probe) { return PROBE < Probes::COUNT && a_probe == PROBE; }

	// The bytes of the UTF-8 character a_text begins with, or 0 when it begins with none (cut short, overlong, a surrogate).
	constexpr std::size_t Utf8Length(std::string_view a_text)
	{
		if (a_text.empty()) {
			return 0;
		}
		const auto at = [&](std::size_t a_i) { return static_cast<std::uint8_t>(a_text[a_i]); };
		const auto first = at(0);
		if (first < 0x80) {
			return 1;
		}
		const std::size_t length = first >= 0xC2 && first <= 0xDF ? 2 : (first & 0xF0) == 0xE0 ? 3 : first >= 0xF0 && first <= 0xF4 ? 4 : 0;
		if (length == 0 || a_text.size() < length) {
			return 0;
		}
		for (std::size_t i = 1; i < length; ++i) {
			if ((at(i) & 0xC0) != 0x80) {
				return 0;
			}
		}
		if ((first == 0xE0 && at(1) < 0xA0) || (first == 0xED && at(1) > 0x9F) || (first == 0xF0 && at(1) < 0x90) || (first == 0xF4 && at(1) > 0x8F)) {
			return 0;
		}
		return length;
	}

	struct Text
	{
		std::array<char, KEPT> bytes{};
		std::size_t            size = 0;

		[[nodiscard]] constexpr std::string_view View() const { return { bytes.data(), size }; }
	};

	// The name in a script's text, or nothing when it has no prefix or nothing after it. No allocation.
	constexpr std::optional<Text> Parse(std::string_view a_raw)
	{
		if (a_raw.size() < PREFIX.size()) {
			return std::nullopt;
		}
		for (std::size_t i = 0; i < PREFIX.size(); ++i) {
			const auto c = a_raw[i] >= 'a' && a_raw[i] <= 'z' ? static_cast<char>(a_raw[i] - 'a' + 'A') : a_raw[i];
			if (c != PREFIX[i]) {
				return std::nullopt;
			}
		}
		a_raw.remove_prefix(PREFIX.size());
		Text out;
		while (!a_raw.empty()) {
			const auto length = Utf8Length(a_raw);
			const auto taken = (std::max)(length, std::size_t{ 1 });
			const auto first = static_cast<std::uint8_t>(a_raw[0]);
			const bool control = first < 0x20 || first == 0x7F || (length == 2 && first == 0xC2 && static_cast<std::uint8_t>(a_raw[1]) < 0xA0);
			const bool leading = out.size == 0 && first == ' ';
			if (!control && !leading) {
				if (out.size + taken > KEPT) {
					break;
				}
				for (std::size_t i = 0; i < taken; ++i) {
					out.bytes[out.size++] = length == 0 ? '?' : a_raw[i];
				}
			}
			a_raw.remove_prefix(taken);
		}
		while (out.size > 0 && out.bytes[out.size - 1] == ' ') {
			out.bytes[--out.size] = 0;
		}
		return out.size == 0 ? std::nullopt : std::optional{ out };
	}

	// The names seen so far. Number runs on a script's thread: no lock, no allocation. A name is known by a 64-bit hash of
	// its text, and the first thread to bring it writes the text, once. Never emptied: a row still being written may hold
	// a number.
	class Table
	{
	public:
		// a_text's number, 1 and up; 0 when there is no room for a new one.
		std::uint32_t Number(const Text& a_text) noexcept
		{
			std::uint64_t hash = 0xCBF29CE484222325;  // FNV-1a
			for (const auto c : a_text.View()) {
				hash = (hash ^ static_cast<std::uint8_t>(c)) * 0x100000001B3;
			}
			hash = hash == 0 ? 1 : hash;  // 0 is a free slot
			for (std::size_t i = 0; i < NAMES; ++i) {
				const auto at = static_cast<std::size_t>((hash + i) % NAMES);
				auto&      slot = slots[at];
				auto       seen = slot.hash.load(std::memory_order_relaxed);
				if (seen == 0 && slot.hash.compare_exchange_strong(seen, hash, std::memory_order_relaxed)) {
					for (std::size_t c = 0; c < a_text.size; ++c) {
						slot.bytes[c].store(a_text.bytes[c], std::memory_order_relaxed);
					}
					slot.size.store(static_cast<std::uint32_t>(a_text.size), std::memory_order_release);
					return static_cast<std::uint32_t>(at + 1);
				}
				if (seen == hash) {
					return static_cast<std::uint32_t>(at + 1);
				}
			}
			return 0;
		}

		// The text of a number, or nothing when there is none (0, or its first thread is still writing it).
		[[nodiscard]] std::string At(std::uint32_t a_number) const
		{
			std::string out;
			if (a_number == 0 || a_number > NAMES) {
				return out;
			}
			const auto& slot = slots[a_number - 1];
			const auto  size = slot.size.load(std::memory_order_acquire);
			for (std::size_t c = 0; c < size; ++c) {
				out += slot.bytes[c].load(std::memory_order_relaxed);
			}
			return out;
		}

	private:
		struct Slot
		{
			std::atomic<std::uint64_t>          hash{ 0 };
			std::atomic<std::uint32_t>          size{ 0 };  // 0 until the text is whole
			std::array<std::atomic<char>, KEPT> bytes{};
		};
		std::array<Slot, NAMES> slots{};
	};

	// A mark as people read it: "BM: my name".
	inline std::string Shown(const Table& a_table, std::uint32_t a_number)
	{
		if (a_number == 0) {
			return std::format("{} (no room: over {} names)", PREFIX, NAMES);
		}
		const auto text = a_table.At(a_number);
		return std::format("{} {}", PREFIX, text.empty() ? std::string_view{ "?" } : std::string_view{ text });
	}

	// The same as a field of the CSV, which has no quoting: no comma and no quote in it.
	inline std::string Csv(std::string a_name)
	{
		std::ranges::replace(a_name, ',', ';');
		std::ranges::replace(a_name, '"', '\'');
		return a_name;
	}

	// The dump's lines: each mark in the rows, by name, and how often.
	inline std::vector<std::string> Lines(const Table& a_table, std::span<const Row> a_rows)
	{
		std::map<std::string, std::size_t> counts;
		for (const auto& row : a_rows) {
			if (Is(row.probe)) {
				++counts[Shown(a_table, row.tag)];
			}
		}
		std::vector<std::string> out;
		for (const auto& [name, count] : counts) {
			out.push_back(std::format("EngineTrace: papyrus_mark rows={} {}", count, name));
		}
		return out;
	}

	// --- PapyrusMarks.cpp, over the plugin's one table ---

	// From Record, on the script's thread: the number of the mark in the text a_text points to (the native's string
	// argument), or nothing when it is no mark of ours. No lock, no allocation.
	std::optional<std::uint32_t> Take(std::uint64_t a_text) noexcept;

	// What to call a row: a script's mark by its text, any other by a_probe, its probe's name. Main thread.
	std::string NameOf(const Row& a_row, std::string_view a_probe);

	std::vector<std::string> Lines(std::span<const Row> a_rows);
}
