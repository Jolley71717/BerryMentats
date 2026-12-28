#pragma once

#include "trace/Piece.h"
#include "trace/Probes.h"
#include "trace/Record.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Which threads run each probed function, and the calls that break what is expected of them (docs/PIECES.md). A hook that
// acts only on the main thread does nothing in a function the game runs from a job thread: this says so by itself, and
// can be told what should hold (`threads expect`). Two sources:
// - Watch, counted as each call comes, for every selected probe whether or not its calls go to the ring: the calls each
//   thread made and the calls that broke an expectation. It never loses one.
// - the ring's rows: what ran at once, or in the same frame.
// All but the functions at the end is free of the game and of Windows, for the unit tests.
namespace Trace::Threads
{
	enum class Expect : std::uint8_t
	{
		kNone,
		kMain,   // the main thread only
		kOther,  // never the main thread
		kOne,    // a single thread, whichever came first
	};

	constexpr std::string_view NameOf(Expect a_expect)
	{
		switch (a_expect) {
		case Expect::kNone:
			return "none";
		case Expect::kMain:
			return "main";
		case Expect::kOther:
			return "other";
		case Expect::kOne:
			return "one";
		}
		return "?";
	}

	constexpr std::optional<Expect> ParseExpect(std::string_view a_word)
	{
		for (const auto e : { Expect::kMain, Expect::kOther, Expect::kOne }) {
			if (NameOf(e) == a_word) {
				return e;
			}
		}
		return std::nullopt;
	}

	// One thread's calls of a probe.
	struct ThreadCalls
	{
		std::uint32_t thread = 0;
		bool          main = false;
		std::uint64_t calls = 0;
	};

	// A call that broke an expectation.
	struct Break
	{
		std::uint32_t frame = 0;
		std::uint32_t thread = 0;
		bool          main = false;
		std::uint64_t caller = 0;  // its return address
		std::uint64_t time = 0;    // Row::time's clock
	};

	// What came of a probe's expectation, since it was set or the trace last cleared.
	struct Judged
	{
		Expect             expect = Expect::kNone;
		std::uint64_t      calls = 0;
		std::uint64_t      broke = 0;
		std::uint32_t      one = 0;    // kOne: the thread that came first (0: none yet)
		std::uint64_t      since = 0;  // when it was set, on Row::time's clock
		std::vector<Break> first;      // the first breaks, in order
	};

	// The calls each thread made of each probe, and the expectations. Note runs inside the engine's functions on any
	// thread: atomics only, no lock, no allocation. The rest is the main thread's.
	//
	// An expectation has a generation (its rule word), and so have its counts: a call judged by a rule that was replaced
	// meanwhile finds another generation in the count and leaves it alone, so no old break fails a new expectation.
	class Watch
	{
	public:
		static constexpr std::size_t SLOTS = 8;  // threads counted by name, beside the main one; the rest are counted together
		static constexpr std::size_t FIRST = 4;  // breaks kept whole; the rest are only counted

		void Note(std::size_t a_probe, std::uint32_t a_frame, std::uint32_t a_thread, bool a_main, std::uint64_t a_caller, std::uint64_t a_time) noexcept
		{
			if (a_probe >= Probes::CAPACITY) {
				return;
			}
			auto& p = probes[a_probe];
			Count(p, a_thread, a_main);
			const auto rule = p.rule.load(std::memory_order_acquire);
			const auto expect = static_cast<Expect>(rule & 0xFF);
			if (expect == Expect::kNone) {
				return;
			}
			const std::uint64_t generation = rule >> 8;
			if (!Bump(p.judged, generation) || Holds(p, expect, generation, a_thread, a_main)) {
				return;
			}
			const auto n = Bump(p.broke, generation);
			if (!n || *n >= FIRST) {
				return;
			}
			auto& kept = p.first[static_cast<std::size_t>(*n)];
			kept.frame.store(a_frame, std::memory_order_relaxed);
			kept.thread.store(a_thread, std::memory_order_relaxed);
			kept.main.store(a_main, std::memory_order_relaxed);
			kept.caller.store(a_caller, std::memory_order_relaxed);
			kept.time.store(a_time, std::memory_order_relaxed);
			kept.ready.store(rule >> 8, std::memory_order_release);
			if (*n == 0) {
				pending.store(true, std::memory_order_release);
			}
		}

