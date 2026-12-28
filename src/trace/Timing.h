#pragma once

#include "trace/Piece.h"
#include "trace/Record.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// How long the probed functions take, and which of them filled a slow frame (docs/ENGINE-TRACE.md, "Timing"). The
// arithmetic is here, game-free: the ring's rows in (Recorder::Take), each timed probe's figures out. A timed probe's rows
// come in pairs on one thread, extra 0 as the function was entered and 1 as it returned (Stub.h's BuildTimed and a wrap).
//
// The times are of Row::time, the system's performance counter: 0.1 microseconds a step on most PCs, so a single call
// shorter than that reads 0 or one step, and only the total of many says much. A call's time holds a part of the recorder's own
// work for it, and all of its work for the timed calls nested in it (docs/ENGINE-TRACE.md has what that was measured at).
namespace Trace::Timing
{
	// A probe whose rows are pairs, and since when: the clock when its timed stub took over and when it was taken out
	// again. Rows of it outside that are an entry probe's, whose extra is something else.
	struct Window
	{
		std::uint16_t probe = 0;
		std::uint64_t from = 0;
		std::uint64_t to = (std::numeric_limits<std::uint64_t>::max)();
		bool          sameTag = true;  // its return row carries its entry's tag (every stub's does; a mark's sender may not)
	};

	// One probe's calls, in ticks of the clock.
	struct Figures
	{
		std::uint16_t probe = 0;
		std::uint64_t calls = 0;       // entered and returned, both rows in the ring
		std::uint64_t total = 0;
		std::uint64_t own = 0;         // the total less the timed calls made inside them
		std::uint64_t worst = 0;       // the longest call, with the frame it began in, its tag and its thread
		std::uint32_t worstFrame = NO_FRAME;
		std::uint32_t worstTag = 0;
		std::uint32_t worstThread = 0;
		std::uint64_t unfinished = 0;  // entered, no return in the ring: still running, never returned, or not timed (Stub.h)
		std::uint64_t cut = 0;         // returned, but its entry is not in the ring
	};

	// What one probe's calls took of a frame (the finished calls that began in it).
	struct Share
	{
		std::uint16_t probe = 0;
		std::uint64_t calls = 0;
		std::uint64_t own = 0;
		std::uint64_t main = 0;  // of `own`, the main thread's
	};

	struct FrameTime
	{
		std::uint32_t      frame = 0;
		std::uint64_t      span = 0;  // from its first row in the ring to its last: at most the frame's length, often less
		std::uint64_t      rows = 0;
		std::vector<Share> filled;    // most own time first
	};

	struct Answer
	{
		std::vector<Figures>   probes;  // each window's, most own time first
		std::vector<FrameTime> frames;  // the ones with the longest spans, longest first
		std::size_t            framesSeen = 0;
		std::size_t            rows = 0;
		Evidence               evidence;
	};

	// a_rows in the ring's order (each thread's own rows are in the order it ran them). A return closes the innermost open call
	// of its probe with its tag, on its thread. Any opened after that one never returned (an exception went through them)
	// and are counted so. What can't be told apart: a call that never returned, inside another of the same probe and tag, takes the
	// outer one's return, and the outer one is the one counted unfinished.
	inline Answer Compute(std::span<const Row> a_rows, const Evidence& a_evidence, std::span<const Window> a_windows, std::size_t a_frames = 5)
	{
		struct Open
		{
			std::size_t   window = 0;
			std::uint32_t tag = 0;
			std::uint32_t frame = 0;
			std::uint64_t time = 0;
			std::uint64_t nested = 0;  // the timed calls inside it so far
		};
		struct Seen
		{
			std::uint64_t                first = 0, last = 0, rows = 0;
			std::map<std::size_t, Share> shares;
		};
		Answer out;
		out.rows = a_rows.size();
		out.evidence = a_evidence;
		std::unordered_map<std::uint16_t, std::size_t> windowOf;
		auto                                           since = (std::numeric_limits<std::uint64_t>::max)();  // before any probe was timed a frame has nothing to show
		for (std::size_t i = 0; i < a_windows.size(); ++i) {
			windowOf.emplace(a_windows[i].probe, i);
			out.probes.push_back({ .probe = a_windows[i].probe });
			since = (std::min)(since, a_windows[i].from);
		}
		std::unordered_map<std::uint32_t, std::vector<Open>> threads;
		std::unordered_map<std::uint32_t, Seen>              frames;
		for (const auto& row : a_rows) {
			if (row.time == 0 || row.time < since) {
				continue;
			}
			auto& seen = frames[row.frame];
			seen.first = seen.rows == 0 ? row.time : (std::min)(seen.first, row.time);
			seen.last = (std::max)(seen.last, row.time);
			++seen.rows;
			const auto found = windowOf.find(row.probe);
			if (found == windowOf.end()) {
				continue;
			}
			const auto  w = found->second;
			const auto& window = a_windows[w];
			if (row.time < window.from || row.time > window.to) {
				continue;
			}
			auto& stack = threads[row.thread];
			if (row.extra != 1) {
				stack.push_back({ .window = w, .tag = row.tag, .frame = row.frame, .time = row.time });
				continue;
			}
			auto at = stack.size();
			while (at > 0 && (stack[at - 1].window != w || (window.sameTag && stack[at - 1].tag != row.tag))) {
				--at;
			}
			auto& figures = out.probes[w];
			if (at == 0) {
				++figures.cut;
				continue;
			}
			auto& call = stack[at - 1];
			for (auto k = at; k < stack.size(); ++k) {
				++out.probes[stack[k].window].unfinished;
				call.nested += stack[k].nested;  // what ran inside the lost call ran inside this one too
			}
			const auto total = row.time > call.time ? row.time - call.time : 0;
			const auto own = total - (std::min)(total, call.nested);
			if (figures.calls == 0 || total > figures.worst) {
				figures.worst = total;
				figures.worstFrame = call.frame;
				figures.worstTag = call.tag;
				figures.worstThread = row.thread;
			}
			++figures.calls;
			figures.total += total;
			figures.own += own;
			auto& share = frames[call.frame].shares[w];
			share.probe = row.probe;
			++share.calls;
			share.own += own;
			share.main += row.main ? own : 0;
			stack.resize(at - 1);
			if (!stack.empty()) {
				stack.back().nested += total;
			}
		}
		for (const auto& [thread, stack] : threads) {
			for (const auto& call : stack) {
				++out.probes[call.window].unfinished;
			}
		}
		const auto longer = [](const auto& a_a, const auto& a_b) { return a_a.own != a_b.own ? a_a.own > a_b.own : a_a.probe < a_b.probe; };
		std::ranges::sort(out.probes, longer);

		out.framesSeen = frames.size();
		std::vector<std::pair<std::uint64_t, std::uint32_t>> bySpan;
		for (const auto& [frame, seen] : frames) {
			bySpan.emplace_back(seen.last - seen.first, frame);
		}
		std::ranges::sort(bySpan, [](const auto& a_a, const auto& a_b) { return a_a.first != a_b.first ? a_a.first > a_b.first : a_a.second < a_b.second; });
		bySpan.resize((std::min)(bySpan.size(), a_frames));
		for (const auto& [span, frame] : bySpan) {
			const auto& seen = frames[frame];
			FrameTime   entry{ .frame = frame, .span = span, .rows = seen.rows };
			for (const auto& [w, share] : seen.shares) {
				entry.filled.push_back(share);
			}
			std::ranges::sort(entry.filled, longer);
			out.frames.push_back(std::move(entry));
		}
		return out;
	}

