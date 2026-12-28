#include "Test.h"
#include "plugin/Text.h"
#include "trace/CrashTail.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Tail = Trace::CrashTail;

namespace
{
	constexpr std::uint64_t GAME = 0x140000000;
	constexpr std::uint64_t MOD = 0x7FF800000000;
	constexpr std::uint64_t STUBS = 0x13F000000;

	std::string_view ProbeName(std::size_t a_probe) noexcept { return a_probe == 1 ? "Actor_Reset3D" : a_probe == 2 ? "bad\nname" : ""; }

	std::unique_ptr<Trace::ModuleMap> Modules()
	{
		auto map = std::make_unique<Trace::ModuleMap>();
		map->Add(GAME, 0x4000000, "Game.exe", true);
		map->Add(MOD, 0x10000, "SomeMod.dll", false);
		return map;
	}

	Tail::Scene Scene(const Trace::ModuleMap& a_modules)
	{
		return { .thread = 7, .now = 2'000'000, .ticksPerSecond = 10'000'000, .modules = &a_modules, .stubs = STUBS, .stubsSize = 0x20000, .nameOf = &ProbeName };
	}

	// Memory in pieces: what isn't there can't be read.
	struct Memory
	{
		std::map<std::uint64_t, std::vector<std::uint8_t>> parts;

		bool operator()(std::uint64_t a_at, std::span<std::byte> a_out) const
		{
			for (const auto& [base, bytes] : parts) {
				if (a_at >= base && a_at - base + a_out.size() <= bytes.size()) {
					std::memcpy(a_out.data(), bytes.data() + (a_at - base), a_out.size());
					return true;
				}
			}
			return false;
		}

		void Put(std::uint64_t a_at, std::uint64_t a_value)
		{
			for (auto& [base, bytes] : parts) {
				if (a_at >= base && a_at - base + sizeof(a_value) <= bytes.size()) {
					std::memcpy(bytes.data() + (a_at - base), &a_value, sizeof(a_value));
				}
			}
		}
	};
}

TEST("CrashTail: the ring is read newest first, in place, as far as asked")
{
	Trace::Ring ring{ 8 };
	for (std::uint32_t i = 0; i < 11; ++i) {
		ring.Push(1, i, 7, true, i, 0);
	}
	std::vector<std::uint32_t> frames;
	const auto                 take = [&](const Trace::Row& a_row) {
        frames.push_back(a_row.frame);
        return true;
	};
	CHECK(ring.Newest(100, take) == 0);
	CHECK((frames == std::vector<std::uint32_t>{ 10, 9, 8, 7, 6, 5, 4, 3 }));  // the older three were written over
	frames.clear();
	ring.Newest(2, take);
	CHECK((frames == std::vector<std::uint32_t>{ 10, 9 }));
	frames.clear();
	ring.Newest(100, [&](const Trace::Row& a_row) {
		frames.push_back(a_row.frame);
		return frames.size() < 3;
	});
	CHECK(frames.size() == 3);
	ring.Clear();
	frames.clear();
	ring.Newest(100, take);
	CHECK(frames.empty());
}

TEST("CrashTail: the last calls on any thread and on the faulting one, oldest first, none from after the fault")
{
	const auto  modules = Modules();
	const auto  scene = Scene(*modules);
	const auto  calls = std::make_unique<Tail::Calls>();
	Trace::Ring ring{ 256 };
	for (std::uint32_t i = 0; i < 100; ++i) {
		ring.Push(1, i, i % 10 == 0 ? 7 : 8, i % 10 == 0, 0xFF000801, 3, 1'000'000 + i, GAME + 0xC74310);
	}
	ring.Push(1, 999, 8, false, 0, 0, 2'000'001);
	Tail::Gather(ring, scene, *calls);
	CHECK(calls->lastCount == Tail::LAST_CALLS);
	CHECK(calls->last[0].frame == 99);
	CHECK(calls->ownCount == 10);  // all the thread has
	CHECK(calls->own[0].frame == 90);

	std::array<char, Tail::TEXT_SIZE> buffer{};
	Tail::Writer                      out{ buffer };
	Tail::PutCalls(out, *calls, scene);
	const std::string text{ out.Text() };
	CHECK(text.starts_with("The last 40 recorded calls before it, oldest first:\r\n  99.994 ms before  main  frame 60  Actor_Reset3D  tag FF000801  extra 3  from +C74310\r\n"));
	CHECK(text.find("The last 10 on the thread that faulted, oldest first:\r\n  100.000 ms before  main  frame 0 ") != std::string::npos);
	CHECK(text.find("frame 999") == std::string::npos);

	ring.Clear();
	Tail::Gather(ring, scene, *calls);
	Tail::Writer empty{ buffer };
	Tail::PutCalls(empty, *calls, scene);
	CHECK(empty.Text().starts_with("No recorded calls before it"));
}