		// What a_probe is expected to do from now on (kNone: nothing), its counts from 0.
		void Set(std::size_t a_probe, Expect a_expect, std::uint64_t a_now)
		{
			auto& p = probes[a_probe];
			auto  generation = ((p.rule.load(std::memory_order_relaxed) >> 8) + 1) & 0xFFFF;
			if (generation == 0) {
				generation = 1;  // 0 is a break's slot with nothing in it
			}
			// The counts first: a call still judging by the old rule finds the new generation there and stops.
			p.judged.store(std::uint64_t{ generation } << NUMBER_BITS, std::memory_order_relaxed);
			p.broke.store(std::uint64_t{ generation } << NUMBER_BITS, std::memory_order_relaxed);
			p.owner.store(std::uint64_t{ generation } << 32, std::memory_order_relaxed);
			for (auto& kept : p.first) {
				kept.ready.store(0, std::memory_order_relaxed);
			}
			p.since = a_now;
			p.rule.store((generation << 8) | static_cast<std::uint32_t>(a_expect), std::memory_order_release);
		}

		[[nodiscard]] Expect Expected(std::size_t a_probe) const { return static_cast<Expect>(probes[a_probe].rule.load(std::memory_order_relaxed) & 0xFF); }

		// Every count gone, the expectations kept and judged afresh (a call that races the clear may keep a part of itself).
		void Clear(std::uint64_t a_now)
		{
			for (std::size_t i = 0; i < probes.size(); ++i) {
				auto& p = probes[i];
				p.main.store(0, std::memory_order_relaxed);
				p.more.store(0, std::memory_order_relaxed);
				for (auto& s : p.slots) {
					s.calls.store(0, std::memory_order_relaxed);
					s.thread.store(0, std::memory_order_relaxed);
				}
				if (Expected(i) != Expect::kNone) {
					Set(i, Expected(i), a_now);
				}
			}
		}

		// No expectation left; how many there were.
		std::size_t Forget()
		{
			std::size_t had = 0;
			for (std::size_t i = 0; i < probes.size(); ++i) {
				if (Expected(i) != Expect::kNone) {
					Set(i, Expect::kNone, 0);
					++had;
				}
			}
			return had;
		}

		// A probe's calls by thread, most first; a_more: the calls of the threads past SLOTS.
		[[nodiscard]] std::vector<ThreadCalls> CallsOf(std::size_t a_probe, std::uint32_t a_mainThread, std::uint64_t& a_more) const
		{
			const auto&              p = probes[a_probe];
			std::vector<ThreadCalls> out;
			if (const auto n = p.main.load(std::memory_order_relaxed)) {
				out.push_back({ .thread = a_mainThread, .main = true, .calls = n });
			}
			for (const auto& s : p.slots) {
				if (const auto n = s.calls.load(std::memory_order_relaxed)) {
					out.push_back({ .thread = s.thread.load(std::memory_order_relaxed), .main = false, .calls = n });
				}
			}
			std::ranges::stable_sort(out, std::ranges::greater{}, &ThreadCalls::calls);
			a_more = p.more.load(std::memory_order_relaxed);
			return out;
		}

