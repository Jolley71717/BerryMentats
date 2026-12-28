// Timing (src/trace/Timing.h, docs/ENGINE-TRACE.md): calls paired from the ring's rows, what each took itself, and the
// slow frames. And what the recorder itself costs, measured on this machine and printed: this file is built optimized,
// as the plugin is, and without the tests' precompiled header (xmake.lua).

#include "Test.h"

#include "trace/Record.h"
#include "trace/Stub.h"
#include "trace/Timing.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string>
#include <vector>

#if defined(_WIN32) && defined(_M_X64)
#	include <Windows.h>
#	undef ERROR
#endif

namespace
{
	using Trace::Timing::Window;

	// Rows as the ring gives them: numbered in order, the clock given.
	struct Rows
	{
		std::vector<Trace::Row> rows;

		void Add(std::uint16_t a_probe, std::uint32_t a_extra, std::uint64_t a_time, std::uint32_t a_frame = 1, std::uint32_t a_thread = 10, std::uint32_t a_tag = 0)
		{
			Trace::Row row{ .seq = rows.size(), .frame = a_frame, .thread = a_thread, .tag = a_tag, .extra = a_extra, .probe = a_probe, .main = a_thread == 10 };
			row.time = a_time;
			rows.push_back(row);
		}
	};

	const Trace::Timing::Figures* Of(const Trace::Timing::Answer& a_answer, std::uint16_t a_probe)
	{
		const auto at = std::ranges::find(a_answer.probes, a_probe, &Trace::Timing::Figures::probe);
		return at == a_answer.probes.end() ? nullptr : &*at;
	}

	const std::vector<Window> THREE{ { .probe = 1 }, { .probe = 2 }, { .probe = 3 } };
}

TEST("Timing: a call's own time leaves out the timed calls inside it, on its own thread only")
{
	Rows r;
	r.Add(1, 0, 100, 5, 10, 0xAA);
	r.Add(2, 0, 110, 5);
	r.Add(2, 0, 90, 5, 20);  // another thread, at the same time: nested in nothing
	r.Add(3, 0, 120, 5);
	r.Add(3, 1, 130, 5);
	r.Add(2, 1, 150, 5);
	r.Add(2, 1, 190, 5, 20);
	r.Add(9, 0, 160, 5);  // a probe that isn't timed
	r.Add(1, 1, 200, 6, 10, 0xAA);
	const auto a = Trace::Timing::Compute(r.rows, {}, THREE);
	const auto one = Of(a, 1), two = Of(a, 2), three = Of(a, 3);
	REQUIRE(one && two && three);
	CHECK(one->calls == 1 && one->total == 100 && one->own == 60);
	CHECK(one->worst == 100 && one->worstFrame == 5 && one->worstTag == 0xAA && one->worstThread == 10);
	CHECK(two->calls == 2 && two->total == 140 && two->own == 130 && two->worst == 100 && two->worstThread == 20);
	CHECK(three->calls == 1 && three->total == 10 && three->own == 10);
	CHECK(one->unfinished + two->unfinished + three->unfinished == 0);
	CHECK(a.probes[0].probe == 2);  // most own time first

	// Frame 5: its rows' span, and what began in it.
	REQUIRE(a.frames.size() == 2);
	CHECK(a.frames[0].frame == 5 && a.frames[0].span == 100 && a.frames[0].rows == 8);
	REQUIRE(a.frames[0].filled.size() == 3);
	CHECK(a.frames[0].filled[0].probe == 2 && a.frames[0].filled[0].calls == 2 && a.frames[0].filled[0].own == 130 && a.frames[0].filled[0].main == 30);
	CHECK(a.frames[0].filled[1].probe == 1 && a.frames[0].filled[1].own == 60);
	CHECK(a.frames[1].frame == 6 && a.frames[1].span == 0 && a.frames[1].filled.empty());
}

TEST("Timing: recursion pairs inside out, and a call an exception left is unfinished, not guessed")
{
	Rows r;
	r.Add(1, 0, 100);
	r.Add(1, 0, 110);
	r.Add(1, 1, 120);
	r.Add(1, 1, 140);
	const auto nested = Trace::Timing::Compute(r.rows, {}, THREE);
	CHECK(Of(nested, 1)->calls == 2 && Of(nested, 1)->total == 50 && Of(nested, 1)->own == 40 && Of(nested, 1)->worst == 40);

	// 1 calls 2, which calls 3 (whole) and never returns; 1 returns. 3's time still isn't 1's own.
	Rows t;
	t.Add(1, 0, 100);
	t.Add(2, 0, 110);
	t.Add(3, 0, 120);
	t.Add(3, 1, 150);
	t.Add(1, 1, 200);
	const auto thrown = Trace::Timing::Compute(t.rows, {}, THREE);
	CHECK(Of(thrown, 1)->calls == 1 && Of(thrown, 1)->total == 100 && Of(thrown, 1)->own == 70);
	CHECK(Of(thrown, 2)->calls == 0 && Of(thrown, 2)->unfinished == 1);

	// The same function inside itself for another tag, the inner one never returned: the return is the outer one's.
	Rows s;
	s.Add(1, 0, 100, 1, 10, 0xA);
	s.Add(1, 0, 150, 1, 10, 0xB);
	s.Add(1, 1, 200, 1, 10, 0xA);
	const auto tags = Trace::Timing::Compute(s.rows, {}, THREE);
	CHECK(Of(tags, 1)->calls == 1 && Of(tags, 1)->total == 100 && Of(tags, 1)->worstTag == 0xA && Of(tags, 1)->unfinished == 1);
}

