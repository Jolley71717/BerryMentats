// The coverage marks (src/trace/Coverage.h, Marks.h): which functions are chosen, the book of marks and notes on plain
// memory (every platform), and on Windows real int3 marks on functions written as bytes, called from several threads
// while the marks go in and out, with what each one costs printed.

#include "Test.h"

#include "trace/Coverage.h"

#include <atomic>
#include <cstring>
#include <numeric>
#include <thread>

#if defined(_WIN32) && defined(_M_X64)
#	include "trace/Marks.h"
#	undef ERROR
#endif

namespace
{
	namespace C = Trace::Coverage;
	namespace D = Trace::Decode;

	using Bytes = std::vector<std::uint8_t>;

	// Functions 16 bytes apart, each with a first byte of its own.
	struct Code
	{
		Bytes                      bytes;
		std::vector<std::uint32_t> starts;

		explicit Code(std::uint32_t a_count) :
			bytes(std::size_t{ a_count } * 16, 0x90)
		{
			for (std::uint32_t i = 0; i < a_count; ++i) {
				starts.push_back(i * 16);
				bytes[i * 16] = First(i);
			}
		}

		static std::uint8_t First(std::uint32_t a_i) { return static_cast<std::uint8_t>(a_i % 0xC0); }  // never an int3

		std::uintptr_t At(std::uint32_t a_i) const { return reinterpret_cast<std::uintptr_t>(bytes.data()) + a_i * 16; }

		// Function a_i called as a processor would: an int3 at its start goes to the book, and the byte is looked at again.
		// False when the book says the int3 isn't its own.
		bool Call(C::Book& a_book, std::uint32_t a_i, std::uint32_t a_thread = 1, std::uint64_t a_time = 0)
		{
			while (std::atomic_ref<std::uint8_t>{ bytes[a_i * 16] }.load() == C::INT3) {
				if (!a_book.Hit(At(a_i), [&](C::Note& a_note) {
						a_note.thread = a_thread;
						a_note.time = a_time;
						a_note.main = a_thread == 1;
						a_note.caller = 0x1000 + a_i;
					})) {
					return false;
				}
			}
			return true;
		}

		bool Whole() const
		{
			for (std::uint32_t i = 0; i < starts.size(); ++i) {
				if (bytes[i * 16] != First(i)) {
					return false;
				}
			}
			return true;
		}
	};

	std::vector<std::uint32_t> Sites(const C::Book& a_book)
	{
		std::vector<std::uint32_t> out;
		for (const auto& note : a_book.Notes()) {
			out.push_back(note.site);
		}
		return out;
	}

	std::vector<Trace::Word> Words(std::initializer_list<std::string_view> a_words)
	{
		std::vector<Trace::Word> out;
		for (const auto w : a_words) {
			out.push_back({ w, w });
		}
		return out;
	}
}

