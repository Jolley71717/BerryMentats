#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "game/ProbeTable.h"
#include "trace/Probe.h"

// The engine trace's built-in probes: the table of the game this build is for (PROBES, in src/<game>/game/ProbeTable.h,
// which the build's include path picks), and how they and the picked ones are numbered. `enginetrace on` also takes any
// function by Address Library ID or CommonLib name, checked by the plugin itself as it puts it in: Picks.h, Decode.h.
namespace Trace::Probes
{
	inline constexpr std::size_t COUNT = PROBES.size();

	// Probes picked by Address Library ID or name (Picks.h) take the numbers after the table's: COUNT up to CAPACITY.
	inline constexpr std::size_t MAX_PICKED = 128;
	inline constexpr std::size_t CAPACITY = COUNT + MAX_PICKED;

	// The index of a probe by name, or COUNT.
	constexpr std::size_t Find(std::string_view a_name)
	{
		for (std::size_t i = 0; i < COUNT; ++i) {
			if (PROBES[i].name == a_name) {
				return i;
			}
		}
		return COUNT;
	}

	// The probe of a mark sent by number (Mark.h), or COUNT.
	constexpr std::size_t FindMark(std::uint32_t a_mark) { return MarkIn(PROBES, static_cast<MarkId>(a_mark)); }

	constexpr std::string_view KindName(Kind a_kind)
	{
		switch (a_kind) {
		case Kind::kEntry:
			return "entry";
		case Kind::kCall:
			return "call";
		case Kind::kSlot:
			return "slot";
		case Kind::kMark:
			return "mark";
		case Kind::kWrap:
			return "wrap";
		}
		return "?";
	}
}