TEST("Timing: returns whose entry the ring wrote over, calls still running, and rows from before a probe was timed")
{
	Rows r;
	r.Add(1, 1, 50);   // its entry is gone
	r.Add(1, 0, 60);
	r.Add(1, 1, 80);
	r.Add(2, 0, 90);   // still running
	const auto a = Trace::Timing::Compute(r.rows, { .dropped = 3 }, THREE);
	CHECK(Of(a, 1)->calls == 1 && Of(a, 1)->cut == 1 && Of(a, 1)->total == 20);
	CHECK(Of(a, 2)->calls == 0 && Of(a, 2)->unfinished == 1);

	// An entry probe's rows (its extra a stage, say) before the switch and after the one back are no pairs, and a frame from
	// before anything was timed is not listed.
	Rows s;
	s.Add(1, 1, 10, 1);
	s.Add(1, 0, 20, 1);
	s.Add(1, 0, 40, 2);
	s.Add(1, 1, 45, 2);
	s.Add(1, 1, 70, 3);
	const std::vector<Window> window{ { .probe = 1, .from = 30, .to = 60 } };
	const auto                b = Trace::Timing::Compute(s.rows, {}, window);
	CHECK(Of(b, 1)->calls == 1 && Of(b, 1)->total == 5 && Of(b, 1)->cut == 0 && Of(b, 1)->unfinished == 0);
	CHECK(b.framesSeen == 2);
	CHECK(b.rows == 5);

	// A mark's two rows may have different tags.
	Rows m;
	m.Add(1, 0, 10, 1, 10, 0xA);
	m.Add(1, 1, 15, 1, 10, 0xB);
	const std::vector<Window> mark{ { .probe = 1, .sameTag = false } };
	CHECK(Of(Trace::Timing::Compute(m.rows, {}, mark), 1)->calls == 1);
	CHECK(Of(Trace::Timing::Compute(m.rows, {}, THREE), 1)->calls == 0);
}

TEST("Timing: the reply's lines, and what a ring that lost rows says")
{
	Rows r;
	r.Add(1, 0, 1000, 7, 10, 0x14);
	r.Add(2, 0, 2000, 7);
	r.Add(2, 1, 17000, 7);
	r.Add(1, 1, 21000, 7, 10, 0x14);
	const std::vector<Window> two{ { .probe = 1 }, { .probe = 2 } };
	const auto                name = [](std::uint16_t a_probe) { return std::string{ a_probe == 1 ? "Outer" : "Inner" }; };
	const auto                text = Trace::Timing::Describe(Trace::Timing::Compute(r.rows, {}, two), name, 10.0);
	CHECK(text == "time timed=2 rows=4 frames=1 dropped=0 lost=0"
	              "; Inner calls=1 total=1.50ms own=1.50ms avg=1.50ms worst=1.50ms frame=7 tag=00000000 unfinished=0 cut=0"
	              "; Outer calls=1 total=2.00ms own=500.0us avg=2.00ms worst=2.00ms frame=7 tag=00000014 unfinished=0 cut=0"
	              "; slow frame 7: 2.00ms from its first row to its last (4 rows), of it Inner calls=1 own=1.50ms main=1.50ms, Outer calls=1 own=500.0us main=500.0us");
	const auto lost = Trace::Timing::Describe(Trace::Timing::Compute(r.rows, { .dropped = 9 }, two), name, 10.0);
	CHECK(lost.find("dropped=9 lost=0; the ring dropped or lost rows, so these are only") != std::string::npos);
	CHECK(Trace::Timing::Describe(Trace::Timing::Compute(r.rows, {}, {}), name, 10.0).ends_with("no probe is timed (enginetrace time <probe,...>)"));
	CHECK(Trace::Timing::Time(0, 0) == "0.0us");
}

#if defined(_WIN32) && defined(_M_X64)
namespace
{
	Trace::Recorder* costed = nullptr;

	// What Trace.cpp's Record does for a picked probe, with a row's clock and caller or without.
	template <bool FIELDS>
	std::uint64_t CostRecord(std::uint32_t a_probe, std::uint64_t a_rcx, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t a_caller)
	{
		const auto i = a_probe & ~(Trace::Stub::EXIT | Trace::Stub::TIMED);
		const bool returned = (a_probe & Trace::Stub::EXIT) != 0;
		if (!costed->Selected(i)) {
			return 0;
		}
		std::uint64_t time = 0;
		if constexpr (FIELDS) {
			LARGE_INTEGER now{};
			QueryPerformanceCounter(&now);
			time = static_cast<std::uint64_t>(now.QuadPart);
		}
		const auto thread = static_cast<std::uint32_t>(GetCurrentThreadId());
		const auto tag = static_cast<std::uint32_t>(a_rcx);
		costed->Record(i, 1, thread, true, tag, returned ? 1u : 0u, time, FIELDS && !returned ? a_caller : 0);
		return Trace::Stub::TAKEN | tag;
	}

