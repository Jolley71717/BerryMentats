#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "trace/PapyrusMarks.h"
#include "trace/Piece.h"
#include "trace/Record.h"

// The recording as a timeline that ui.perfetto.dev and chrome://tracing open (docs/ENGINE-TRACE.md, "The timeline"): the
// Trace Event format, JSON. Build is free of the game: rows in, the file's lines out.
namespace Trace::Timeline
{
	// How a probe's rows are drawn.
	enum class Look : std::uint8_t
	{
		kCall,        // a moment on its thread; a slice when its returns were recorded too
		kPaired,      // extra 0 begins and 1 ends (a wrap)
		kMark,        // a moment across the whole height
		kPairedMark,  // a mark that begins and ends (f4mp_frame)
	};

	struct Source
	{
		std::span<const Row>                     rows;  // as Recorder::Take gives them, oldest first
		Evidence                                 evidence;
		double                                   ticksPerMicrosecond = 1.0;
		std::uint32_t                            mainThread = 0;
		std::string_view                         game;
		std::string_view                         version;
		std::function<std::string(const Row&)>   name;
		std::function<Look(std::size_t)>         look;
		std::function<std::string(std::uint64_t)> caller;
	};

	struct Built
	{
		std::vector<std::string> lines;  // of the file; each holds many events, a line each
		std::size_t              threads = 0;
		std::size_t              slices = 0;
		std::size_t              marks = 0;    // moments; a mark that begins and ends is a slice
		std::size_t              frames = 0;
		std::size_t              noEnd = 0;    // begins whose return isn't in the rows
		std::size_t              noBegin = 0;  // returns whose begin isn't
		std::size_t              bytes = 0;
	};

	// a_text as a JSON string's inside. What isn't UTF-8 becomes U+FFFD: one such byte makes the whole file unreadable.
	inline std::string Escape(std::string_view a_text)
	{
		std::string out;
		out.reserve(a_text.size());
		while (!a_text.empty()) {
			const auto length = PapyrusMarks::Utf8Length(a_text);
			const auto c = a_text[0];
			if (length == 0) {
				out += "\\ufffd";
			} else if (c == '"' || c == '\\') {
				out += '\\';
				out += c;
			} else if (static_cast<std::uint8_t>(c) < 0x20) {
				out += std::format("\\u{:04x}", static_cast<unsigned>(c));
			} else {
				out += a_text.substr(0, length);
			}
			a_text.remove_prefix((std::max)(length, std::size_t{ 1 }));
		}
		return out;
	}