TEST("Coverage: the functions marked are .pdata's starts, without chained parts, exception handlers and what can't run")
{
	Bytes      bytes(0x1000, 0xCC);
	const auto put32 = [&](std::size_t a_at, std::uint32_t a_value) { std::memcpy(bytes.data() + a_at, &a_value, 4); };
	// Unwind data: plain at 800; with a handler at 810 (flag 1, three codes, so four are there) naming +300; chained to
	// the function at +100 at 830.
	bytes[0x800] = 0x01;
	bytes[0x801] = bytes[0x802] = bytes[0x803] = 0;
	bytes[0x810] = 0x01 | (0x1 << 3);
	bytes[0x811] = 0;
	bytes[0x812] = 3;
	bytes[0x813] = 0;
	put32(0x814 + 8, 0x300);
	bytes[0x830] = 0x01 | (0x4 << 3);
	bytes[0x831] = bytes[0x832] = bytes[0x833] = 0;
	put32(0x834, 0x100);
	put32(0x838, 0x120);
	put32(0x83C, 0x800);
	const std::vector<D::Function> functions{
		{ 0, 0, 0 },              // .pdata's padding
		{ 0x100, 0x120, 0x800 },  // a function
		{ 0x200, 0x210, 0x810 },  // one with a handler
		{ 0x300, 0x310, 0x800 },  // that handler
		{ 0x400, 0x410, 0x830 },  // the first one's part
		{ 0x500, 0x510, 0x800 },  // in memory that can't be run
		{ 0x5000, 0x5010, 0x800 },  // outside the image
	};
	const D::Image image{ bytes.data(), bytes.size(), functions };
	CHECK(C::Handlers(image) == std::vector<std::uint32_t>{ 0x300 });

	const auto choice = C::Choose(image, [](std::uint32_t a_rva) { return a_rva != 0x500; });
	CHECK((choice.starts == std::vector<std::uint32_t>{ 0x100, 0x200 }));
	REQUIRE(choice.out.size() == 3);
	CHECK(choice.out[0].rva == 0x300);
	CHECK(choice.out[0].why == C::LeftOut::Why::kHandler);
	CHECK(choice.out[1].rva == 0x500);
	CHECK(choice.out[1].why == C::LeftOut::Why::kNotCode);
	CHECK(choice.out[2].rva == 0x5000);
}

TEST("Coverage: a function is noted once, its byte comes back, and what isn't ours is passed on")
{
	Code    code(8);
	C::Book book(code.bytes.data(), code.starts);
	CHECK(!book.Hit(code.At(3), [](C::Note&) {}));  // nothing marked yet
	code.bytes[5 * 16] = C::INT3;                   // somebody else's
	const auto put = book.Put(false);
	CHECK(put.in == 7);
	CHECK(put.foreign == 1);
	CHECK(book.Foreign() == std::vector<std::uint32_t>{ 5 * 16 });
	CHECK(code.bytes[3 * 16] == C::INT3);
	CHECK(code.bytes[3 * 16 + 1] == 0x90);

	CHECK(code.Call(book, 3));
	CHECK(code.Call(book, 1));
	CHECK(code.Call(book, 3));
	CHECK(!code.Call(book, 5));                              // passed on, and left there
	CHECK(!book.Hit(code.At(2) + 1, [](C::Note&) {}));       // inside a function
	CHECK(!book.Hit(code.At(0) - 1, [](C::Note&) {}));       // before the image
	CHECK((Sites(book) == std::vector<std::uint32_t>{ 3, 1 }));
	CHECK(book.StillIn() == 5);

	book.TakeOut();
	CHECK(code.bytes[5 * 16] == C::INT3);
	code.bytes[5 * 16] = Code::First(5);
	CHECK(code.Whole());
	CHECK(book.StillIn() == 0);
	// A thread whose exception was on its way when the marks went out goes on, and isn't noted.
	CHECK(book.Hit(code.At(2), [](C::Note&) {}));
	CHECK(book.Notes().size() == 2);
	// An int3 put there since is somebody else's.
	code.bytes[2 * 16] = C::INT3;
	CHECK(!code.Call(book, 2));
}

TEST("Coverage: the action holds only what the background hasn't run, and again marks the action's functions once more")
{
	Code    code(10);
	C::Book book(code.bytes.data(), code.starts);
	book.Put(false);
	CHECK(!book.HasAction());
	code.Call(book, 0);
	code.Call(book, 1);
	CHECK(book.Background() == 2);  // no action yet: all of it
	book.Action();
	CHECK(book.HasAction());
	code.Call(book, 1);
	code.Call(book, 7);
	code.Call(book, 4);
	CHECK(book.Background() == 2);
	CHECK((Sites(book) == std::vector<std::uint32_t>{ 0, 1, 7, 4 }));

	CHECK(book.Put(true).in == 8);  // with marks still in
	CHECK(book.Notes().size() == 2);
	CHECK(code.bytes[0] == Code::First(0));  // the background stays out
	code.Call(book, 4);
	code.Call(book, 0);
	CHECK((Sites(book) == std::vector<std::uint32_t>{ 0, 1, 4 }));

	book.TakeOut();
	CHECK(code.Whole());
	CHECK(book.Put(true).in == 8);  // and after they were taken out
	code.Call(book, 4);
	code.Call(book, 9);
	book.Action();  // the next step: the one before is background now
	code.Call(book, 8);
	CHECK((Sites(book) == std::vector<std::uint32_t>{ 0, 1, 4, 9, 8 }));
	CHECK(book.Background() == 4);

	CHECK(book.Put(false).in == 10);  // a new start: everything forgotten
	CHECK(book.Notes().empty());
	CHECK(!book.HasAction());
	book.TakeOut();
	CHECK(code.Whole());
}