TEST("CrashTail: a call says what isn't known, and a name can't break its line")
{
	const auto           modules = Modules();
	const auto           scene = Scene(*modules);
	std::array<char, 512> buffer{};
	Tail::Writer          out{ buffer };
	Tail::PutCall(out, { .frame = 5, .thread = 8, .tag = 0x14, .probe = 2, .time = 0, .caller = MOD + 0x1A2B }, scene);
	Tail::PutCall(out, { .frame = 5, .thread = 8, .probe = 3, .time = 1'999'990, .caller = 0x5000 }, scene);
	CHECK(out.Text() ==
		  "  ? ms before  thread 8  frame 5  bad?name  tag 00000014  extra 0  from SomeMod.dll+1A2B\r\n"
		  "  0.001 ms before  thread 8  frame 5  ?  tag 00000000  extra 0  from ?5000\r\n");

	std::array<char, 12> small{};
	small.fill('#');
	Tail::Writer cut{ std::span{ small }.first(8) };
	cut.Put("0123456789").Hex(255);
	CHECK(cut.Text() == "01234567");
	CHECK(small[8] == '#');
}

TEST("CrashTail: a tail with every line at its longest fits its buffer")
{
	auto modules = std::make_unique<Trace::ModuleMap>();
	modules->Add(MOD, 0x7FFFFFFF, std::string(100, 'M'), false);
	auto scene = Scene(*modules);
	scene.now = UINT64_MAX;
	scene.nameOf = [](std::size_t) noexcept { return std::string_view{ "NNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNNN" }; };
	const auto calls = std::make_unique<Tail::Calls>();
	const auto stack = std::make_unique<Tail::Stack>();
	const Trace::Row row{ .frame = UINT32_MAX, .thread = UINT32_MAX, .tag = UINT32_MAX, .extra = UINT32_MAX, .time = 1, .caller = MOD + 0x7FFFFFF0 };
	calls->last.fill(row);
	calls->own.fill(row);
	calls->lastCount = calls->last.size();
	calls->ownCount = calls->own.size();
	calls->skipped = UINT64_MAX;
	stack->found.fill(MOD + 0x7FFFFFF0);
	stack->count = stack->found.size();
	stack->looked = Tail::STACK_BYTES;
	std::array<char, Tail::TEXT_SIZE> buffer{};
	Tail::Writer                      out{ buffer };
	Tail::PutCalls(out, *calls, scene);
	Tail::PutStack(out, *stack, scene);
	CHECK(out.Text().size() + 1024 < buffer.size());  // the fault's line and the rest besides
}

TEST("CrashTail: what a return address has right before it")
{
	const auto call = [](std::initializer_list<std::uint8_t> a_end) {
		std::array<std::uint8_t, Tail::CALL_BYTES> bytes{};
		bytes.fill(0x90);
		std::copy(a_end.begin(), a_end.end(), bytes.end() - static_cast<std::ptrdiff_t>(a_end.size()));
		return Tail::EndsWithCall(bytes);
	};
	CHECK(call({ 0xE8, 1, 2, 3, 4 }));                       // call rel32
	CHECK(call({ 0xFF, 0xD0 }));                             // call rax
	CHECK(call({ 0xFF, 0x10 }));                             // call [rax]
	CHECK(call({ 0xFF, 0x50, 0x40 }));                       // call [rax+40]
	CHECK(call({ 0xFF, 0x14, 0xC8 }));                       // call [rax+rcx*8]
	CHECK(call({ 0xFF, 0x54, 0x24, 0x20 }));                 // call [rsp+20]
	CHECK(call({ 0xFF, 0x90, 0x78, 6, 0, 0 }));              // call [rax+678]
	CHECK(call({ 0xFF, 0x15, 1, 2, 3, 4 }));                 // call [rip+..]
	CHECK(call({ 0xFF, 0x94, 0x24, 1, 2, 3, 4 }));           // call [rsp+..]
	CHECK(call({ 0xFF, 0x14, 0xC5, 1, 2, 3, 4 }));           // call [rax*8+..]
	CHECK(!call({}));
	CHECK(!call({ 0xE9, 1, 2, 3, 4 }));                      // a jump
	CHECK(!call({ 0xFF, 0xE0 }));                            // jmp rax
	CHECK(!call({ 0xFF, 0x50 }));                            // cut before its displacement
}