		// What came of a probe's expectation, or nothing when it has none.
		[[nodiscard]] std::optional<Judged> Read(std::size_t a_probe) const
		{
			const auto& p = probes[a_probe];
			if (Expected(a_probe) == Expect::kNone) {
				return std::nullopt;
			}
			Judged out{ .expect = Expected(a_probe), .calls = p.judged.load(std::memory_order_relaxed) & NUMBER, .broke = p.broke.load(std::memory_order_relaxed) & NUMBER,
				.one = static_cast<std::uint32_t>(p.owner.load(std::memory_order_relaxed)), .since = p.since };
			for (std::size_t n = 0; n < FIRST; ++n) {
				if (const auto kept = KeptOf(p, n)) {
					out.first.push_back(*kept);
				}
			}
			return out;
		}

		// The probes that broke their expectation for the first time since the last call, with that break. One relaxed read
		// when there are none, so it can be asked every frame.
		[[nodiscard]] std::vector<std::pair<std::size_t, Break>> NewBreaks()
		{
			std::vector<std::pair<std::size_t, Break>> out;
			if (!pending.load(std::memory_order_relaxed) || !pending.exchange(false, std::memory_order_acquire)) {
				return out;
			}
			for (std::size_t i = 0; i < probes.size(); ++i) {
				const auto generation = probes[i].rule.load(std::memory_order_relaxed) >> 8;
				if (told[i] == generation || Expected(i) == Expect::kNone) {
					continue;
				}
				if (const auto kept = KeptOf(probes[i], 0)) {
					told[i] = generation;
					out.emplace_back(i, *kept);
				}
			}
			return out;
		}

	private:
		static constexpr unsigned      NUMBER_BITS = 48;
		static constexpr std::uint64_t NUMBER = (std::uint64_t{ 1 } << NUMBER_BITS) - 1;

		struct Slot
		{
			std::atomic<std::uint32_t> thread{ 0 };
			std::atomic<std::uint64_t> calls{ 0 };
		};

		struct Kept
		{
			std::atomic<std::uint32_t> ready{ 0 };  // the generation it broke, once its fields are written
			std::atomic<std::uint32_t> frame{ 0 };
			std::atomic<std::uint32_t> thread{ 0 };
			std::atomic<bool>          main{ false };
			std::atomic<std::uint64_t> caller{ 0 };
			std::atomic<std::uint64_t> time{ 0 };
		};

		struct Probe
		{
			std::atomic<std::uint64_t> main{ 0 };
			std::array<Slot, SLOTS>    slots{};
			std::atomic<std::uint64_t> more{ 0 };
			std::atomic<std::uint32_t> rule{ 0 };    // the generation (16 bits) << 8 | the Expect
			std::atomic<std::uint64_t> judged{ 0 };  // the generation << 48 | the calls judged
			std::atomic<std::uint64_t> broke{ 0 };   // likewise, the breaks
			std::atomic<std::uint64_t> owner{ 0 };   // kOne: the generation << 32 | the thread that came first
			std::array<Kept, FIRST>    first{};
			std::uint64_t              since = 0;  // main thread
		};

		static void Count(Probe& a_p, std::uint32_t a_thread, bool a_main) noexcept
		{
			if (a_main) {
				a_p.main.fetch_add(1, std::memory_order_relaxed);
				return;
			}
			for (auto& s : a_p.slots) {
				auto seen = s.thread.load(std::memory_order_relaxed);
				if (seen == 0 && s.thread.compare_exchange_strong(seen, a_thread, std::memory_order_relaxed)) {
					seen = a_thread;
				}
				if (seen == a_thread) {
					s.calls.fetch_add(1, std::memory_order_relaxed);
					return;
				}
			}
			a_p.more.fetch_add(1, std::memory_order_relaxed);
		}

		// One more in a count of this generation: what it was before, or nothing when it is another generation's by now.
		static std::optional<std::uint64_t> Bump(std::atomic<std::uint64_t>& a_count, std::uint64_t a_generation) noexcept
		{
			auto now = a_count.load(std::memory_order_relaxed);
			do {
				if (now >> NUMBER_BITS != a_generation) {
					return std::nullopt;
				}
			} while (!a_count.compare_exchange_weak(now, now + 1, std::memory_order_relaxed));
			return now & NUMBER;
		}