TEST("Coverage: a start another DLL writes over while it is marked is left as they wrote it")
{
	Code    code(4);
	C::Book book(code.bytes.data(), code.starts);
	book.Put(false);
	code.bytes[2 * 16] = 0xE9;                         // their jump over an unhit mark
	CHECK(book.Hit(code.At(2), [](C::Note&) {}));      // a thread that faulted just before
	CHECK(code.bytes[2 * 16] == 0xE9);
	code.bytes[3 * 16] = 0xE9;
	book.TakeOut();
	CHECK(code.bytes[3 * 16] == 0xE9);
	CHECK(book.Lost() == std::vector<std::uint32_t>{ 3 * 16 });
	book.Put(false);  // their byte is the function's now
	CHECK(code.Call(book, 3));
	CHECK(code.bytes[3 * 16] == 0xE9);
	book.TakeOut();
	CHECK(book.Lost().empty());
}

TEST("Coverage: threads that call the same functions at once are noted once each, whole")
{
	constexpr std::uint32_t COUNT = 20000;
	Code                    code(COUNT);
	C::Book                 book(code.bytes.data(), code.starts);
	book.Put(false);
	std::atomic<bool>        go{ false };
	std::vector<std::thread> threads;
	for (std::uint32_t t = 1; t <= 6; ++t) {
		threads.emplace_back([&, t] {
			while (!go.load()) {
				std::this_thread::yield();
			}
			for (std::uint32_t i = 0; i < COUNT; ++i) {
				CHECK(code.Call(book, t % 2 == 0 ? i : COUNT - 1 - i, t, t));
			}
		});
	}
	go = true;
	for (auto& t : threads) {
		t.join();
	}
	CHECK(book.Inside() == 0);
	CHECK(code.Whole());
	auto sites = Sites(book);
	REQUIRE(sites.size() == COUNT);
	std::ranges::sort(sites);
	std::vector<std::uint32_t> all(COUNT);
	std::iota(all.begin(), all.end(), 0u);
	CHECK(sites == all);
	CHECK(std::ranges::all_of(book.Notes(), [](const C::Note& a_note) { return a_note.thread == a_note.time && a_note.thread != 0 && a_note.caller == 0x1000 + a_note.site; }));
}

TEST("Coverage: the file's lines, the action's alone or all")
{
	Code    code(4);
	C::Book book(code.bytes.data(), code.starts);
	book.Put(false);
	code.Call(book, 1, 1, 100);
	book.Action();
	code.Call(book, 3, 7, 1020);
	code.Call(book, 2, 1, 1040);
	book.TakeOut();
	const auto called = [](std::uint32_t a_rva) { return a_rva == 0x30 ? C::Called{ 2229913, "Actor::Reset3D" } : C::Called{}; };
	const auto describe = [](std::uint64_t a_address) { return a_address == 0x1002 ? std::string{ "Some,Mod.dll+2" } : std::format("+{:X}", a_address); };
	const auto action = C::Lines(book, false, 1000, 10.0, called, describe);
	REQUIRE(action.size() == 3);
	CHECK(action[0] == "order,us,frame,thread,main,id,rva,name,caller,phase");
	CHECK(action[1] == "2,2,0,7,0,2229913,+30,Actor::Reset3D,+1003,action");
	CHECK(action[2] == "3,4,0,1,1,,+20,,\"Some,Mod.dll+2\",action");
	const auto all = C::Lines(book, true, 1000, 10.0, called, describe);
	REQUIRE(all.size() == 4);
	CHECK(all[1] == "1,0,0,1,1,,+10,,+1001,background");  // before the start by the clock: 0, not a wrap
	CHECK(all[2] == action[1]);
}

