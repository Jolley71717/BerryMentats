// The threads piece (src/trace/Threads.h): the calls counted by thread, the expectations and their first breaks, what
// the ring's rows say of threads together, the flags and the replies a plan reads.

#include "Test.h"

#include "trace/Threads.h"

namespace
{
	using namespace Trace;
	using Threads::Expect;
	using Threads::FlagKind;

	constexpr std::uint32_t MAIN = 1;

	// A call's row; with a_return, its return's.
	Row At(std::uint64_t a_seq, std::uint32_t a_thread, bool a_return = false, std::uint32_t a_frame = 5)
	{
		return { .seq = a_seq, .frame = a_frame, .thread = a_thread, .extra = a_return ? 1u : 0u, .probe = 0, .main = a_thread == MAIN, .time = a_seq, .caller = a_return ? 0u : 0x1000u };
	}

	Threads::ProbeThreads Ran(std::uint64_t a_main, std::uint64_t a_other)
	{
		Threads::ProbeThreads p{ .probe = 0, .name = "P", .state = "on" };
		if (a_main != 0) {
			p.threads.push_back({ .thread = MAIN, .main = true, .calls = a_main });
		}
		if (a_other != 0) {
			p.threads.push_back({ .thread = 7, .main = false, .calls = a_other });
		}
		std::ranges::stable_sort(p.threads, std::ranges::greater{}, &Threads::ThreadCalls::calls);
		p.together.rows = a_main + a_other;
		return p;
	}

	std::vector<FlagKind> Kinds(const Threads::ProbeThreads& a_probe)
	{
		std::vector<FlagKind> out;
		for (const auto& f : Threads::FlagsOf(a_probe)) {
			out.push_back(f.kind);
		}
		return out;
	}

	std::string Whose(std::uint64_t a_address) { return std::format("+{:X}", a_address); }
}

TEST("Threads: each thread's calls are counted, most first, and those past the named ones together")
{
	const auto    watch = std::make_unique<Threads::Watch>();
	std::uint64_t more = 0;
	CHECK(watch->CallsOf(3, MAIN, more).empty());
	watch->Note(3, 1, MAIN, true, 0, 0);
	for (int i = 0; i < 5; ++i) {
		watch->Note(3, 1, 9, false, 0, 0);
	}
	const auto calls = watch->CallsOf(3, MAIN, more);
	REQUIRE(calls.size() == 2);
	CHECK(calls[0].thread == 9 && !calls[0].main && calls[0].calls == 5);
	CHECK(calls[1].thread == MAIN && calls[1].main && calls[1].calls == 1);
	CHECK(more == 0);
	CHECK(watch->CallsOf(2, MAIN, more).empty());
	for (std::uint32_t t = 100; t < 110; ++t) {
		watch->Note(3, 1, t, false, 0, 0);
	}
	CHECK(watch->CallsOf(3, MAIN, more).size() == 1 + Threads::Watch::SLOTS);
	CHECK(more == 3);  // thread 9 has one of the eight
	watch->Note(Probes::CAPACITY, 1, MAIN, true, 0, 0);  // no such probe: nothing written
	watch->Clear(0);
	CHECK(watch->CallsOf(3, MAIN, more).empty());
	CHECK(more == 0);
}

TEST("Threads: an expectation counts every break, keeps the first ones, and is told of once")
{
	const auto watch = std::make_unique<Threads::Watch>();
	watch->Note(0, 1, 9, false, 0, 0);
	CHECK(!watch->Read(0));
	watch->Set(0, Expect::kMain, 50);
	watch->Note(0, 2, MAIN, true, 0xA0, 60);
	CHECK(watch->NewBreaks().empty());
	for (std::uint32_t i = 0; i < 6; ++i) {
		watch->Note(0, 10 + i, 9, false, 0xB0 + i, 100 + i);
	}
	auto judged = watch->Read(0);
	REQUIRE(judged);
	CHECK(judged->expect == Expect::kMain);
	CHECK(judged->calls == 7);  // not the call before it was set
	CHECK(judged->broke == 6);
	CHECK(judged->since == 50);
	REQUIRE(judged->first.size() == Threads::Watch::FIRST);
	CHECK(judged->first[0].frame == 10 && judged->first[0].thread == 9 && !judged->first[0].main && judged->first[0].caller == 0xB0 && judged->first[0].time == 100);
	CHECK(judged->first[3].caller == 0xB3);
	const auto told = watch->NewBreaks();
	REQUIRE(told.size() == 1);
	CHECK(told[0].first == 0 && told[0].second.frame == 10);
	watch->Note(0, 20, 9, false, 0, 0);
	CHECK(watch->NewBreaks().empty());

	// A clear keeps the expectation and judges afresh.
	watch->Clear(200);
	judged = watch->Read(0);
	REQUIRE(judged);
	CHECK(judged->calls == 0 && judged->broke == 0 && judged->first.empty() && judged->since == 200);
	watch->Note(0, 30, 9, false, 0, 210);
	CHECK(watch->NewBreaks().size() == 1);

	watch->Set(0, Expect::kOther, 300);
	watch->Note(0, 31, 9, false, 0, 310);
	CHECK(watch->Read(0)->broke == 0);
	watch->Note(0, 32, MAIN, true, 0, 320);
	CHECK(watch->Read(0)->broke == 1);
	CHECK(watch->Forget() == 1);
	CHECK(!watch->Read(0));
	CHECK(watch->NewBreaks().empty());  // forgotten before it was told
}