	using Function = std::int64_t (*)(std::int64_t, std::int64_t);

	// The best of a few rounds, in nanoseconds a call: the least disturbed one.
	double PerCall(Function a_function)
	{
		constexpr int ROUNDS = 5, CALLS = 30000;
		LARGE_INTEGER perSecond{};
		QueryPerformanceFrequency(&perSecond);
		volatile std::int64_t sink = 0;
		double                best = 1e9;
		for (int round = 0; round < ROUNDS; ++round) {
			LARGE_INTEGER begin{}, end{};
			QueryPerformanceCounter(&begin);
			for (int i = 0; i < CALLS; ++i) {
				sink = a_function(i, sink);
			}
			QueryPerformanceCounter(&end);
			best = (std::min)(best, static_cast<double>(end.QuadPart - begin.QuadPart) * 1e9 / static_cast<double>(perSecond.QuadPart) / CALLS);
		}
		return best;
	}
}

TEST("Timing: what a call costs through a plain and a timed stub, printed: recording off, on, and with the row's clock and caller")
{
	const auto memory = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	REQUIRE(memory);
	const auto recorder = std::make_unique<Trace::Recorder>();
	costed = recorder.get();
	recorder->MakeRing();
	constexpr std::uint32_t probe = Trace::Probes::COUNT;  // the first picked one
	recorder->Select(probe, true);
	recorder->Order(probe, true);

	// add(a, b), beginning mov [rsp+8],rbx, a copy of it for each stub: the bare one, then plain and timed, without and with
	// the fields.
	constexpr std::array<std::uint8_t, 10> add{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x8D, 0x04, 0x11, 0xC3 };
	const auto                             place = [&](std::size_t a_k) { return memory + 0x100 * a_k; };
	const auto                             stubAt = [&](std::size_t a_k) { return memory + 0x1000 * a_k; };
	for (std::size_t k = 0; k < 5; ++k) {
		std::memcpy(place(k), add.data(), add.size());
		if (k == 0) {
			continue;
		}
		const auto from = reinterpret_cast<std::uintptr_t>(place(k));
		const auto stub = reinterpret_cast<std::uintptr_t>(stubAt(k));
		const auto record = k % 2 == 1 ? reinterpret_cast<std::uintptr_t>(&CostRecord<false>) : reinterpret_cast<std::uintptr_t>(&CostRecord<true>);
		const auto on = reinterpret_cast<std::uintptr_t>(&recorder->on);
		const auto moved = std::span{ add }.first(5);
		const Trace::Stub::Place where{ .stub = stub, .movedFrom = from };
		const auto               code = k <= 2 ? Trace::Stub::Build(probe, on, record, moved, from + 5, where) : Trace::Stub::BuildTimed(probe, on, record, moved, from + 5, where);
		REQUIRE(code);
		std::memcpy(stubAt(k), code->bytes.data(), code->size);
		std::memcpy(place(k), Trace::Stub::Jump(from, stub)->data(), Trace::Stub::JUMP_SIZE);
	}
	FlushInstructionCache(GetCurrentProcess(), memory, 0x10000);
	const auto cost = [&](std::size_t a_k, bool a_on) {
		recorder->on = a_on ? 1 : 0;
		return PerCall(reinterpret_cast<Function>(place(a_k)));
	};
	const auto bare = cost(0, false);
	Test::Print("COST ns per call, the function alone %.1f\n", bare);
	Test::Print("COST plain stub: off %.1f, on %.1f, on with clock and caller %.1f\n", cost(1, false), cost(1, true), cost(2, true));
	Test::Print("COST timed stub: off %.1f, on %.1f, on with clock and caller %.1f\n", cost(3, false), cost(3, true), cost(4, true));
	// What a timed call of a function that does next to nothing reads: the recorder's own part in every time.
	recorder->Clear();
	cost(4, true);
	const auto taken = recorder->Take();
	const auto answer = Trace::Timing::Compute(taken.rows, taken.evidence, std::vector<Window>{ { .probe = static_cast<std::uint16_t>(probe) } });
	LARGE_INTEGER perSecond{};
	QueryPerformanceFrequency(&perSecond);
	REQUIRE(answer.probes.size() == 1);
	const auto& f = answer.probes[0];
	CHECK(f.calls + f.cut + f.unfinished > 100000);
	CHECK(f.unfinished <= 1);
	Test::Print("COST a timed call of it reads %.1f ns on average, the clock steps %.1f ns\n",
		static_cast<double>(f.total) * 1e9 / static_cast<double>(perSecond.QuadPart) / static_cast<double>(std::max<std::uint64_t>(f.calls, 1)), 1e9 / static_cast<double>(perSecond.QuadPart));
	costed = nullptr;
	VirtualFree(memory, 0, MEM_RELEASE);
}
#endif