TEST("CrashTail: the stack's scan keeps return addresses only, and stops where the stack can't be read")
{
	const auto modules = Modules();
	const auto scene = Scene(*modules);
	const auto stack = std::make_unique<Tail::Stack>();
	Memory     memory;
	memory.parts[0x10000] = std::vector<std::uint8_t>(0x2000);  // two pages of stack, nothing after
	auto& code = memory.parts[GAME + 0x1000] = std::vector<std::uint8_t>(0x100, 0x90);
	code[0x10] = 0xE8;  // a call: it returns to +1015
	auto& mod = memory.parts[MOD + 0x1000] = std::vector<std::uint8_t>(0x100, 0x90);
	mod[0x20] = 0xFF, mod[0x21] = 0xD0;  // returns to +1022
	auto& stub = memory.parts[STUBS] = std::vector<std::uint8_t>(0x100, 0x90);
	stub[0x40] = 0xFF, stub[0x41] = 0xD0;

	memory.Put(0x10FF0, GAME + 0x1015);  // under the stack pointer: gone
	memory.Put(0x11008, GAME + 0x1015);
	memory.Put(0x11010, GAME + 0x1050);    // in the code, no call before it
	memory.Put(0x11018, GAME + 0x300000);  // in the module, not readable
	memory.Put(0x11020, 1234);
	memory.Put(0x11028, MOD + 0x1022);
	memory.Put(0x11FF8, STUBS + 0x42);
	const auto runs = [](std::uint64_t) { return true; };
	Tail::Scan(0x11001, 0x20000, scene, memory, runs, *stack);
	REQUIRE(stack->count == 3);
	CHECK(stack->looked == 0xFF8);

	std::array<char, 1024> buffer{};
	Tail::Writer           out{ buffer };
	Tail::PutStack(out, *stack, scene);
	CHECK(out.Text().ends_with("returned):\r\n  +1015\r\n  SomeMod.dll+1022\r\n  stub+42\r\n"));
	CHECK(out.Text().find("not a call stack") != std::string_view::npos);

	Tail::Scan(0x11000, 0x20000, scene, memory, [](std::uint64_t a_at) { return a_at >= MOD; }, *stack);
	CHECK(stack->count == 1);  // the rest is in memory that can't run
	Tail::Scan(0x10000, 0x20000, scene, memory, runs, *stack);
	CHECK(stack->count == 4);
	Tail::Scan(0x90000, 0xA0000, scene, memory, runs, *stack);
	Tail::Writer none{ buffer };
	Tail::PutStack(none, *stack, scene);
	CHECK(none.Text() == "The faulting thread's stack can't be read\r\n");
	Tail::Scan(~std::uint64_t{ 0 }, 0x20000, scene, memory, runs, *stack);  // a pointer gone astray
	CHECK(stack->count == 0);

	for (std::uint64_t at = 0x10000; at < 0x12000; at += 8) {
		memory.Put(at, GAME + 0x1015);
	}
	Tail::Scan(0x10000, 0x20000, scene, memory, runs, *stack);
	CHECK(stack->count == Tail::MOST_ADDRESSES);
}

TEST("CrashTail: the log's line names the file with what led up to it")
{
	std::array<char, 448> buffer{};
	const std::string     line{ buffer.data(), Plugin::Text::FaultLine(buffer, { .dropped = 3, .tail = "X-crash.txt" }) };
	CHECK(line.find(" dropped 3, what led up to it in X-crash.txt (first chance") != std::string::npos);
	CHECK(line.ends_with("\r\n"));
}
