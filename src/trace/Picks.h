#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "game/Info.h"
#include "trace/Names.h"
#include "trace/Probes.h"

// Probes picked by Address Library ID or name (docs/ENGINE-TRACE.md, "Probes picked by ID"): `enginetrace on 2200919,
// Actor::Reset3D` or the ini's sProbes. Game-free, so the unit tests cover the names; Trace.cpp finds each one's place
// (the Address Library), plans its patch (Decode.h) and puts it in. A picked probe is an entry probe of the function at
// the ID, its tag rcx's low 32 bits, numbered after the built-in table's (Probes::COUNT up to Probes::CAPACITY).
namespace Trace::Picks
{
	struct Picked
	{
		std::uint32_t id = 0;
		std::uint32_t rva = 0;
		std::string   name;    // what the lists and rows call it: its name when one is known, else ID_<id>
		std::string   source;  // where the name came from: the CommonLib (Game::COMMONLIB), the local names file's name, or "" (none known)
	};

	// The names a local file gives (Names::ScanLocal): its owner's, from a decompile of their own game, never shipped.
	class LocalNames
	{
	public:
		void Load(std::string_view a_text)
		{
			entries.clear();
			Names::ScanLocal(a_text, [&](std::uint32_t a_id, std::string_view a_name) {
				entries.push_back({ a_id, std::string{ a_name } });
				return true;
			});
			std::ranges::stable_sort(entries, {}, &Entry::id);
		}

		[[nodiscard]] std::size_t Size() const { return entries.size(); }

		[[nodiscard]] std::string_view NameOf(std::uint32_t a_id) const
		{
			const auto at = std::ranges::lower_bound(entries, a_id, {}, &Entry::id);
			return at != entries.end() && at->id == a_id ? std::string_view{ at->name } : std::string_view{};
		}

		[[nodiscard]] std::vector<std::uint32_t> IdsOf(std::string_view a_name) const
		{
			std::vector<std::uint32_t> out;
			for (const auto& e : entries) {
				if (e.name == a_name && std::ranges::find(out, e.id) == out.end()) {
					out.push_back(e.id);
				}
			}
			return out;
		}

	private:
		struct Entry
		{
			std::uint32_t id = 0;
			std::string   name;
		};
		std::vector<Entry> entries;
	};

	// What a word of a probe list names: a built-in probe (Probes::Find), or a function by ID, with its name if known; or
	// why neither (error not empty).
	struct Resolved
	{
		std::size_t                  builtin = Probes::COUNT;
		std::optional<std::uint32_t> id;
		std::string                  name;
		std::string                  source;
		std::string                  error;
	};

	// One word: a built-in probe's name; a decimal Address Library ID; a name the shipped table (the game's CommonLib's) gives
	// one ID; or one the local names file gives one ID. `ID_<n>` is the name a picked probe with no known name lists as.
	inline Resolved Resolve(std::string_view a_word, std::span<const Names::Entry> a_shipped, const LocalNames& a_local, std::string_view a_localName)
	{
		Resolved out;
		if (const auto i = Probes::Find(a_word); i < Probes::COUNT) {
			out.builtin = i;
			return out;
		}
		auto digits = a_word;
		if (digits.starts_with("ID_")) {
			digits.remove_prefix(3);
		}
		const auto named = [&](std::uint32_t a_id) {
			if (const auto shipped = Names::NameIn(a_shipped, a_id); !shipped.empty()) {
				out.name = shipped;
				out.source = Game::COMMONLIB;
			} else if (const auto local = a_local.NameOf(a_id); !local.empty()) {
				out.name = local;
				out.source = a_localName;
			} else {
				out.name = std::format("ID_{}", a_id);
			}
		};
		if (const auto id = Names::ParseId(digits)) {
			out.id = *id;
			named(*id);
			return out;
		}
		const auto pick = [&](const std::vector<std::uint32_t>& a_ids, std::string_view a_source) {
			if (a_ids.size() > 1) {
				std::string ids;
				for (const auto id : a_ids) {
					ids += std::format("{}{}", ids.empty() ? "" : " ", id);
				}
				out.error = std::format("{} names more than one function in {} (IDs {}): pick one by ID", a_word, a_source, ids);
				return true;
			}
			if (a_ids.size() == 1) {
				out.id = a_ids.front();
				out.name = a_word;
				out.source = a_source;
				return true;
			}
			return false;
		};
		if (pick(Names::IdsIn(a_shipped, a_word), Game::COMMONLIB) || pick(a_local.IdsOf(a_word), a_localName)) {
			return out;
		}
		out.error = a_local.Size() == 0 ? std::format("no probe, ID or {} name {} (enginetrace list)", Game::COMMONLIB, a_word)
		                                 : std::format("no probe, ID or name {} in {} or {} (enginetrace list)", a_word, Game::COMMONLIB, a_localName);
		return out;
	}

	// The picked probes, added on the main thread and read by any (Record, from a stub): an entry is complete before the
	// count that covers it is published, and never changes after.
	class Table
	{
	public:
		[[nodiscard]] std::size_t Count() const { return count.load(std::memory_order_acquire); }

		// Picked probe a_k (0-based; its probe number is Probes::COUNT + a_k).
		[[nodiscard]] const Picked& At(std::size_t a_k) const { return picked[a_k]; }

		// The picked probe with the ID, or its name, or nothing.
		[[nodiscard]] std::optional<std::size_t> FindId(std::uint32_t a_id) const
		{
			for (std::size_t k = 0; k < Count(); ++k) {
				if (picked[k].id == a_id) {
					return k;
				}
			}
			return std::nullopt;
		}

		[[nodiscard]] std::optional<std::size_t> FindName(std::string_view a_name) const
		{
			for (std::size_t k = 0; k < Count(); ++k) {
				if (picked[k].name == a_name) {
					return k;
				}
			}
			return std::nullopt;
		}

		// A new picked probe; nothing when the table is full. Main thread.
		std::optional<std::size_t> Add(Picked a_picked)
		{
			const auto k = count.load(std::memory_order_relaxed);
			if (k >= picked.size()) {
				return std::nullopt;
			}
			picked[k] = std::move(a_picked);
			count.store(k + 1, std::memory_order_release);
			return k;
		}

	private:
		std::array<Picked, Probes::MAX_PICKED> picked{};
		std::atomic<std::size_t>               count{ 0 };
	};
}