TEST("Threads: one means whichever thread came first, main or not")
{
	const auto watch = std::make_unique<Threads::Watch>();
	watch->Set(0, Expect::kOne, 0);
	watch->Note(0, 1, 9, false, 0, 0);
	watch->Note(0, 1, 9, false, 0, 0);
	CHECK(watch->Read(0)->broke == 0);
	CHECK(watch->Read(0)->one == 9);
	watch->Note(0, 1, MAIN, true, 0, 0);
	watch->Note(0, 1, 9, false, 0, 0);
	CHECK(watch->Read(0)->broke == 1);
	watch->Clear(0);
	watch->Note(0, 1, MAIN, true, 0, 0);
	CHECK(watch->Read(0)->one == MAIN);
	CHECK(watch->Read(0)->broke == 0);
}

TEST("Threads: threads noting at once lose no call and no break, and an expectation set again under them stays whole")
{
	const auto               watch = std::make_unique<Threads::Watch>();
	constexpr std::uint32_t  THREADS = 4, CALLS = 20000;
	std::vector<std::thread> threads;
	const auto               run = [&] {
		threads.clear();
		for (std::uint32_t t = 1; t <= THREADS; ++t) {
			threads.emplace_back([&watch, t] {
				for (std::uint32_t i = 0; i < CALLS; ++i) {
					watch->Note(0, t, t, t == MAIN, t, t);
				}
			});
		}
	};
	const auto join = [&] {
		for (auto& t : threads) {
			t.join();
		}
	};
	watch->Set(0, Expect::kOne, 0);
	run();
	join();
	auto judged = watch->Read(0);
	REQUIRE(judged);
	CHECK(judged->calls == THREADS * CALLS);
	CHECK(judged->broke == (THREADS - 1) * CALLS);
	REQUIRE(judged->first.size() == Threads::Watch::FIRST);
	for (const auto& b : judged->first) {
		CHECK(b.thread != judged->one && b.frame == b.thread && b.caller == b.thread);
	}
	std::uint64_t more = 0, sum = 0;
	for (const auto& c : watch->CallsOf(0, MAIN, more)) {
		sum += c.calls;
	}
	CHECK(sum == THREADS * CALLS && more == 0);

	// A call judged under a rule replaced meanwhile leaves the new counts alone, so no more break than were judged.
	run();
	for (int i = 0; i < 200; ++i) {
		watch->Set(0, Expect::kMain, 0);
		watch->Set(1, Expect::kMain, 0);
	}
	join();
	CHECK(watch->Read(0)->broke <= watch->Read(0)->calls);
	CHECK(watch->Read(1)->calls == 0);
}

TEST("Threads: two threads inside at once are found only between whole calls")
{
	// Thread 1 inside from 0 to 3, thread 2 from 1 to 2: at once. Then one after the other.
	const std::vector<Row> rows{ At(0, 1), At(1, 2), At(2, 2, true), At(3, 1, true), At(4, 1), At(5, 1, true), At(6, 2), At(7, 2, true) };
	auto                   t = Threads::TogetherOf(rows, 1)[0];
	CHECK(t.rows == 4 && t.whole == 4);
	CHECK(t.atOnce == 1 && t.most == 2);
	CHECK(t.first == std::optional<std::uint32_t>{ 5 });

	// A nested call of the same thread is not another thread.
	t = Threads::TogetherOf(std::vector<Row>{ At(0, 1), At(1, 1), At(2, 1, true), At(3, 1, true) }, 1)[0];
	CHECK(t.whole == 2 && t.atOnce == 0);

	// An entry that never returned doesn't stay inside for ever, and a return with no entry is nobody's.
	t = Threads::TogetherOf(std::vector<Row>{ At(0, 3, true), At(1, 1), At(2, 2), At(3, 2, true) }, 1)[0];
	CHECK(t.rows == 2 && t.whole == 1 && t.atOnce == 0);

	// Three at once.
	t = Threads::TogetherOf(std::vector<Row>{ At(0, 1), At(1, 2), At(2, 3), At(3, 1, true), At(4, 2, true), At(5, 3, true) }, 1)[0];
	CHECK(t.atOnce == 2 && t.most == 3);
}