TEST("Coverage: the words after ran")
{
	CHECK(C::ParseVerb(Words({ "ran" })) == C::Verb::kStatus);
	CHECK(C::ParseVerb(Words({ "ran", "start" })) == C::Verb::kStart);
	CHECK(C::ParseVerb(Words({ "ran", "action" })) == C::Verb::kAction);
	CHECK(C::ParseVerb(Words({ "ran", "again" })) == C::Verb::kAgain);
	CHECK(C::ParseVerb(Words({ "ran", "stop" })) == C::Verb::kStop);
	CHECK(C::ParseVerb(Words({ "ran", "stop", "all" })) == C::Verb::kStopAll);
	CHECK(!C::ParseVerb(Words({ "ran", "start", "all" })));
	CHECK(!C::ParseVerb(Words({ "ran", "quiet" })));
	CHECK(!C::ParseVerb(Words({ "ran", "stop", "all", "now" })));
}

#if defined(_WIN32) && defined(_M_X64)
namespace
{
	// Real functions: `mov eax, n; ret`, 32 bytes apart, in memory that can be run and not written, as a game's code is.
	// The marks are never freed (Marks.h), and neither is this.
	struct Live
	{
		using Fn = std::uint32_t (*)();

		std::uint32_t count;
		std::uint8_t* at;
		Bytes         before;
		C::Book*      book = nullptr;
		C::Marks*     marks = nullptr;
		std::uint32_t frame = 77;

		static constexpr std::uint32_t APART = 32;

		explicit Live(std::uint32_t a_count, std::span<const std::uint8_t> a_code = {}) :
			count(a_count), at(static_cast<std::uint8_t*>(VirtualAlloc(nullptr, Size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)))
		{
			REQUIRE(at != nullptr);
			std::memset(at, 0xCC, Size());
			std::vector<std::uint32_t> starts;
			for (std::uint32_t i = 0; i < count; ++i) {
				const auto f = at + std::size_t{ i } * APART;
				starts.push_back(i * APART);
				if (a_code.empty()) {
					f[0] = 0xB8;
					std::memcpy(f + 1, &i, 4);
					f[5] = 0xC3;
				} else {
					std::memcpy(f, a_code.data(), a_code.size());
				}
			}
			before.assign(at, at + Size());
			DWORD was = 0;
			REQUIRE(VirtualProtect(at, Size(), PAGE_EXECUTE_READ, &was));
			book = new C::Book(at, std::move(starts));
			marks = new C::Marks(*book, GetCurrentThreadId(), &frame);
		}

		std::size_t   Size() const { return std::size_t{ count } * APART; }
		std::uint32_t Call(std::uint32_t a_i) const { return reinterpret_cast<Fn>(at + std::size_t{ a_i } * APART)(); }
		bool          Whole() const { return std::memcmp(at, before.data(), before.size()) == 0; }

		DWORD Protection() const
		{
			MEMORY_BASIC_INFORMATION region{};
			VirtualQuery(at, &region, sizeof(region));
			return region.Protect;
		}

		// Marks in or out, with the busy answer tried again as a user would.
		template <class Do>
		static std::string Until(Do&& a_do)
		{
			std::string why;
			for (int i = 0; i < 20 && !(why = a_do()).empty(); ++i) {
				Sleep(5);
			}
			return why;
		}
		void In(bool a_again) const { REQUIRE(Until([&] { return marks->Put(a_again); }).empty()); }
		void Out() const { REQUIRE(Until([&] { return marks->TakeOut(); }).empty()); }
	};

	std::uintptr_t passedOn = 0;