		static bool Holds(Probe& a_p, Expect a_expect, std::uint64_t a_generation, std::uint32_t a_thread, bool a_main) noexcept
		{
			if (a_expect == Expect::kMain) {
				return a_main;
			}
			if (a_expect == Expect::kOther) {
				return !a_main;
			}
			const auto nobody = a_generation << 32;
			const auto mine = nobody | a_thread;
			auto       owner = nobody;
			return a_p.owner.load(std::memory_order_relaxed) == mine || a_p.owner.compare_exchange_strong(owner, mine, std::memory_order_relaxed) || owner == mine;
		}

		static std::optional<Break> KeptOf(const Probe& a_p, std::size_t a_n)
		{
			const auto& kept = a_p.first[a_n];
			const auto  ready = kept.ready.load(std::memory_order_acquire);
			if (ready == 0 || ready != a_p.rule.load(std::memory_order_relaxed) >> 8) {
				return std::nullopt;
			}
			return Break{ .frame = kept.frame.load(std::memory_order_relaxed), .thread = kept.thread.load(std::memory_order_relaxed), .main = kept.main.load(std::memory_order_relaxed),
				.caller = kept.caller.load(std::memory_order_relaxed), .time = kept.time.load(std::memory_order_relaxed) };
		}

		std::array<Probe, Probes::CAPACITY>         probes{};
		std::atomic<bool>                           pending{ false };  // a first break nobody was told of
		std::array<std::uint32_t, Probes::CAPACITY> told{};            // main thread: the generation whose first break was told
	};

	// --- what the rows say ---

	constexpr bool IsMark(std::size_t a_probe) { return a_probe < Probes::COUNT && Probes::PROBES[a_probe].kind == Probes::Kind::kMark; }

	// The row a wrap or a timed probe writes as its function returns: no caller, extra 1. A call's own row has a caller.
	constexpr bool IsReturn(const Row& a_row) { return a_row.caller == 0 && a_row.extra == 1 && !IsMark(a_row.probe); }

	// What a probe's rows say of threads together.
	struct Together
	{
		std::uint64_t                rows = 0;    // its calls in the ring
		std::uint64_t                whole = 0;   // of them, those whose return is there too
		std::uint64_t                atOnce = 0;  // of the whole ones, those that began while another thread was inside
		std::size_t                  most = 0;    // the most threads inside at once, when more than one
		std::uint64_t                frames = 0;  // the frames it ran in
		std::uint64_t                shared = 0;  // of them, those where more than one thread ran it
		std::optional<std::uint32_t> first;       // the first frame of atOnce, or without whole calls of shared
	};

