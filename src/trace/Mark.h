#pragma once

#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

// The one way another plugin tells the trace about a point in its own code (docs/ENGINE-TRACE.md, "Marks"):
// F4Multiplayer's frame and its queued teardowns today, so the ring orders the engine's calls against them.
//
// A mark comes as a script extender's message (F4SE; SKSE has the same): MessagingInterface::Dispatch to RECEIVER, type
// MARK_MESSAGE, a MarkMessage as the data. The extender calls the receiver's listener at once, on the sender's thread, so
// the thread and the frame the trace notes are the sender's. A sender copies this header (it needs nothing else) and keeps RECEIVER as it is here.
namespace Trace
{
	// Stable numbers: a sender and a trace built apart agree on them. A new mark takes the next number; none is reused.
	// The names are F4Multiplayer's (its marks came first); another sender's marks take numbers and names of their own. A game's
	// probe table says which it knows (Skyrim's: none yet); another number is left alone.
	enum class MarkId : std::uint32_t
	{
		kFrame = 1,          // f4mp_frame: F4Multiplayer's frame work on the main thread (extra 0 begins, 1 ends)
		kDisable = 2,        // f4mp_disable: a stand-in or a copy F4Multiplayer disables (tag: its form ID)
		kReset3DQueued = 3,  // f4mp_reset3d_queued: a 3D rebuild F4Multiplayer queues (tag: whose)
		kDrop3DHold = 4,     // f4mp_drop3d_hold: a 3D drop held (reserved: sent once F4Multiplayer holds them)
		kDrop3DRelease = 5,  // f4mp_drop3d_release: ... and let go (reserved likewise)
	};

	// The plugin's name, and the one place it is spelled in the C++: the script extender's name for the
	// plugin, in both games (xmake.lua's NAME, which a test holds equal to this), the receiver a sender's Dispatch names, and the name of its log and its rows file. A
	// rename changes it here and in xmake.lua, and every sender's copy of this header with it.
	inline constexpr std::string_view RECEIVER = "BerryMentats";

	inline constexpr std::uint32_t    MARK_MESSAGE = 0x4B4D5254;  // "TRMK"
	inline constexpr std::uint32_t    MARK_VERSION = 1;

	// The message's data: 16 bytes, little-endian, no pointers (nothing outlives the call).
	struct MarkMessage
	{
		std::uint32_t version = MARK_VERSION;
		std::uint32_t mark = 0;   // a MarkId
		std::uint32_t tag = 0;    // a form ID, or 0
		std::uint32_t extra = 0;  // the mark's own number (f4mp_frame: 0 begins, 1 ends)
	};
	static_assert(sizeof(MarkMessage) == 16);

	// A message as the script extender hands it over: a MarkMessage of this version, or nothing (another type, a short one, a
	// later version this trace can't read).
	inline std::optional<MarkMessage> ReadMark(std::uint32_t a_type, const void* a_data, std::uint32_t a_length)
	{
		if (a_type != MARK_MESSAGE || !a_data || a_length < sizeof(MarkMessage)) {
			return std::nullopt;
		}
		MarkMessage message;
		std::memcpy(&message, a_data, sizeof(message));
		if (message.version != MARK_VERSION) {
			return std::nullopt;
		}
		return message;
	}

	// The in-process call (Trace.cpp): any thread; one byte read when the trace isn't recording.
	void Mark(MarkId a_mark, std::uint32_t a_tag = 0, std::uint32_t a_extra = 0);
}