	// Another handler, after ours: steps over an int3 that isn't ours.
	LONG CALLBACK StepOver(EXCEPTION_POINTERS* a_info)
	{
		if (a_info->ExceptionRecord->ExceptionCode != EXCEPTION_BREAKPOINT) {
			return EXCEPTION_CONTINUE_SEARCH;
		}
		passedOn = reinterpret_cast<std::uintptr_t>(a_info->ExceptionRecord->ExceptionAddress);
		a_info->ContextRecord->Rip = passedOn + 1;
		return EXCEPTION_CONTINUE_EXECUTION;
	}

	bool InThisExe(std::uint64_t a_address)
	{
		HMODULE of = nullptr;
		return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(a_address), &of) &&
		       of == GetModuleHandleW(nullptr);
	}
}

TEST("Coverage: a real mark is hit once, noted with its thread, frame and caller, and gone")
{
	Live live(1000);
	live.In(false);
	CHECK(live.marks->In());
	CHECK(live.at[0] == 0xCC);
	for (const std::uint32_t i : { 5u, 3u, 5u, 999u }) {
		CHECK(live.Call(i) == i);
	}
	CHECK(live.at[5 * Live::APART] == 0xB8);
	const auto notes = live.book->Notes();
	REQUIRE(notes.size() == 3);
	CHECK(notes[0].site == 5);
	CHECK(notes[1].site == 3);
	CHECK(notes[2].site == 999);
	CHECK(notes[0].thread == GetCurrentThreadId());
	CHECK(notes[0].main);
	CHECK(notes[0].frame == 77);
	CHECK(InThisExe(notes[0].caller));
	CHECK(notes[0].time >= live.marks->PutAt());
	CHECK(notes[1].time >= notes[0].time);

	live.Out();
	CHECK(live.Whole());
	CHECK(live.Protection() == PAGE_EXECUTE_READ);
	CHECK(live.Call(7) == 7);
	CHECK(live.book->Notes().size() == 3);
}

TEST("Coverage: a marked function gets its float and stack arguments as its caller gave them")
{
	// addsd xmm0, xmm3; addsd xmm0, [rsp+40]; ret: the first, the fourth and the fifth argument
	constexpr std::array<std::uint8_t, 11> ADD{ 0xF2, 0x0F, 0x58, 0xC3, 0xF2, 0x0F, 0x58, 0x44, 0x24, 0x28, 0xC3 };
	Live                                   live(1, ADD);
	live.In(false);
	const auto add = reinterpret_cast<double (*)(double, double, double, double, double)>(live.at);
	CHECK(add(1.5, 100, 200, 2.25, 4.0) == 7.75);
	CHECK(live.book->Notes().size() == 1);
	CHECK(add(1.5, 100, 200, 2.25, 4.0) == 7.75);
	live.Out();
	CHECK(live.Whole());
}

TEST("Coverage: an int3 that isn't ours goes on to the next handler")
{
	Live       live(4);
	const auto next = AddVectoredExceptionHandler(0, StepOver);
	REQUIRE(next != nullptr);
	live.In(false);
	// The padding after function 2, run into: int3, then on to function 3's mark, whose int3 is ours.
	const auto padding = live.at + 3 * Live::APART - 1;
	CHECK(reinterpret_cast<Live::Fn>(padding)() == 3);
	CHECK(passedOn == reinterpret_cast<std::uintptr_t>(padding));
	REQUIRE(live.book->Notes().size() == 1);
	CHECK(live.book->Notes()[0].site == 3);
	live.Out();
	RemoveVectoredExceptionHandler(next);
}

TEST("Coverage: a page made unwritable while its marks are in doesn't stop them")
{
	Live live(600);
	live.In(false);
	DWORD was = 0;
	REQUIRE(VirtualProtect(live.at, live.Size(), PAGE_EXECUTE_READ, &was));
	for (std::uint32_t i = 0; i < 300; ++i) {
		CHECK(live.Call(i) == i);
	}
	CHECK(live.book->Notes().size() == 300);
	REQUIRE(VirtualProtect(live.at, live.Size(), PAGE_EXECUTE_READ, &was));
	live.Out();
	CHECK(live.Whole());
	CHECK(live.Protection() == PAGE_EXECUTE_READ);
}

