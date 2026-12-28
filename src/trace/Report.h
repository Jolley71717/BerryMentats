#pragma once

#include "trace/Piece.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A recording as a readable page and as JSON, alone or beside an earlier one (docs/PIECES.md, docs/ENGINE-TRACE.md "The
// report"). Data is the whole of it: Gather fills it from the recorder, ToJson writes it, FromJson reads one back, Compare
// puts an earlier one beside it, and ToHtml makes the page from it and nothing else. All of it is free of the game.
//
// A struct's Fields names its members once, for the writer and the reader both. An optional member with nothing in it isn't
// written, and may be missing; any other must be there. A key this build doesn't know is passed over, so a later build may add
// optional ones; what changes a key's meaning takes a new FORMAT.
//
// The sections other pieces fill (times, flags, crash, names, hooks) are optional members: Gather leaves them empty.
namespace Trace::Report
{
	inline constexpr std::string_view KIND = "enginetrace-report";  // the JSON's `kind`, which says whose file it is
	inline constexpr std::uint32_t    FORMAT = 1;
	inline constexpr std::size_t      LAST_ROWS = 300;  // of the ring's newest
	inline constexpr std::size_t      MOST = 12;        // threads and callers named for each probe, the busiest first
	inline constexpr std::uint64_t    FEW = 20;         // fewer calls than this in both recordings: listed last, chance moves them much

	// A form ID or another tag: eight hex digits in the JSON, as in the CSV.
	struct Hex
	{
		std::uint32_t value = 0;
		bool          operator==(const Hex&) const = default;
	};

	struct ThreadRows
	{
		static constexpr bool RECORD = true;