	// By probe number, a_probed of them. A call is inside from its row to the return's on the same thread; one whose return
	// isn't in the ring (still inside, or left by an exception) is not taken for one that never ends.
	inline std::vector<Together> TogetherOf(std::span<const Row> a_rows, std::size_t a_probed)
	{
		struct Call
		{
			std::uint64_t begin = 0;
			std::uint64_t end = 0;
			std::uint32_t thread = 0;
			std::uint32_t frame = 0;
		};
		struct InFrame
		{
			std::uint32_t thread = 0;
			bool          shared = false;
		};
		std::vector<Together>                                out(a_probed);
		std::vector<std::vector<Call>>                       calls(a_probed);
		std::unordered_map<std::uint64_t, std::vector<Call>> open;    // by probe and thread: the calls not returned yet, innermost last
		std::unordered_map<std::uint64_t, InFrame>           frames;  // by probe and frame
		std::vector<std::optional<std::uint32_t>>            firstShared(a_probed);
		const auto key = [](const Row& a_row, std::uint32_t a_second) { return std::uint64_t{ a_row.probe } << 32 | a_second; };
		for (const auto& row : a_rows) {
			if (row.probe >= a_probed) {
				continue;
			}
			if (IsReturn(row)) {
				const auto at = open.find(key(row, row.thread));
				if (at != open.end() && !at->second.empty()) {
					auto call = at->second.back();
					at->second.pop_back();
					call.end = row.seq;
					calls[row.probe].push_back(call);
				}
				continue;
			}
			++out[row.probe].rows;
			open[key(row, row.thread)].push_back({ .begin = row.seq, .thread = row.thread, .frame = row.frame });
			const auto [at, fresh] = frames.try_emplace(key(row, row.frame), InFrame{ .thread = row.thread });
			if (fresh) {
				++out[row.probe].frames;
			} else if (!at->second.shared && at->second.thread != row.thread) {
				at->second.shared = true;
				++out[row.probe].shared;
				auto& first = firstShared[row.probe];
				first = first ? (std::min)(*first, row.frame) : row.frame;
			}
		}
		for (std::size_t i = 0; i < a_probed; ++i) {
			auto& t = out[i];
			t.whole = calls[i].size();
			if (calls[i].empty()) {
				t.first = firstShared[i];
				continue;
			}
			std::ranges::sort(calls[i], {}, &Call::begin);
			std::vector<Call> inside;
			for (const auto& call : calls[i]) {
				std::erase_if(inside, [&](const Call& a_other) { return a_other.end < call.begin; });
				std::vector<std::uint32_t> others;
				for (const auto& other : inside) {
					if (other.thread != call.thread && std::ranges::find(others, other.thread) == others.end()) {
						others.push_back(other.thread);
					}
				}
				if (!others.empty()) {
					++t.atOnce;
					t.most = (std::max)(t.most, others.size() + 1);
					if (!t.first) {
						t.first = call.frame;
					}
				}
				inside.push_back(call);
			}
		}
		return out;
	}

	// --- a probe's threads, and what is unusual in them ---

	struct ProbeThreads
	{
		std::size_t              probe = 0;
		std::string              name;
		std::string              state;    // Core::StateOf: on, idle, off, refused
		std::string              stacked;  // whose hook it sits on ("SomeMod.dll's hook"), or empty
		std::vector<ThreadCalls> threads;  // most first
		std::uint64_t            more = 0;  // the calls of threads not named (none of them the main one)
		Together                 together;
		std::optional<Judged>    judged;

		[[nodiscard]] std::uint64_t Calls() const
		{
			auto out = more;
			for (const auto& t : threads) {
				out += t.calls;
			}
			return out;
		}

		[[nodiscard]] std::uint64_t Other() const
		{
			auto out = more;
			for (const auto& t : threads) {
				out += t.main ? 0 : t.calls;
			}
			return out;
		}
	};

	// Worst first: the order they are listed in.
	enum class FlagKind : std::uint8_t
	{
		kBroke,      // calls that broke its expectation
		kHook,       // another DLL's hook on it, and it runs off the main thread
		kAtOnce,     // two threads inside at once
		kSometimes,  // mostly one thread, sometimes another
		kSameFrame,  // several threads in one frame, with no returns to say whether at once
		kOffMain,    // runs off the main thread
	};

	struct Flag
	{
		FlagKind    kind = FlagKind::kOffMain;
		std::size_t probe = 0;
		std::string name;  // the probe's
		std::string text;
	};

	// A part of a whole as a percentage.
	inline std::string Share(std::uint64_t a_part, std::uint64_t a_whole)
	{
		if (a_whole == 0) {
			return "0%";
		}
		if (a_part == a_whole) {
			return "100%";
		}
		// Neither a part that is there nor one that is missing is rounded away.
		const auto percent = 100.0 * static_cast<double>(a_part) / static_cast<double>(a_whole);
		if (a_part != 0 && percent < 0.1) {
			return "<0.1%";
		}
		return percent > 99.9 ? std::string{ ">99.9%" } : std::format("{:.1f}%", percent);
	}