	// Ticks as the reply shows them: microseconds, or milliseconds from 1000 of them.
	inline std::string Time(double a_ticks, double a_ticksPerMicrosecond)
	{
		const auto us = a_ticksPerMicrosecond > 0 ? a_ticks / a_ticksPerMicrosecond : 0;
		return us < 1000 ? std::format("{:.1f}us", us) : std::format("{:.2f}ms", us / 1000);
	}

	inline constexpr std::size_t SHOWN_PROBES = 20;  // of a reply; the rest are counted
	inline constexpr std::size_t SHOWN_SHARES = 5;   // of a frame's

	// The reply, a part for each line of the console: the header, each probe, the slowest frames.
	inline std::string Describe(const Answer& a_answer, const std::function<std::string(std::uint16_t)>& a_name, double a_ticksPerMicrosecond)
	{
		const auto time = [&](std::uint64_t a_ticks) { return Time(static_cast<double>(a_ticks), a_ticksPerMicrosecond); };
		auto       out = std::format("time timed={} rows={} frames={} dropped={} lost={}", a_answer.probes.size(), a_answer.rows, a_answer.framesSeen, a_answer.evidence.dropped,
            a_answer.evidence.lost);
		if (a_answer.probes.empty()) {
			return out + "; no probe is timed (enginetrace time <probe,...>)";
		}
		if (!a_answer.evidence.Whole()) {
			out += "; the ring dropped or lost rows, so these are only the calls still whole in it";
		}
		std::size_t shown = 0;
		for (const auto& f : a_answer.probes) {
			if (shown++ == SHOWN_PROBES) {
				out += std::format("; and {} more probes with less time of their own", a_answer.probes.size() - SHOWN_PROBES);
				break;
			}
			out += std::format("; {} calls={}", a_name(f.probe), f.calls);
			if (f.calls > 0) {
				out += std::format(" total={} own={} avg={} worst={} frame={} tag={:08X}", time(f.total), time(f.own),
					Time(static_cast<double>(f.total) / static_cast<double>(f.calls), a_ticksPerMicrosecond), time(f.worst), f.worstFrame, f.worstTag);
			}
			out += std::format(" unfinished={} cut={}", f.unfinished, f.cut);
		}
		for (const auto& f : a_answer.frames) {
			out += std::format("; slow frame {}: {} from its first row to its last ({} rows)", f.frame, time(f.span), f.rows);
			std::size_t shares = 0;
			for (const auto& s : f.filled) {
				if (shares == SHOWN_SHARES) {
					out += std::format(", and {} more", f.filled.size() - SHOWN_SHARES);
					break;
				}
				out += std::format("{} {} calls={} own={} main={}", shares++ == 0 ? ", of it" : ",", a_name(s.probe), s.calls, time(s.own), time(s.main));
			}
			if (f.filled.empty()) {
				out += ", no timed call finished that began in it";
			}
		}
		return out;
	}

	// The figures of the ring as it is now, for the report. Main thread.
	Answer Read(Core& a_core, std::size_t a_frames = 5);

	// `enginetrace time [status] | time <probe,...> | time off`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);

	// --- in Trace.cpp, which has the stubs --- (main thread)

	// Every probe whose rows are pairs now or were: the timed ones, the wraps, and the frame mark.
	std::vector<Window> Windows();
	// Whether a probe's stub now is a timed one or a wrap's (its rows: extra 0 entered, 1 returned).
	bool Timed(std::size_t a_probe);
	// Puts the probes in timed (one already in is switched to a timed stub), selects them, has the ring keep them, and records. The reply.
	std::string Start(std::span<const std::size_t> a_probes);
	// Switches every timed probe back to the plain stub of its kind. The rows stay. The reply.
	std::string Stop();
}
