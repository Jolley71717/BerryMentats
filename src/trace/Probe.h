#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

#include "trace/Mark.h"

// What a probe is, and the shorthands each game's table of them (src/<game>/game/ProbeTable.h) is written with.
// The same for every game.
namespace Trace::Probes
{
	enum class Kind : std::uint8_t
	{
		kEntry,  // the function's first instructions moved to a stub: every caller, direct or through a vtable
		kCall,   // one call instruction (E8 rel32) sent through a stub: that caller only
		kSlot,   // one vtable slot pointed at a stub: calls through that class's vtable only
		kMark,   // nothing patched: a point in another plugin's own code, sent as a mark message (Mark.h)
		kWrap,   // like an entry, but the stub calls the rest and records again as it returns (extra 0: entered, 1: returned)
	};

	// Which argument register a probe's tag or extra is read from, and how.
	enum class From : std::uint8_t
	{
		kNone,
		kRcx,
		kRdx,
		kR8,
		kR9,
	};

	enum class As : std::uint8_t
	{
		kInt,   // its low 32 bits (an int, a uint)
		kForm,  // a TESForm*: its form ID (0 for null)
		kPtr,   // a pointer of another kind: its low 32 bits
		kByte,  // its low 8 bits (a bool, a char). A caller sets only that byte (mov r8b,1), the rest is whatever was there
		kWord,  // its low 16 bits (a uint16, as a quest's stage), for the same reason
	};

	// An argument register's value as a row keeps it, for any kind but kForm (a form ID is read from the game: Trace.cpp).
	constexpr std::uint32_t Value(As a_as, std::uint64_t a_register)
	{
		switch (a_as) {
		case As::kByte:
			return static_cast<std::uint8_t>(a_register);
		case As::kWord:
			return static_cast<std::uint16_t>(a_register);
		case As::kInt:
		case As::kPtr:
		case As::kForm:
			break;
		}
		return static_cast<std::uint32_t>(a_register);
	}

	struct Arg
	{
		From from = From::kNone;
		As   as = As::kInt;
	};

	inline constexpr std::size_t MAX_MOVED = 16;

	struct Probe
	{
		std::string_view name;
		Kind             kind;
		std::uint32_t    id;      // Address Library ID: the function (entry), the function holding the call or the thunk (call, wrap), the vtable (slot)
		std::uint32_t    rva;     // where the game this build is for has it: the function, the call instruction or thunk, the vtable
		std::uint32_t    at;      // call, wrap: the place's offset from the ID's function; slot: the slot's index
		std::uint32_t    target;  // call, slot: the function called there, by RVA
		std::array<std::uint8_t, MAX_MOVED> moved{};  // entry, wrap: the whole instructions moved to the stub, as the game has them
		std::uint8_t     movedSize = 0;
		std::uint8_t     ripDisp = 0;  // entry: where in the moved bytes a rip-relative disp32 is (0: none), set again for the stub's place
		MarkId           mark{};       // mark: the number senders use (Mark.h)
		Arg              tag;            // what each row and filter names: an actor's form ID, a quest's
		Arg              extra;          // a second number for the row (a stage, a flag)
		bool             actor = false;  // the tag is an actor's form ID: `enginetrace only` applies
		bool             ordered = false;  // its calls go to the ring by default (`enginetrace ring` changes it)
		std::string_view what;           // one line, for `enginetrace list`
	};

	// Shorthands for the table.
	inline constexpr Arg NONE{};
	inline constexpr Arg RCX_FORM{ From::kRcx, As::kForm };
	inline constexpr Arg RDX_FORM{ From::kRdx, As::kForm };
	inline constexpr Arg RCX_INT{ From::kRcx, As::kInt };
	inline constexpr Arg RDX_INT{ From::kRdx, As::kInt };
	inline constexpr Arg R8_INT{ From::kR8, As::kInt };
	inline constexpr Arg R8_FORM{ From::kR8, As::kForm };
	inline constexpr Arg R9_FORM{ From::kR9, As::kForm };
	inline constexpr Arg RCX_PTR{ From::kRcx, As::kPtr };
	inline constexpr Arg RDX_PTR{ From::kRdx, As::kPtr };
	inline constexpr Arg RCX_BYTE{ From::kRcx, As::kByte };
	inline constexpr Arg RDX_BYTE{ From::kRdx, As::kByte };
	inline constexpr Arg R8_BYTE{ From::kR8, As::kByte };
	inline constexpr Arg R9_BYTE{ From::kR9, As::kByte };
	inline constexpr Arg RDX_WORD{ From::kRdx, As::kWord };