	inline std::string ThreadName(std::uint32_t a_thread, bool a_main) { return a_main ? std::string{ "main" } : std::format("thread {}", a_thread); }

	// A probe's flags. That it runs off the main thread is left out where a worse one has said it already.
	inline std::vector<Flag> FlagsOf(const ProbeThreads& a_p)
	{
		std::vector<Flag> out;
		const auto        add = [&](FlagKind a_kind, std::string a_text) { out.push_back({ .kind = a_kind, .probe = a_p.probe, .name = a_p.name, .text = std::move(a_text) }); };
		const auto        calls = a_p.Calls();
		const auto        other = a_p.Other();
		if (a_p.judged && a_p.judged->broke != 0) {
			add(FlagKind::kBroke, std::format("{} of {} calls broke expect {}", a_p.judged->broke, a_p.judged->calls, NameOf(a_p.judged->expect)));
		}
		bool said = false;
		if (!a_p.stacked.empty() && other != 0) {
			add(FlagKind::kHook, std::format("{} is on it, and {} of {} calls are off the main thread", a_p.stacked, other, calls));
			said = true;
		}
		const auto& t = a_p.together;
		if (t.atOnce != 0) {
			add(FlagKind::kAtOnce, std::format("{} threads inside at once: {} of {} calls began with another thread inside, first in frame {}", t.most > 2 ? std::format("up to {}", t.most) : "two",
									   t.atOnce, t.whole, t.first.value_or(0)));
		}
		if (!a_p.threads.empty() && a_p.threads[0].calls < calls && a_p.threads[0].calls >= calls - calls / 10) {
			const auto& top = a_p.threads[0];
			add(FlagKind::kSometimes, std::format("mostly on {}, {} of {} calls on another thread", ThreadName(top.thread, top.main), calls - top.calls, calls));
			said = said || top.main;
		}
		if (t.whole == 0 && t.shared != 0) {
			add(FlagKind::kSameFrame, std::format("several threads ran it in the same frame, in {} of {} frames, first in frame {} (without its returns, whether at once isn't known)", t.shared,
										  t.frames, t.first.value_or(0)));
		}
		if (other != 0 && !said) {
			add(FlagKind::kOffMain, other == calls ? std::format("runs off the main thread, all {} calls", calls) : std::format("runs off the main thread in {} of {} calls", other, calls));
		}
		return out;
	}

	struct Summary
	{
		std::vector<ProbeThreads> probes;
		std::vector<Flag>         flags;     // worst first, then by probe
		Evidence                  evidence;  // the ring's: only what ran together stands on it
	};

	inline Summary Summarize(std::vector<ProbeThreads> a_probes, const Evidence& a_evidence)
	{
		Summary out{ .probes = std::move(a_probes), .evidence = a_evidence };
		for (const auto& p : out.probes) {
			auto flags = FlagsOf(p);
			std::ranges::move(flags, std::back_inserter(out.flags));
		}
		std::ranges::stable_sort(out.flags, {}, &Flag::kind);
		return out;
	}

	// The reply to `threads`: the flags, then each probe's threads.
	inline std::string Describe(const Summary& a_summary)
	{
		const auto& e = a_summary.evidence;
		auto        out = std::format("threads probes={} flags={} dropped={} lost={}", a_summary.probes.size(), a_summary.flags.size(), e.dropped, e.lost);
		if (!e.Whole()) {
			out += "; the ring is missing rows: threads together may be missed (the calls by thread are all counted)";
		}
		for (const auto& f : a_summary.flags) {
			out += std::format("; FLAG {}: {}", f.name, f.text);
		}
		for (const auto& p : a_summary.probes) {
			const auto calls = p.Calls();
			out += std::format("; {} calls={}", p.name, calls);
			std::string_view before = ": ";
			for (const auto& t : p.threads) {
				out += std::format("{}{}={} ({})", before, ThreadName(t.thread, t.main), t.calls, Share(t.calls, calls));
				before = ", ";
			}
			if (p.more != 0) {
				out += std::format("{}more threads={} ({})", before, p.more, Share(p.more, calls));
			}
			if (p.state != "on") {
				out += std::format(" ({})", p.state);
			} else if (p.together.rows == 0 && p.threads.size() + (p.more != 0) > 1) {
				out += " (not in the ring: whether together isn't known)";
			}
		}
		return out;
	}