TEST("Coverage: marks go in, again and out while threads run the functions, and every call is right")
{
	constexpr std::uint32_t  COUNT = 2000;
	Live                     live(COUNT);
	std::atomic<bool>        done{ false };
	std::atomic<int>         wrong{ 0 };
	std::vector<std::thread> threads;
	for (std::uint32_t t = 0; t < 4; ++t) {
		threads.emplace_back([&, t] {
			while (!done.load()) {
				for (std::uint32_t i = 0; i < COUNT; ++i) {
					const auto f = t % 2 == 0 ? i : COUNT - 1 - i;
					wrong += live.Call(f) != f;
				}
			}
		});
	}
	const auto unique = [&] {
		auto sites = Sites(*live.book);
		std::ranges::sort(sites);
		return std::ranges::adjacent_find(sites) == sites.end();
	};
	std::string why;
	for (int round = 0; round < 20 && why.empty(); ++round) {
		why = Live::Until([&] { return live.marks->Put(false); });
		if (why.empty()) {
			live.book->Action();
			why = Live::Until([&] { return live.marks->Put(true); });
		}
		if (why.empty()) {
			Sleep(1);
			why = Live::Until([&] { return live.marks->TakeOut(); });
		}
		CHECK(live.Whole());
		CHECK(unique());
	}
	done = true;
	for (auto& t : threads) {
		t.join();
	}
	CHECK(why.empty());
	CHECK(wrong == 0);
	CHECK(live.book->Inside() == 0);
	if (live.marks->In()) {
		live.Out();
	}
	CHECK(live.Whole());
}

TEST("Coverage: what the marks cost, for as many functions as a game has")
{
	constexpr std::uint32_t COUNT = 130000;
	Live                    live(COUNT);
	const auto              clock = [] { return std::chrono::steady_clock::now(); };
	const auto              ms = [](auto a_from, auto a_to) { return std::chrono::duration<double, std::milli>(a_to - a_from).count(); };

	const auto before = clock();
	live.In(false);
	const auto   in = clock();
	const double stoppedIn = live.marks->StoppedMs();
	std::uint32_t right = 0;
	for (std::uint32_t i = 0; i < COUNT / 2; ++i) {
		right += live.Call(i) == i;
	}
	const auto one = clock();
	std::atomic<std::uint32_t> rightThere{ 0 };
	std::vector<std::thread>   threads;
	for (std::uint32_t t = 0; t < 4; ++t) {
		threads.emplace_back([&, t] {
			for (std::uint32_t i = COUNT / 2 + t; i < COUNT; i += 4) {
				rightThere += live.Call(i) == i;
			}
		});
	}
	for (auto& t : threads) {
		t.join();
	}
	const auto four = clock();
	for (std::uint32_t i = 0; i < COUNT; ++i) {
		right += live.Call(i) == i;
	}
	const auto unmarked = clock();
	CHECK(right + rightThere == 2 * COUNT);
	CHECK(live.book->Notes().size() == COUNT);

	live.In(false);
	live.Out();  // every mark still in
	CHECK(live.Whole());
	Test::Print("  %u marks: in %.1f ms (threads stopped %.1f ms); first calls %.2f us each on one thread (%.0f ms for %u), %.2f us each over 4 threads (%.0f ms for %u); "
				"later calls %.4f us; out, all of them, threads stopped %.1f ms\n",
		COUNT, ms(before, in), stoppedIn, 1000 * ms(in, one) / (COUNT / 2), ms(in, one), COUNT / 2, 1000 * ms(one, four) / (COUNT / 2), ms(one, four), COUNT / 2,
		1000 * ms(four, unmarked) / COUNT, live.marks->StoppedMs());
}
#endif