	inline Built Build(const Source& a_source)
	{
		constexpr std::size_t   CHUNK = 64 * 1024;  // events gathered in one string, so a full ring isn't 262,144 of them
		constexpr std::uint32_t FRAMES = 1;         // the frames' track: no thread's number, Windows' are multiples of 4
		constexpr std::size_t   NONE = SIZE_MAX;

		const auto rows = a_source.rows;
		Built      out;

		enum class Role : std::uint8_t
		{
			kMoment,
			kBegin,
			kEnd,
			kMatched,  // an end its begin's slice has already
			kNoEnd,
			kNoBegin,
		};
		// A return is a row with extra 1 and no caller. A probe that has one was timed in this recording, whatever its kind.
		const auto isReturn = [](const Row& a_row) { return a_row.extra == 1 && a_row.caller == 0 && a_row.time != 0; };
		std::vector<Look> looks(Probes::CAPACITY, Look::kCall);
		std::vector<bool> timed(Probes::CAPACITY, false);
		for (std::size_t i = 0; i < looks.size(); ++i) {
			looks[i] = a_source.look ? a_source.look(i) : Look::kCall;
		}
		for (const auto& row : rows) {
			if (row.probe < timed.size() && looks[row.probe] == Look::kCall && isReturn(row)) {
				timed[row.probe] = true;
			}
		}
		const auto lookOf = [&](const Row& a_row) { return a_row.probe < looks.size() ? looks[a_row.probe] : Look::kCall; };
		const auto roleOf = [&](const Row& a_row) {
			const auto look = lookOf(a_row);
			if (look == Look::kPaired || look == Look::kPairedMark) {
				return a_row.extra == 0 ? Role::kBegin : a_row.extra == 1 ? Role::kEnd : Role::kMoment;
			}
			if (a_row.probe < timed.size() && timed[a_row.probe]) {
				return isReturn(a_row) ? Role::kEnd : Role::kBegin;
			}
			return Role::kMoment;
		};

		std::uint64_t start = 0;  // the earliest time: rows are in the order they were claimed, not quite the clock's
		for (const auto& row : rows) {
			start = row.time != 0 && (start == 0 || row.time < start) ? row.time : start;
		}

		// First the pairs, thread by thread. An end closes the nearest open begin of its own probe. The begins above that one
		// never returned (an exception went past them, or their rows are missing), so they are moments, as is an end with no
		// begin. Every slice left lies whole inside the one around it.
		struct Thread
		{
			std::uint64_t            last = 0;
			bool                     main = false;
			std::vector<std::size_t> open;
		};
		std::map<std::uint32_t, Thread> threads;
		std::vector<std::uint64_t>      at(rows.size(), 0);  // tenths of a microsecond, never going back on one thread
		std::vector<std::size_t>        end(rows.size(), NONE);
		std::vector<Role>               roles(rows.size(), Role::kMoment);
		for (std::size_t i = 0; i < rows.size(); ++i) {
			const auto& row = rows[i];
			auto&       thread = threads[row.thread];
			thread.main = thread.main || row.main || row.thread == a_source.mainThread;
			const auto tenths = row.time == 0 ? 0 : static_cast<std::uint64_t>(static_cast<double>(row.time - start) * 10.0 / a_source.ticksPerMicrosecond);
			thread.last = (std::max)(thread.last, tenths);
			at[i] = thread.last;
			roles[i] = roleOf(row);
			if (roles[i] == Role::kBegin) {
				thread.open.push_back(i);
			} else if (roles[i] == Role::kEnd) {
				const auto begin = std::find_if(thread.open.rbegin(), thread.open.rend(), [&](std::size_t a_open) { return rows[a_open].probe == row.probe; });
				if (begin == thread.open.rend()) {
					roles[i] = Role::kNoBegin;
					++out.noBegin;
					continue;
				}
				end[*begin] = i;
				roles[i] = Role::kMatched;
				thread.open.erase(std::prev(begin.base()), thread.open.end());
			}
		}
		for (std::size_t i = 0; i < rows.size(); ++i) {
			if (roles[i] == Role::kBegin && end[i] == NONE) {
				roles[i] = Role::kNoEnd;
				++out.noEnd;
			}
		}
		out.threads = threads.size();

		std::string chunk;
		bool        first = true;
		const auto  flush = [&] {
			out.bytes += chunk.size() + 1;
			out.lines.push_back(std::move(chunk));
			chunk = {};
		};
		// Before each event: the comma after the one before it, and a new line.
		const auto next = [&]() -> std::string& {
			if (!first) {
				chunk += ',';
				if (chunk.size() >= CHUNK) {
					flush();
				} else {
					chunk += '\n';
				}
			}
			first = false;
			return chunk;
		};
		const auto time = [](std::uint64_t a_tenths) { return std::format("{}.{}", a_tenths / 10, a_tenths % 10); };

		chunk = std::format("{{\"displayTimeUnit\":\"ms\",\"otherData\":{{\"game\":\"{}\",\"version\":\"{}\",\"rows\":{},\"dropped\":{},\"lost\":{},\"whole\":{}}},\"traceEvents\":[",
			Escape(a_source.game), Escape(a_source.version), rows.size(), a_source.evidence.dropped, a_source.evidence.lost, a_source.evidence.Whole());
		flush();
		next() += std::format("{{\"name\":\"process_name\",\"ph\":\"M\",\"pid\":1,\"args\":{{\"name\":\"{}\"}}}}", Escape(a_source.game));
		const auto track = [&](std::uint32_t a_thread, std::string_view a_name, int a_order) {
			next() += std::format("{{\"name\":\"thread_name\",\"ph\":\"M\",\"pid\":1,\"tid\":{},\"args\":{{\"name\":\"{}\"}}}}", a_thread, a_name);
			next() += std::format("{{\"name\":\"thread_sort_index\",\"ph\":\"M\",\"pid\":1,\"tid\":{},\"args\":{{\"sort_index\":{}}}}}", a_thread, a_order);
		};
		if (!rows.empty()) {
			track(FRAMES, "frames", 0);
		}
		for (const auto& [id, thread] : threads) {
			track(id, thread.main ? std::string{ "main" } : std::format("thread {}", id), thread.main ? 1 : 2);
		}
		if (!a_source.evidence.Whole()) {
			next() += std::format("{{\"name\":\"rows missing: dropped={} lost={}\",\"cat\":\"mark\",\"ph\":\"i\",\"s\":\"g\",\"ts\":0,\"pid\":1,\"tid\":{}}}", a_source.evidence.dropped,
				a_source.evidence.lost, FRAMES);
		}

		// The frames, each from its first row to the next one's. A thread that read the count just before it went up can bring
		// a row of the frame before: only a higher number is a new frame.
		std::optional<std::uint32_t> frame;
		std::uint64_t                began = 0, latest = 0;
		const auto                   closeFrame = [&](std::uint64_t a_end) {
			next() += std::format("{{\"name\":\"frame {}\",\"ph\":\"X\",\"ts\":{},\"dur\":{},\"pid\":1,\"tid\":{}}}", *frame, time(began), time(a_end - began), FRAMES);
			++out.frames;
		};
		for (std::size_t i = 0; i < rows.size(); ++i) {
			latest = (std::max)(latest, at[i]);
			if (!frame || rows[i].frame > *frame) {
				if (frame) {
					closeFrame(latest);
				}
				frame = rows[i].frame;
				began = latest;
			}
		}
		if (frame) {
			closeFrame(latest);
		}

		for (std::size_t i = 0; i < rows.size(); ++i) {
			if (roles[i] == Role::kMatched) {
				continue;
			}
			const auto& row = rows[i];
			const auto  look = lookOf(row);
			const bool  mark = look == Look::kMark || look == Look::kPairedMark;
			auto        name = a_source.name ? a_source.name(row) : std::string{};
			auto&       to = next();
			std::format_to(std::back_inserter(to), "{{\"name\":\"{}\",", Escape(name.empty() ? std::string_view{ "?" } : std::string_view{ name }));
			if (mark) {
				to += "\"cat\":\"mark\",";
			}
			if (end[i] != NONE) {
				std::format_to(std::back_inserter(to), "\"ph\":\"X\",\"ts\":{},\"dur\":{}", time(at[i]), time(at[end[i]] - at[i]));
				++out.slices;
			} else {
				std::format_to(std::back_inserter(to), "\"ph\":\"i\",\"s\":\"{}\",\"ts\":{}", mark ? 'g' : 't', time(at[i]));
				out.marks += mark ? 1 : 0;
			}
			std::format_to(std::back_inserter(to), ",\"pid\":1,\"tid\":{},\"args\":{{\"frame\":{},\"tag\":\"{:08X}\",\"extra\":{}", row.thread, row.frame, row.tag, row.extra);
			if (row.caller != 0 && a_source.caller) {
				std::format_to(std::back_inserter(to), ",\"caller\":\"{}\"", Escape(a_source.caller(row.caller)));
			}
			if (mark) {
				std::format_to(std::back_inserter(to), ",\"thread\":{}", row.thread);  // drawn across them all, so its own is said
			}
			if (roles[i] == Role::kNoEnd) {
				to += ",\"return\":\"not in the rows\"";
			} else if (roles[i] == Role::kNoBegin) {
				to += ",\"begin\":\"not in the rows\"";
			}
			to += "}}";
		}
		chunk += "\n]}";
		flush();
		return out;
	}

	// `enginetrace timeline`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