	// A probe's moved bytes, padded to MAX_MOVED.
	constexpr std::array<std::uint8_t, MAX_MOVED> Bytes(std::initializer_list<std::uint8_t> a_bytes)
	{
		std::array<std::uint8_t, MAX_MOVED> out{};
		std::size_t                         i = 0;
		for (const auto b : a_bytes) {
			out[i++] = b;
		}
		return out;
	}

	constexpr Probe Entry(std::string_view a_name, std::uint32_t a_id, std::uint32_t a_rva, std::initializer_list<std::uint8_t> a_moved, Arg a_tag, Arg a_extra, bool a_actor,
		bool a_ordered, std::string_view a_what, std::uint8_t a_ripDisp = 0)
	{
		return Probe{ .name = a_name, .kind = Kind::kEntry, .id = a_id, .rva = a_rva, .at = 0, .target = 0, .moved = Bytes(a_moved),
			.movedSize = static_cast<std::uint8_t>(a_moved.size()), .ripDisp = a_ripDisp, .tag = a_tag, .extra = a_extra, .actor = a_actor, .ordered = a_ordered, .what = a_what };
	}

	// A wrapped function: entered (extra 0) and returned from (extra 1), on the thread that ran it. Only for code that takes
	// no stack arguments and whose moved instructions neither move rsp nor address memory by it: the stub calls on with a frame
	// of its own (Stub::Build's a_wrap). a_function + a_offset is the place patched (a thunk with no ID of its own).
	constexpr Probe Wrap(std::string_view a_name, std::uint32_t a_function, std::uint32_t a_offset, std::uint32_t a_rva, std::initializer_list<std::uint8_t> a_moved, bool a_ordered,
		std::string_view a_what)
	{
		return Probe{ .name = a_name, .kind = Kind::kWrap, .id = a_function, .rva = a_rva, .at = a_offset, .target = 0, .moved = Bytes(a_moved),
			.movedSize = static_cast<std::uint8_t>(a_moved.size()), .ordered = a_ordered, .what = a_what };
	}

	constexpr Probe Call(std::string_view a_name, std::uint32_t a_function, std::uint32_t a_offset, std::uint32_t a_rva, std::uint32_t a_target, Arg a_tag, bool a_actor,
		std::string_view a_what)
	{
		return Probe{ .name = a_name, .kind = Kind::kCall, .id = a_function, .rva = a_rva, .at = a_offset, .target = a_target, .tag = a_tag, .actor = a_actor, .ordered = true,
			.what = a_what };
	}

	constexpr Probe Slot(std::string_view a_name, std::uint32_t a_vtable, std::uint32_t a_rva, std::uint32_t a_slot, std::uint32_t a_target, Arg a_tag, bool a_actor,
		bool a_ordered, std::string_view a_what)
	{
		return Probe{ .name = a_name, .kind = Kind::kSlot, .id = a_vtable, .rva = a_rva, .at = a_slot, .target = a_target, .tag = a_tag, .actor = a_actor,
			.ordered = a_ordered, .what = a_what };
	}

	constexpr Probe Mark(std::string_view a_name, MarkId a_mark, bool a_actor, std::string_view a_what)
	{
		return Probe{ .name = a_name, .kind = Kind::kMark, .id = 0, .rva = 0, .mark = a_mark, .tag = RCX_FORM, .actor = a_actor, .ordered = true, .what = a_what };
	}

	// The index in a_table of the probe for a mark, or its size when it has none.
	template <class Table>
	constexpr std::size_t MarkIn(const Table& a_table, MarkId a_mark)
	{
		for (std::size_t i = 0; i < a_table.size(); ++i) {
			if (a_table[i].kind == Kind::kMark && a_table[i].mark == a_mark) {
				return i;
			}
		}
		return a_table.size();
	}
}