		std::uint32_t thread = 0;
		bool          main = false;
		std::uint64_t rows = 0;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("thread", a_s.thread);
			a_io("main", a_s.main);
			a_io("rows", a_s.rows);
		}
		bool operator==(const ThreadRows&) const = default;
	};

	struct CallerRows
	{
		static constexpr bool RECORD = true;

		std::string   from;  // Modules.h's Describe: +RVA in the game, Some.dll+RVA in a DLL
		std::uint64_t rows = 0;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("from", a_s.from);
			a_io("rows", a_s.rows);
		}
		bool operator==(const CallerRows&) const = default;
	};

	struct Probe
	{
		static constexpr bool RECORD = true;

		std::string   name;
		std::string   kind;   // entry, call, slot, wrap, mark
		std::string   where;  // id=N +RVA
		std::string   state;  // on, idle, off, refused
		bool          both = false;  // counted as it is entered and again as it returns: two for each call
		bool          form = false;  // its tag is a form ID
		// Of every call since the last `clear`:
		std::uint64_t                calls = 0;
		std::uint64_t                main = 0;
		std::uint64_t                other = 0;
		std::uint64_t                filtered = 0;
		std::optional<std::uint32_t> firstFrame;
		std::optional<std::uint32_t> lastFrame;
		std::uint32_t                threads = 0;
		bool                         moreThreads = false;
		// Of the rows still held:
		std::uint64_t           rows = 0;
		std::vector<ThreadRows> byThread;     // MOST at most
		std::uint64_t           callers = 0;  // the different places it was called from
		std::vector<CallerRows> byCaller;     // MOST at most

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("name", a_s.name);
			a_io("kind", a_s.kind);
			a_io("where", a_s.where);
			a_io("state", a_s.state);
			a_io("countsReturns", a_s.both);
			a_io("tagIsForm", a_s.form);
			a_io("calls", a_s.calls);
			a_io("mainThread", a_s.main);
			a_io("otherThreads", a_s.other);
			a_io("filtered", a_s.filtered);
			a_io("firstFrame", a_s.firstFrame);
			a_io("lastFrame", a_s.lastFrame);
			a_io("threads", a_s.threads);
			a_io("moreThreads", a_s.moreThreads);
			a_io("rows", a_s.rows);
			a_io("rowsByThread", a_s.byThread);
			a_io("callers", a_s.callers);
			a_io("rowsByCaller", a_s.byCaller);
		}
		bool operator==(const Probe&) const = default;

		// Whether its figures say anything: it was recorded. One that is off or refused was not called 0 times.
		[[nodiscard]] bool Measured() const { return state == "on" || calls != 0; }
	};

	struct RowLine
	{
		static constexpr bool RECORD = true;

		std::uint64_t seq = 0;
		std::uint32_t frame = 0;
		std::uint64_t us = 0;  // since the oldest row held, as in the CSV
		std::string   probe;
		std::uint32_t thread = 0;
		bool          main = false;
		Hex           tag;
		std::uint32_t extra = 0;
		std::string   caller;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("seq", a_s.seq);
			a_io("frame", a_s.frame);
			a_io("us", a_s.us);
			a_io("probe", a_s.probe);
			a_io("thread", a_s.thread);
			a_io("main", a_s.main);
			a_io("tag", a_s.tag);
			a_io("extra", a_s.extra);
			a_io("caller", a_s.caller);
		}
		bool operator==(const RowLine&) const = default;
	};

	// --- the sections other pieces fill ---

	struct Time  // Timing
	{
		static constexpr bool RECORD = true;

		std::string                  probe;
		std::uint64_t                calls = 0;  // that returned
		double                       totalUs = 0;
		double                       ownUs = 0;  // without the timed functions it called
		double                       averageUs = 0;
		double                       worstUs = 0;
		std::optional<std::uint32_t> worstFrame;
		std::uint64_t                neverReturned = 0;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("probe", a_s.probe);
			a_io("calls", a_s.calls);
			a_io("totalUs", a_s.totalUs);
			a_io("ownUs", a_s.ownUs);
			a_io("averageUs", a_s.averageUs);
			a_io("worstUs", a_s.worstUs);
			a_io("worstFrame", a_s.worstFrame);
			a_io("neverReturned", a_s.neverReturned);
		}
		bool operator==(const Time&) const = default;
	};

	struct Flag  // Threads
	{
		static constexpr bool RECORD = true;

		std::string                  probe;
		std::string                  what;  // in words
		std::uint64_t                count = 0;
		std::optional<std::uint32_t> frame;  // of the first one, with its thread and caller
		std::optional<std::uint32_t> thread;
		std::optional<std::string>   caller;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("probe", a_s.probe);
			a_io("what", a_s.what);
			a_io("count", a_s.count);
			a_io("frame", a_s.frame);
			a_io("thread", a_s.thread);
			a_io("caller", a_s.caller);
		}
		bool operator==(const Flag&) const = default;
	};

	struct Crash  // CrashTail
	{
		static constexpr bool RECORD = true;

		std::string              what;   // in words: the exception and where
		std::vector<std::string> stack;  // whose code, as Modules.h describes it
		std::vector<RowLine>     rows;   // the last before it

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("what", a_s.what);
			a_io("stack", a_s.stack);
			a_io("rows", a_s.rows);
		}
		bool operator==(const Crash&) const = default;
	};

	struct FormName  // FormNames
	{
		static constexpr bool RECORD = true;

		Hex         id;
		std::string name;
		std::string kind;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("id", a_s.id);
			a_io("name", a_s.name);
			a_io("kind", a_s.kind);
		}
		bool operator==(const FormName&) const = default;
	};

	struct Hook  // Hooks
	{
		static constexpr bool RECORD = true;

		std::string where;  // +RVA, or id=N +RVA
		std::string name;   // the function's, or empty
		std::string how;    // a jump at its start, a call, a vtable slot
		std::string by;     // the DLL it leads into

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("where", a_s.where);
			a_io("name", a_s.name);
			a_io("how", a_s.how);
			a_io("by", a_s.by);
		}
		bool operator==(const Hook&) const = default;
	};

	// --- beside an earlier recording ---

	// A figure of the whole recording. One of the two is missing when that recording doesn't have it.
	struct Figure
	{
		static constexpr bool RECORD = true;

		std::string           name;
		std::optional<double> now;
		std::optional<double> before;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("name", a_s.name);
			a_io("now", a_s.now);
			a_io("before", a_s.before);
		}
		bool operator==(const Figure&) const = default;
	};

	// A probe recorded in both.
	struct Difference
	{
		static constexpr bool RECORD = true;

		std::string           name;
		std::optional<double> times;  // the calls a frame now, as a multiple of the earlier (none: one of them is 0)
		bool                  few = false;
		std::vector<Figure>   figures;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("name", a_s.name);
			a_io("times", a_s.times);
			a_io("few", a_s.few);
			a_io("figures", a_s.figures);
		}
		bool operator==(const Difference&) const = default;
	};

	struct Comparison
	{
		static constexpr bool RECORD = true;

		std::string              file;  // the earlier one's name
		std::string              written;
		std::string              game;
		std::string              version;
		std::string              filter;
		std::vector<Figure>      figures;
		std::vector<Difference>  probes;  // the biggest difference first
		std::vector<std::string> onlyNow;
		std::vector<std::string> onlyBefore;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("file", a_s.file);
			a_io("written", a_s.written);
			a_io("game", a_s.game);
			a_io("version", a_s.version);
			a_io("filter", a_s.filter);
			a_io("figures", a_s.figures);
			a_io("probes", a_s.probes);
			a_io("onlyNow", a_s.onlyNow);
			a_io("onlyBefore", a_s.onlyBefore);
		}
		bool operator==(const Comparison&) const = default;
	};

	// --- the whole ---

	struct Data
	{
		static constexpr bool RECORD = true;

		std::string   written;  // when, UTC
		std::string   game;
		std::string   version;  // the game's
		std::string   filter;   // all, players, or one form ID
		bool          recording = false;  // still on as this was made
		// The frames the counted calls came in, from the first call since the last `clear` to the last.
		std::optional<std::uint32_t> firstFrame;
		std::optional<std::uint32_t> lastFrame;
		// The ring.
		std::uint64_t                rows = 0;  // held
		std::uint64_t                capacity = 0;
		std::uint64_t                dropped = 0;
		std::uint64_t                lost = 0;
		std::optional<std::uint32_t> rowsFirstFrame;
		std::optional<std::uint32_t> rowsLastFrame;
		std::uint64_t                rowsUs = 0;  // from the oldest row's time to the newest's

		std::vector<Probe>   probes;
		std::vector<RowLine> last;  // LAST_ROWS at most, oldest first

		std::optional<std::vector<Time>>     times;
		std::optional<std::vector<Flag>>     flags;
		std::optional<Crash>                 crash;
		std::optional<std::vector<FormName>> names;
		std::optional<std::vector<Hook>>     hooks;

		std::optional<Comparison> comparison;

		static void Fields(auto& a_s, auto&& a_io)
		{
			a_io("written", a_s.written);
			a_io("game", a_s.game);
			a_io("version", a_s.version);
			a_io("filter", a_s.filter);
			a_io("recording", a_s.recording);
			a_io("firstFrame", a_s.firstFrame);
			a_io("lastFrame", a_s.lastFrame);
			a_io("rows", a_s.rows);
			a_io("rowsCapacity", a_s.capacity);
			a_io("rowsDropped", a_s.dropped);
			a_io("rowsLost", a_s.lost);
			a_io("rowsFirstFrame", a_s.rowsFirstFrame);
			a_io("rowsLastFrame", a_s.rowsLastFrame);
			a_io("rowsUs", a_s.rowsUs);
			a_io("comparison", a_s.comparison);
			a_io("crash", a_s.crash);
			a_io("probes", a_s.probes);
			a_io("times", a_s.times);
			a_io("threadFlags", a_s.flags);
			a_io("hooks", a_s.hooks);
			a_io("formNames", a_s.names);
			a_io("lastRows", a_s.last);
		}
		bool operator==(const Data&) const = default;

		// How many frames the counts cover: 0 when nothing was called.
		[[nodiscard]] std::uint64_t Frames() const;

		// Drawn frames a second, by the rows' own times, or nothing when they can't say.
		[[nodiscard]] std::optional<double> FramesPerSecond() const;

		// a_count of the calls as a rate. A second's only when the rows held cover the frames counted (nearly all of them):
		// the counts have no clock of their own, and a ring gone round has only the end of the recording.
		[[nodiscard]] std::optional<double> PerFrame(std::uint64_t a_count) const;
		[[nodiscard]] std::optional<double> PerSecond(std::uint64_t a_count) const;
	};

	Data Gather(Core& a_core, std::string a_written);

	std::string ToJson(const Data& a_data);

	// Nothing, and a_error why, for a text that isn't JSON, isn't one of these reports, or is one of another format.
	std::optional<Data> FromJson(std::string_view a_text, std::string& a_error);

	// a_file: the earlier one's name, for the page.
	Comparison Compare(const Data& a_now, const Data& a_before, std::string_view a_file);

	std::string ToHtml(const Data& a_data);

	// The sections of the other pieces: the times, the thread flags, what other DLLs changed, and with `names on` the forms'
	// names (ReportSections.cpp, which needs the running game). Main thread.
	void Fill(Core& a_core, Data& a_data);

	// `enginetrace report ...`: a_words[0] is the word itself. a_fill adds to what Gather has. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words, void (*a_fill)(Core&, Data&) = nullptr);
}