	// The reply to `threads expect`, of the probes with an expectation: each one's counts and first breaks, and the
	// verdict a plan asserts. `pass` needs a call of every one of them. The counts don't come from the ring, so it can't
	// make them unproven. a_whose: an address as Modules.h describes it.
	inline std::string DescribeExpected(std::span<const ProbeThreads> a_probes, double a_ticksPerMicrosecond, const std::function<std::string(std::uint64_t)>& a_whose)
	{
		std::string out{ "threads expect" };
		std::size_t expected = 0, seen = 0;
		bool        broke = false;
		for (const auto& p : a_probes) {
			if (!p.judged) {
				continue;
			}
			const auto& j = *p.judged;
			++expected;
			seen += j.calls != 0;
			broke = broke || j.broke != 0;
			out += std::format("; {} expect={} calls={} broke={}", p.name, NameOf(j.expect), j.calls, j.broke);
			if (j.expect == Expect::kOne && j.one != 0) {
				const auto main = std::ranges::any_of(p.threads, [&](const ThreadCalls& a_t) { return a_t.main && a_t.thread == j.one; });
				out += std::format(" first={}", ThreadName(j.one, main));
			}
			if (p.state != "on") {
				out += std::format(" ({})", p.state);
			}
			for (const auto& b : j.first) {
				const auto after = b.time > j.since && a_ticksPerMicrosecond > 0 ? static_cast<double>(b.time - j.since) / a_ticksPerMicrosecond / 1000 : 0;
				out += std::format("; {} broke it in frame {} on {}{}, {:.1f} ms in", p.name, b.frame, ThreadName(b.thread, b.main), b.caller == 0 ? std::string{} : " from " + a_whose(b.caller),
					after);
			}
			if (j.broke > j.first.size() && !j.first.empty()) {
				out += std::format("; {} and {} more", p.name, j.broke - j.first.size());
			}
		}
		if (expected == 0) {
			out += "; nothing is expected";
		}
		return out + std::format("; verdict={}", Verdict(Evidence{}, broke, expected != 0 && seen == expected));
	}

	// The log's line for a probe's first break.
	inline std::string BreakLine(std::string_view a_name, Expect a_expect, const Break& a_break, std::string_view a_caller)
	{
		return std::format("EngineTrace: {} broke expect {}: frame {}, {}{}{} (its first break: the rest are counted, enginetrace threads expect)", a_name, NameOf(a_expect), a_break.frame,
			ThreadName(a_break.thread, a_break.main), a_caller.empty() ? "" : ", called from ", a_caller);
	}

	// --- in the plugin (Threads.cpp) ---

	// One call of a probe that the recorder counts, not its return. From Trace.cpp's Record, on any thread: no lock, no
	// allocation.
	void Note(std::size_t a_probe, std::uint32_t a_frame, std::uint32_t a_thread, bool a_main, std::uint64_t a_caller, std::uint64_t a_time) noexcept;

	// `enginetrace clear`: the counts from 0, the expectations kept. a_now: Row::time's clock.
	void Clear(std::uint64_t a_now);

	// Every frame: the log's line for each expectation newly broken. Main thread.
	void Tick(Core& a_core);

	// The threads of a_probes and their flags, for the command and the report; a_taken is the recorder's (Recorder::Take).
	Summary Read(Core& a_core, const Snapshot& a_taken, std::span<const std::size_t> a_probes);

	// `enginetrace threads ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