TEST("Threads: without returns only the frames several threads shared are known")
{
	const auto t = Threads::TogetherOf(std::vector<Row>{ At(0, 1, false, 5), At(1, 2, false, 5), At(2, 3, false, 5), At(3, 1, false, 6), At(4, 1, false, 6) }, 1)[0];
	CHECK(t.rows == 5 && t.whole == 0 && t.atOnce == 0);
	CHECK(t.frames == 2 && t.shared == 1);
	CHECK(t.first == std::optional<std::uint32_t>{ 5 });
	auto p = Ran(3, 2);
	p.together = t;
	CHECK((Kinds(p) == std::vector{ FlagKind::kSameFrame, FlagKind::kOffMain }));
}

TEST("Threads: the flags say what is unusual, once")
{
	CHECK(Kinds(Ran(10, 0)).empty());
	CHECK(Kinds(Ran(0, 0)).empty());
	CHECK((Kinds(Ran(0, 10)) == std::vector{ FlagKind::kOffMain }));
	CHECK((Kinds(Ran(60, 40)) == std::vector{ FlagKind::kOffMain }));
	CHECK((Kinds(Ran(95, 5)) == std::vector{ FlagKind::kSometimes }));  // it has said that it leaves the main thread
	CHECK((Kinds(Ran(5, 95)) == std::vector{ FlagKind::kSometimes, FlagKind::kOffMain }));
	CHECK((Kinds(Ran(8, 1)) == std::vector{ FlagKind::kOffMain }));
	auto hooked = Ran(60, 40);
	hooked.stacked = "SomeMod.dll's hook";
	CHECK((Kinds(hooked) == std::vector{ FlagKind::kHook }));
	CHECK(Threads::FlagsOf(hooked)[0].text == "SomeMod.dll's hook is on it, and 40 of 100 calls are off the main thread");
	hooked = Ran(60, 0);
	hooked.stacked = "SomeMod.dll's hook";
	CHECK(Kinds(hooked).empty());
}

TEST("Threads: the reply lists the flags worst first, then each probe's threads, and says when the ring is missing rows")
{
	auto a = Ran(0, 4);
	auto b = Ran(1, 1);
	b.name = "Q";
	b.stacked = "SomeMod.dll's hook";
	CHECK(Threads::Describe(Threads::Summarize({ a, b }, {})) ==
		  "threads probes=2 flags=2 dropped=0 lost=0; FLAG Q: SomeMod.dll's hook is on it, and 1 of 2 calls are off the main thread; "
		  "FLAG P: runs off the main thread, all 4 calls; P calls=4: thread 7=4 (100%); Q calls=2: main=1 (50.0%), thread 7=1 (50.0%)");
	const auto missing = Threads::Describe(Threads::Summarize({ a }, { .dropped = 3 }));
	CHECK(missing.find("dropped=3 lost=0; the ring is missing rows") != std::string::npos);
	a.state = "idle";
	CHECK(Threads::Describe(Threads::Summarize({ a }, {})).ends_with("(100%) (idle)"));
	CHECK(Threads::Share(1, 100000) == "<0.1%");
	CHECK(Threads::Share(99999, 100000) == ">99.9%");
}

TEST("Threads: the expectations' reply ends in the verdict a plan asserts")
{
	CHECK(Threads::DescribeExpected({}, 1, Whose) == "threads expect; nothing is expected; verdict=empty");
	auto p = Ran(12, 0);
	p.judged = Threads::Judged{ .expect = Expect::kMain, .calls = 12 };
	auto q = Ran(0, 0);
	q.name = "Q";
	q.judged = Threads::Judged{ .expect = Expect::kOne };
	CHECK(Threads::DescribeExpected(std::vector{ p }, 1, Whose) == "threads expect; P expect=main calls=12 broke=0; verdict=pass");
	// One of the two never ran: nothing is proven of it.
	CHECK(Threads::DescribeExpected(std::vector{ p, q }, 1, Whose).ends_with("; Q expect=one calls=0 broke=0; verdict=empty"));
	p.judged->broke = 3;
	p.judged->since = 1000;
	p.judged->first.push_back({ .frame = 45, .thread = 7, .main = false, .caller = 0xC45150, .time = 26000 });
	// 10 ticks a microsecond.
	CHECK(Threads::DescribeExpected(std::vector{ p, q }, 10, Whose) ==
		  "threads expect; P expect=main calls=12 broke=3; P broke it in frame 45 on thread 7 from +C45150, 2.5 ms in; P and 2 more; Q expect=one calls=0 broke=0; verdict=fail");
	CHECK(Threads::BreakLine("P", Expect::kMain, p.judged->first[0], "+C45150").starts_with("EngineTrace: P broke expect main: frame 45, thread 7, called from +C45150 ("));
	CHECK(Threads::ParseExpect("one") == std::optional{ Expect::kOne });
	CHECK(!Threads::ParseExpect("none"));
	CHECK(!Threads::ParseExpect("mian"));
}
