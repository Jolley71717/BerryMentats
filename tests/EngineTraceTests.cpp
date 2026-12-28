// The engine trace (src/trace, docs/ENGINE-TRACE.md): its probe table, the stubs' machine code (built, then run on this
// machine against functions written here as bytes), the counters, the ring, the filter, the dump's lines and the order
// checks a rig plan asks for.

#include "Samples.h"
#include "SourceTree.h"
#include "Test.h"

#include "trace/Mark.h"
#include "trace/Probes.h"
#include "trace/Record.h"
#include "trace/Stub.h"

#include <cctype>
#include <stdexcept>
#include <tuple>

#if defined(_WIN32) && defined(_M_X64)
#	include <Windows.h>
#	undef ERROR
#endif

namespace
{
	using Trace::Probes::COUNT;
	using Trace::Probes::Kind;
	using Trace::Probes::PROBES;

	std::uint16_t Index(std::string_view a_name)
	{
		const auto i = Trace::Probes::Find(a_name);
		REQUIRE(i < COUNT);
		return static_cast<std::uint16_t>(i);
	}
}

TEST("EngineTrace: every probe has a name of its own, and what it patches is described whole")
{
	std::set<std::string_view>                          names;
	std::set<std::tuple<Kind, std::uint32_t, std::uint32_t>> places;
	std::set<std::uint32_t>                             marks;
	for (const auto& p : PROBES) {
		CHECK(!p.name.empty());
		CHECK(std::ranges::all_of(p.name, [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }));
		CHECK(names.insert(p.name).second);
		CHECK(!p.what.empty());
		switch (p.kind) {
		case Kind::kEntry:
			// A rel32 jump's five bytes at least, and whole instructions only: the table names each one in its comment.
			CHECK(p.movedSize >= Trace::Stub::JUMP_SIZE);
			CHECK(p.movedSize <= Trace::Probes::MAX_MOVED);
			CHECK(p.ripDisp == 0 || p.ripDisp + 4 <= p.movedSize);
			CHECK(p.id != 0 && p.rva != 0 && p.at == 0 && p.target == 0);
			break;
		case Kind::kWrap:
			// A thunk's whole instructions, no rip-relative read; no tag (its rows are entered and returned).
			CHECK(p.movedSize >= Trace::Stub::JUMP_SIZE);
			CHECK(p.movedSize <= Trace::Probes::MAX_MOVED);
			CHECK(p.ripDisp == 0);
			CHECK(p.id != 0 && p.rva != 0 && p.at != 0 && p.target == 0);
			CHECK(p.tag.from == Trace::Probes::From::kNone && !p.actor);
			break;
		case Kind::kCall:
			CHECK(p.id != 0 && p.at != 0 && p.target != 0 && p.movedSize == 0);
			break;
		case Kind::kSlot:
			CHECK(p.id != 0 && p.target != 0 && p.movedSize == 0);
			break;
		case Kind::kMark:
			CHECK(p.id == 0 && p.movedSize == 0);
			CHECK(marks.insert(static_cast<std::uint32_t>(p.mark)).second);
			CHECK(Trace::Probes::FindMark(static_cast<std::uint32_t>(p.mark)) < COUNT);
			break;
		}
		if (p.kind != Kind::kMark) {
			CHECK(places.insert({ p.kind, p.id, p.at }).second);
		}
		// Only an actor's tag can be filtered by actor.
		if (p.actor && p.kind != Kind::kMark) {
			CHECK(p.tag.as == Trace::Probes::As::kForm);
		}
	}
	CHECK(Trace::Probes::FindMark(0) == COUNT);
	CHECK(Trace::Probes::Find("no such probe") == COUNT);
}

// Two probes whose patches share an address or overlap would send one place's calls through one stub (or a stub into the
// middle of another's jump), so their counts could match or one could count the other's calls.
TEST("EngineTrace: no two probes patch the same bytes, and no probe counts the calls another one patches")
{
	struct Bytes
	{
		std::string_view name;
		std::uint64_t    begin = 0, end = 0;  // by RVA, end past the last byte written
	};
	std::vector<Bytes> written;
	for (const auto& p : PROBES) {
		switch (p.kind) {
		case Kind::kEntry:
		case Kind::kWrap:
			// The jump goes over the first five bytes, and the rest of the moved instructions are never run there again.
			written.push_back({ p.name, p.rva, std::uint64_t{ p.rva } + p.movedSize });
			break;
		case Kind::kCall:
			written.push_back({ p.name, p.rva, std::uint64_t{ p.rva } + Trace::Stub::JUMP_SIZE });
			break;
		case Kind::kSlot:
			written.push_back({ p.name, p.rva + std::uint64_t{ 8 } * p.at, p.rva + std::uint64_t{ 8 } * p.at + 8 });
			break;
		case Kind::kMark:
			break;
		}
	}
	for (std::size_t a = 0; a < written.size(); ++a) {
		CHECK(written[a].begin < written[a].end);
		for (std::size_t b = a + 1; b < written.size(); ++b) {
			if (written[a].begin < written[b].end && written[b].begin < written[a].end) {
				Test::Fail(__FILE__, __LINE__, std::format("{} and {} patch the same bytes", written[a].name, written[b].name));
			}
		}
	}
	// A call or a slot probe goes on to a function. An entry probe of that same function would count each of its calls too.
	for (const auto& p : PROBES) {
		if (p.kind != Kind::kCall && p.kind != Kind::kSlot) {
			continue;
		}
		for (const auto& q : PROBES) {
			if (q.kind == Kind::kEntry && q.rva == p.target) {
				Test::Fail(__FILE__, __LINE__, std::format("{} goes on to {}'s function, so both count the same calls", p.name, q.name));
			}
		}
	}
}

TEST("EngineTrace: every probe's stub passes its own number, and two probes' stubs differ only in it")
{
	constexpr std::array<std::uint8_t, 5> moved{ 0x48, 0x89, 0x5C, 0x24, 0x08 };
	constexpr std::uintptr_t              on = 0x1122334455667788, record = 0x0102030405060708, next = 0x7FF612345678;
	const auto                            number = [](std::uint32_t a_probe) {
        return std::array<std::uint8_t, 5>{ 0xB9, static_cast<std::uint8_t>(a_probe), static_cast<std::uint8_t>(a_probe >> 8), static_cast<std::uint8_t>(a_probe >> 16),
            static_cast<std::uint8_t>(a_probe >> 24) };
	};
	const auto first = Trace::Stub::Build(0, on, record, moved, next);
	REQUIRE(first);
	for (std::uint32_t i = 0; i < Trace::Probes::CAPACITY; ++i) {
		for (const bool wrap : { false, true }) {
			const auto code = Trace::Stub::Build(i, on, record, moved, next, {}, wrap);
			REQUIRE(code);
			const auto bytes = code->View();
			const auto at = std::ranges::search(bytes, number(i));
			REQUIRE(at.size() == 5);
			if (wrap) {
				// As it returns, the same number with Stub::EXIT.
				CHECK(std::ranges::search(bytes, number(i | Trace::Stub::EXIT)).size() == 5);
				continue;
			}
			// Against probe 0's stub: the same bytes but the four of the number.
			const auto offset = static_cast<std::size_t>(at.begin() - bytes.begin()) + 1;
			REQUIRE(bytes.size() == first->size);
			for (std::size_t k = 0; k < bytes.size(); ++k) {
				if (k < offset || k >= offset + 4) {
					CHECK(bytes[k] == first->bytes[k]);
				}
			}
		}
	}
}

TEST("EngineTrace: every probe number, the table's and the picked ones', counts into a counter of its own")
{
	Trace::Recorder r;
	r.on = 1;
	for (std::size_t i = 0; i < Trace::Probes::CAPACITY; ++i) {
		r.Select(i, true);
	}
	const auto times = [](std::size_t a_probe) { return a_probe % 7 + 1; };
	for (std::size_t i = 0; i < Trace::Probes::CAPACITY; ++i) {
		for (std::size_t n = 0; n < times(i); ++n) {
			r.Record(i, static_cast<std::uint32_t>(i), 100, i % 2 == 0, 0x14, 0);
		}
	}
	for (std::size_t i = 0; i < Trace::Probes::CAPACITY; ++i) {
		const auto s = r.Read(i);
		CHECK(s.calls == times(i));
		CHECK(s.first == i);
		CHECK(s.last == i);
		CHECK((i % 2 == 0 ? s.main : s.other) == times(i));
	}
}

TEST("EngineTrace: an argument is kept at its own width, so a bool the caller set as one byte reads 0 or 1")
{
	using Trace::Probes::As;
	using Trace::Probes::Value;
	// AIProcess_Update3dModel's bool as PlayerCharacter::Update passes it (mov r8b,1, the rest of r8 left as it was).
	CHECK(Value(As::kByte, 0x00007FF6D0498001) == 1);
	CHECK(Value(As::kWord, 0xDEADBEEF00010014) == 0x14);
	CHECK(Value(As::kInt, 0xDEADBEEF00010014) == 0x10014);
	CHECK(Value(As::kPtr, 0xDEADBEEF00010014) == 0x10014);
}

TEST("EngineTrace: every probe's ID is spelled out in the game's Game.cpp as a REL::ID with its +RVA, for the address checks")
{
	const auto root = SourceTree::Root();
	REQUIRE(root);
	const auto source = SourceTree::Read(*root / "src" / Samples::FOLDER / "Game.cpp");
	REQUIRE(!source.empty());
	for (const auto& p : PROBES) {
		if (p.kind == Kind::kMark) {
			continue;
		}
		const auto id = std::format("REL::ID{{ {} }},", p.id);
		const auto at = source.find(id);
		if (at == std::string::npos) {
			Test::Fail(__FILE__, __LINE__, std::string{ p.name } + ": " + id + " is not in Game.cpp");
			continue;
		}
		const auto line = source.substr(at, source.find('\n', at) - at);
		const auto rva = std::format("+{:X}", p.kind == Kind::kCall || p.kind == Kind::kWrap ? p.rva - p.at : p.rva);
		if (line.find(rva) == std::string::npos) {
			Test::Fail(__FILE__, __LINE__, std::string{ p.name } + ": its REL::ID line does not name " + rva);
		}
	}
}

TEST("EngineTrace: a stub records, then goes on to where it was built to, with the moved instructions between")
{
	constexpr std::array<std::uint8_t, 5> moved{ 0x48, 0x89, 0x5C, 0x24, 0x08 };
	constexpr std::uintptr_t              on = 0x1122334455667788, record = 0x0102030405060708, next = 0x7FF612345678;
	const auto                            code = Trace::Stub::Build(7, on, record, moved, next);
	REQUIRE(code);
	REQUIRE(code->size <= Trace::Stub::SIZE);
	const auto bytes = code->View();
	// The flag's address and the recorder's are in it as immediates; the probe's number is the ecx it passes.
	std::uint64_t imm = 0;
	std::memcpy(&imm, bytes.data() + 3, 8);
	CHECK(imm == on);
	CHECK(std::ranges::search(bytes, std::array<std::uint8_t, 5>{ 0xB9, 7, 0, 0, 0 }).size() == 5);
	// The je skips to the moved bytes, which come right before the 14-byte jump on.
	std::int32_t skip = 0;
	std::memcpy(&skip, bytes.data() + 17, 4);
	const auto movedAt = bytes.size() - 14 - moved.size();
	CHECK(21 + static_cast<std::size_t>(skip) == movedAt);
	CHECK(std::ranges::equal(bytes.subspan(movedAt, moved.size()), moved));
	CHECK(std::ranges::equal(bytes.subspan(bytes.size() - 14, 6), std::array<std::uint8_t, 6>{ 0xFF, 0x25, 0, 0, 0, 0 }));
	std::memcpy(&imm, bytes.data() + bytes.size() - 8, 8);
	CHECK(imm == next);

	// Too many moved bytes, or a rip-relative read whose disp32 is past them: no stub.
	std::array<std::uint8_t, Trace::Stub::MAX_MOVED + 1> tooMany{};
	CHECK(!Trace::Stub::Build(0, on, record, tooMany, next));
	CHECK(!Trace::Stub::Build(0, on, record, moved, next, { .stub = 0x1000, .movedFrom = 0x2000, .ripDisps = 1u << 3 }));
}

TEST("EngineTrace: the unwind data describes the stub's save as built, push by push, and a wrap's frame")
{
	constexpr std::array<std::uint8_t, 5> moved{ 0x48, 0x8B, 0xD1, 0x33, 0xC9 };
	const auto                            code = Trace::Stub::Build(7, 0x1000, 0x2000, moved, 0x3000);
	REQUIRE(code);
	const auto bytes = code->View();
	// The save, from saveBegin: pushfq, push rax, rcx, rdx, r8..r11, sub rsp,0x98; the unwind codes end where each does.
	constexpr std::array<std::uint8_t, 19> save{ 0x9C, 0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00 };
	CHECK(code->saveBegin == 21);
	CHECK(std::ranges::equal(bytes.subspan(code->saveBegin, save.size()), save));
	const auto& u = Trace::Stub::SAVE_UNWIND;
	CHECK(u[0] == 1 && u[1] == save.size() && u[2] == 10 && u[3] == 0);
	constexpr std::array<std::uint8_t, 8> ends{ 12, 10, 8, 6, 4, 3, 2, 1 };  // each push's end, latest first
	CHECK(u[4] == 19 && u[5] == 0x01 && u[6] == 0x98 / 8 && u[7] == 0);
	for (std::size_t i = 0; i < ends.size(); ++i) {
		CHECK(u[8 + 2 * i] == ends[i]);
		CHECK(u[9 + 2 * i] == 0x02);
	}
	// The range ends before rsp moves back: at `add rsp, 0x98`.
	CHECK(std::ranges::equal(bytes.subspan(code->saveEnd, 7), std::array<std::uint8_t, 7>{ 0x48, 0x81, 0xC4, 0x98, 0x00, 0x00, 0x00 }));
	CHECK(code->wrapBegin == code->wrapEnd);

	const auto wrap = Trace::Stub::Build(7, 0x1000, 0x2000, moved, 0x3000, {}, true);
	REQUIRE(wrap);
	REQUIRE(wrap->size <= Trace::Stub::SIZE);
	const auto w = wrap->View();
	CHECK(wrap->wrapEnd > wrap->wrapBegin);
	CHECK(std::ranges::equal(w.subspan(wrap->wrapBegin, 4), std::array<std::uint8_t, 4>{ 0x48, 0x83, 0xEC, 0x58 }));
	CHECK(Trace::Stub::WRAP_UNWIND[1] == 4 && Trace::Stub::WRAP_UNWIND[4] == 4 && Trace::Stub::WRAP_UNWIND[5] == (2 | (((0x58 - 8) / 8) << 4)));
	CHECK(std::ranges::equal(w.subspan(wrap->wrapEnd - 5, 5), std::array<std::uint8_t, 5>{ 0x48, 0x83, 0xC4, 0x58, 0xC3 }));  // add rsp, 0x58; ret
	std::uint64_t next = 0;
	std::memcpy(&next, w.data() + wrap->wrapEnd, 8);
	CHECK(next == 0x3000);
	// The exit call passes the probe with EXIT.
	CHECK(std::ranges::search(w, std::array<std::uint8_t, 5>{ 0xB9, 7, 0, 0, 0x80 }).size() == 5);
}

TEST("EngineTrace: a timed stub fits its room with the longest moved instructions, and its one stretch of unwind data is its frame")
{
	std::array<std::uint8_t, Trace::Stub::MAX_MOVED> most{};
	most.fill(0x90);
	const auto code = Trace::Stub::BuildTimed(7, 0x1000, 0x2000, most, 0x3000);
	REQUIRE(code);
	REQUIRE(code->size <= Trace::Stub::TIMED_SIZE);
	const auto     bytes = code->View();
	constexpr auto FRAME = static_cast<std::uint8_t>(Trace::Stub::detail::FRAME);
	constexpr auto FRAME_HIGH = static_cast<std::uint8_t>(Trace::Stub::detail::FRAME >> 8);
	CHECK(code->saveBegin == code->saveEnd);
	CHECK(code->wrapBegin == 21);
	CHECK(std::ranges::equal(bytes.subspan(code->wrapBegin, 7), std::array<std::uint8_t, 7>{ 0x48, 0x81, 0xEC, FRAME, FRAME_HIGH, 0, 0 }));
	CHECK(std::ranges::equal(bytes.subspan(code->wrapEnd - 7u, 7), std::array<std::uint8_t, 7>{ 0x48, 0x81, 0xC4, FRAME, FRAME_HIGH, 0, 0 }));
	const auto& u = Trace::Stub::TIMED_UNWIND;
	CHECK(u[0] == 1 && u[1] == 7 && u[2] == 2 && u[3] == 0);
	CHECK(u[4] == 7 && u[5] == 0x01 && u[6] * 8u == Trace::Stub::detail::FRAME && u[7] == 0);
	// Off, it goes straight to the moved instructions, past the frame.
	std::int32_t skip = 0;
	std::memcpy(&skip, bytes.data() + 17, 4);
	CHECK(21 + static_cast<std::size_t>(skip) == code->wrapEnd);
	CHECK(code->size == code->wrapEnd + most.size() + 14);
	CHECK(std::ranges::search(bytes, std::array<std::uint8_t, 5>{ 0xB9, 7, 0, 0, 0x40 }).size() == 5);
	CHECK(std::ranges::search(bytes, std::array<std::uint8_t, 5>{ 0xB9, 7, 0, 0, 0x80 }).size() == 5);
	// The same refusals as a plain one's.
	std::array<std::uint8_t, Trace::Stub::MAX_MOVED + 1> tooMany{};
	CHECK(!Trace::Stub::BuildTimed(0, 0, 0, tooMany, 0));
	CHECK(!Trace::Stub::BuildTimed(0, 0, 0, std::span{ most }.first(5), 0, { .stub = 0x1000, .movedFrom = 0x2000, .ripDisps = 1u << 3 }));
}

TEST("EngineTrace: a rip-relative read moved to a stub still reads the same place, or the stub is refused out of its reach")
{
	// mov rax, [rip+0x100] at 0x140001000: reads 0x140001107.
	constexpr std::array<std::uint8_t, 7> moved{ 0x48, 0x8B, 0x05, 0x00, 0x01, 0x00, 0x00 };
	constexpr std::uintptr_t              from = 0x140001000;
	constexpr std::uintptr_t              stub = 0x150000000;
	const auto                            code = Trace::Stub::Build(1, 0, 0, moved, from + 7, { .stub = stub, .movedFrom = from, .ripDisps = 1u << 3 });
	REQUIRE(code);
	const auto   movedAt = code->size - 14 - moved.size();
	std::int32_t disp = 0;
	std::memcpy(&disp, code->bytes.data() + movedAt + 3, 4);
	CHECK(stub + movedAt + 7 + static_cast<std::int64_t>(disp) == from + 7 + 0x100);
	// 3 GB away the disp32 can't reach.
	CHECK(!Trace::Stub::Build(1, 0, 0, moved, from + 7, { .stub = from + 0xC0000000ull, .movedFrom = from, .ripDisps = 1u << 3 }));
}

TEST("EngineTrace: the 5-byte jump and call reach 2 GB either way, and a call's target is read back")
{
	const auto jump = Trace::Stub::Jump(0x140001000, 0x140002000);
	REQUIRE(jump);
	CHECK((*jump)[0] == 0xE9);
	const auto call = Trace::Stub::CallTo(0x140001000, 0x13F000000);
	REQUIRE(call);
	CHECK((*call)[0] == 0xE8);
	CHECK(Trace::Stub::CallTarget(*call, 0x140001000) == std::optional<std::uintptr_t>{ 0x13F000000 });
	CHECK(!Trace::Stub::CallTarget(*jump, 0x140001000));
	CHECK(!Trace::Stub::Jump(0x140001000, 0x140001000 + 0x80000000ull + 5));
	CHECK(Trace::Stub::Jump(0x140001000, 0x140001000 + 0x7FFFFFFFull + 5));
}

#if defined(_WIN32) && defined(_M_X64)
namespace
{
	struct Seen
	{
		std::uint32_t              probe = 0xFFFFFFFF;
		std::uint64_t              rcx = 0, rdx = 0, r8 = 0, r9 = 0;
		int                        calls = 0;
		std::vector<std::uint32_t> probes;
		std::vector<std::uint64_t> callers;                   // the return address each call came with
		std::uintptr_t             stubFrom = 0, stubTo = 0;  // where the stub is, for the stack walk
		bool                       walked = false;            // the walk went from the stub on to this test's code
		int                        walks = 0;                 // how many did
		std::uint64_t              answer = 0;                // what a timed stub is told as the function is entered (TAKEN, or 0)
	};
	Seen seen;

	// A stack walk from here as the exception dispatch, a debugger or a crash dump's walker takes one (RtlVirtualUnwind,
	// frame by frame, with RtlLookupFunctionEntry, which reads the tables RtlAddFunctionTable added): with the stub's
	// unwind data, the frame after the stub's is its caller's, in this executable. Without it the stub is taken for a
	// leaf and the walk reads a saved register as the return address.
	void Walk()
	{
		CONTEXT context{};
		RtlCaptureContext(&context);
		HMODULE self = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&Walk), &self);
		for (int frame = 0; frame < 16; ++frame) {
			const bool inStub = context.Rip >= seen.stubFrom && context.Rip < seen.stubTo;
			DWORD64    base = 0;
			const auto function = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
			if (!function) {
				if (inStub) {
					return;  // no unwind data: not walked
				}
				context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);  // a leaf
				context.Rsp += 8;
				continue;
			}
			void*   handler = nullptr;
			DWORD64 establisher = 0;
			RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, function, &context, &handler, &establisher, nullptr);
			if (inStub) {
				HMODULE next = nullptr;
				GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(context.Rip), &next);
				seen.walked = next != nullptr && next == self;
				seen.walks += seen.walked;
				return;
			}
		}
	}

	// Whether a_address is this executable's code.
	bool InThisProgram(std::uint64_t a_address)
	{
		HMODULE of = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(a_address), &of);
		return of != nullptr && of == GetModuleHandleW(nullptr);
	}

	// What a stub calls. It uses floats and the volatile registers on purpose: the stub must put back what it touches.
	std::uint64_t TestRecord(std::uint32_t a_probe, std::uint64_t a_rcx, std::uint64_t a_rdx, std::uint64_t a_r8, std::uint64_t a_r9, std::uint64_t a_caller)
	{
		volatile double clobber = std::sqrt(static_cast<double>(a_rcx % 1000) + 2.5) * 3.25;
		volatile float  more = static_cast<float>(clobber) / 7.0f;
		(void)more;
		seen.probe = a_probe;
		seen.rcx = a_rcx;
		seen.rdx = a_rdx;
		seen.r8 = a_r8;
		seen.r9 = a_r9;
		seen.callers.push_back(a_caller);
		++seen.calls;
		seen.probes.push_back(a_probe);
		if (seen.stubFrom != 0) {
			Walk();
		}
		return seen.answer;
	}

	struct Executable
	{
		std::uint8_t* at = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		std::array<RUNTIME_FUNCTION, 2> table{};
		bool                            registered = false;

		~Executable()
		{
			if (registered) {
				RtlDeleteFunctionTable(table.data());
			}
			VirtualFree(at, 0, MEM_RELEASE);
		}

		// The stub at a_offset given its unwind data, as Trace.cpp does (the data at 0xF00 and 0xF20 of this memory).
		void Unwind(std::size_t a_offset, const Trace::Stub::Code& a_code)
		{
			Put(0xF00, Trace::Stub::SAVE_UNWIND);
			Put(0xF20, Trace::Stub::WRAP_UNWIND);
			const auto rva = static_cast<DWORD>(a_offset);
			table[0] = { .BeginAddress = rva + a_code.saveBegin, .EndAddress = rva + a_code.saveEnd, .UnwindData = 0xF00 };
			DWORD count = 1;
			if (a_code.wrapEnd > a_code.wrapBegin) {
				table[1] = { .BeginAddress = rva + a_code.wrapBegin, .EndAddress = rva + a_code.wrapEnd, .UnwindData = 0xF20 };
				count = 2;
			}
			registered = RtlAddFunctionTable(table.data(), count, Address(0)) != FALSE;
		}

		// A timed stub's one stretch (the data at 0xF30).
		void UnwindTimed(std::size_t a_offset, const Trace::Stub::Code& a_code)
		{
			Put(0xF30, Trace::Stub::TIMED_UNWIND);
			const auto rva = static_cast<DWORD>(a_offset);
			table[0] = { .BeginAddress = rva + a_code.wrapBegin, .EndAddress = rva + a_code.wrapEnd, .UnwindData = 0xF30 };
			registered = RtlAddFunctionTable(table.data(), 1, Address(0)) != FALSE;
		}

		void Put(std::size_t a_offset, std::span<const std::uint8_t> a_bytes) { std::memcpy(at + a_offset, a_bytes.data(), a_bytes.size()); }
		std::uintptr_t Address(std::size_t a_offset) const { return reinterpret_cast<std::uintptr_t>(at + a_offset); }
	};
}

TEST("EngineTrace: an entry probe's stub, run: the function gets its five arguments and returns its own value, and the recorder its registers")
{
	Executable mem;
	REQUIRE(mem.at);
	// sum5(a, b, c, d, e) = a + b + c + d + e, beginning mov [rsp+8],rbx (the prologue moved) and keeping rbx.
	constexpr std::array<std::uint8_t, 26> sum5{ 0x48, 0x89, 0x5C, 0x24, 0x08,  // mov [rsp+8], rbx
		0x48, 0x8D, 0x04, 0x11,                                                    // lea rax, [rcx+rdx]
		0x4C, 0x01, 0xC0,                                                          // add rax, r8
		0x4C, 0x01, 0xC8,                                                          // add rax, r9
		0x48, 0x03, 0x44, 0x24, 0x28,                                              // add rax, [rsp+0x28]
		0x48, 0x8B, 0x5C, 0x24, 0x08,                                              // mov rbx, [rsp+8]
		0xC3 };
	mem.Put(0, sum5);
	std::atomic<std::uint8_t> on{ 1 };
	const auto                stubAt = mem.Address(0x1000);
	const auto code = Trace::Stub::Build(42, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), std::span{ sum5 }.first(5), mem.Address(5),
		{ .stub = stubAt, .movedFrom = mem.Address(0) });
	REQUIRE(code);
	mem.Put(0x1000, code->View());
	mem.Unwind(0x1000, *code);
	REQUIRE(mem.registered);
	const auto jump = Trace::Stub::Jump(mem.Address(0), stubAt);
	REQUIRE(jump);
	mem.Put(0, *jump);
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x2000);

	using Sum5 = std::int64_t (*)(std::int64_t, std::int64_t, std::int64_t, std::int64_t, std::int64_t);
	const auto fn = reinterpret_cast<Sum5>(mem.at);
	seen = {};
	seen.stubFrom = stubAt;
	seen.stubTo = stubAt + Trace::Stub::SIZE;
	CHECK(fn(1, 20, 300, 4000, 50000) == 54321);
	CHECK(seen.calls == 1);
	CHECK(seen.probe == 42);
	CHECK(seen.rcx == 1);
	CHECK(seen.rdx == 20);
	CHECK(seen.r8 == 300);
	CHECK(seen.r9 == 4000);
	CHECK(seen.walked);  // a stack walk inside the recorder steps over the stub to this test
	REQUIRE(seen.callers.size() == 1);
	CHECK(InThisProgram(seen.callers[0]));  // called from here: the return address the test's own call pushed

	// Off: the same answer, and nothing recorded.
	on = 0;
	CHECK(fn(-5, 5, 7, 8, 9) == 24);
	CHECK(seen.calls == 1);
	seen = {};
}

TEST("EngineTrace: a wrap probe's stub, run: the function gets its arguments and returns its value, entered and returned are recorded")
{
	Executable mem;
	REQUIRE(mem.at);
	// four(a, b, c, d) = a + b + c + d, its first two instructions moved (no rsp in them, as a wrap needs).
	constexpr std::array<std::uint8_t, 13> four{ 0x48, 0x89, 0xC8,  // mov rax, rcx
		0x48, 0x01, 0xD0,                                            // add rax, rdx
		0x4C, 0x01, 0xC0,                                            // add rax, r8
		0x4C, 0x01, 0xC8,                                            // add rax, r9
		0xC3 };
	mem.Put(0, four);
	// mad(a, b, c) = (a + b) * c in xmm registers, its first two instructions moved: a float result through the exit.
	constexpr std::array<std::uint8_t, 15> mad{ 0x0F, 0x28, 0xD8,  // movaps xmm3, xmm0
		0xF3, 0x0F, 0x58, 0xD9,                                      // addss xmm3, xmm1
		0xF3, 0x0F, 0x59, 0xDA,                                      // mulss xmm3, xmm2
		0x0F, 0x28, 0xC3,                                            // movaps xmm0, xmm3
		0xC3 };
	mem.Put(0x100, mad);
	std::atomic<std::uint8_t> on{ 1 };
	const auto                stubAt = mem.Address(0x1000);
	const auto code = Trace::Stub::Build(5, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), std::span{ four }.first(6), mem.Address(6),
		{ .stub = stubAt, .movedFrom = mem.Address(0) }, true);
	REQUIRE(code);
	mem.Put(0x1000, code->View());
	mem.Unwind(0x1000, *code);
	REQUIRE(mem.registered);
	mem.Put(0, *Trace::Stub::Jump(mem.Address(0), stubAt));
	const auto madStub = mem.Address(0x1200);
	const auto madCode = Trace::Stub::Build(6, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), std::span{ mad }.first(7),
		mem.Address(0x107), { .stub = madStub, .movedFrom = mem.Address(0x100) }, true);
	REQUIRE(madCode);
	mem.Put(0x1200, madCode->View());
	mem.Put(0x100, *Trace::Stub::Jump(mem.Address(0x100), madStub));
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x2000);

	using Four = std::int64_t (*)(std::int64_t, std::int64_t, std::int64_t, std::int64_t);
	seen = {};
	seen.stubFrom = stubAt;
	seen.stubTo = stubAt + Trace::Stub::SIZE;
	CHECK(reinterpret_cast<Four>(mem.at)(1, 20, 300, 4000) == 4321);
	REQUIRE(seen.probes.size() == 2);
	CHECK(seen.probes[0] == 5);
	CHECK(seen.probes[1] == (5 | Trace::Stub::EXIT));
	CHECK(seen.rcx == 0 && seen.rdx == 0 && seen.r8 == 0 && seen.r9 == 0);  // the exit passes no arguments
	CHECK(InThisProgram(seen.callers[0]));
	CHECK(seen.callers[1] == 0);  // nor a caller
	CHECK(seen.walked);    // walked from the exit's call, through the wrap's frame, to this test

	seen = {};
	using Mad = float (*)(float, float, float);
	CHECK(reinterpret_cast<Mad>(mem.at + 0x100)(1.5f, 2.5f, 3.0f) == 12.0f);
	CHECK(seen.probes.size() == 2);

	// Off: the same answers, nothing recorded on the way in or out.
	on = 0;
	seen = {};
	CHECK(reinterpret_cast<Four>(mem.at)(-5, 5, 7, 8) == 15);
	CHECK(reinterpret_cast<Mad>(mem.at + 0x100)(1.0f, 1.0f, 2.0f) == 4.0f);
	CHECK(seen.calls == 0);
}

namespace
{
	// A function at 0 of a_mem, its first a_moved bytes moved to a timed stub at 0x1000 for probe 11.
	std::optional<Trace::Stub::Code> PutTimed(Executable& a_mem, std::span<const std::uint8_t> a_function, std::size_t a_moved, const std::atomic<std::uint8_t>& a_on)
	{
		a_mem.Put(0, a_function);
		const auto stub = a_mem.Address(0x1000);
		auto       code = Trace::Stub::BuildTimed(11, reinterpret_cast<std::uintptr_t>(&a_on), reinterpret_cast<std::uintptr_t>(&TestRecord), a_function.first(a_moved),
			a_mem.Address(a_moved), { .stub = stub, .movedFrom = a_mem.Address(0) });
		if (code) {
			a_mem.Put(0x1000, code->View());
			a_mem.UnwindTimed(0x1000, *code);
			a_mem.Put(0, *Trace::Stub::Jump(a_mem.Address(0), stub));
			FlushInstructionCache(GetCurrentProcess(), a_mem.at, 0x2000);
		}
		return code;
	}

	void Expect(const Executable& a_mem, std::uint64_t a_answer)
	{
		seen = {};
		seen.answer = a_answer;
		seen.stubFrom = a_mem.Address(0x1000);
		seen.stubTo = seen.stubFrom + Trace::Stub::TIMED_SIZE;
	}

	// ends(a, ..., t) = a + e + t of twenty arguments, beginning mov [rsp+8],rbx: the first, the first on the stack, the
	// last one a timed stub copies. It uses rbx and takes it back from where the first instruction put it.
	constexpr std::array<std::uint8_t, 30> ends{ 0x48, 0x89, 0x5C, 0x24, 0x08,  // mov [rsp+8], rbx
		0x48, 0x89, 0xCB,                                                          // mov rbx, rcx
		0x48, 0x89, 0xD8,                                                          // mov rax, rbx
		0x48, 0x03, 0x44, 0x24, 0x28,                                              // add rax, [rsp+0x28]
		0x48, 0x03, 0x84, 0x24, 0xA0, 0x00, 0x00, 0x00,                            // add rax, [rsp+0xA0]
		0x48, 0x8B, 0x5C, 0x24, 0x08,                                              // mov rbx, [rsp+8]
		0xC3 };
	static_assert(0x28 + 8 * (Trace::Stub::ARGS - 1) == 0xA0);

	std::int64_t CallEnds(const void* a_at)
	{
		using I = std::int64_t;
		using Ends = I (*)(I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I, I);
		return reinterpret_cast<Ends>(a_at)(1, -1, -2, -3, 20, -4, -5, -6, -7, -8, -9, -10, -11, -12, -13, -14, -15, -16, -17, 300);
	}

	std::int64_t Throwing(std::int64_t a_value)
	{
		if (a_value == 7) {
			throw std::runtime_error("through the stub");
		}
		return a_value;
	}
}

TEST("EngineTrace: a timed stub, run: a prologue that writes the shadow space and twenty arguments, entered and returned recorded")
{
	Executable mem;
	REQUIRE(mem.at);
	std::atomic<std::uint8_t> on{ 1 };
	REQUIRE(PutTimed(mem, ends, 5, on));
	REQUIRE(mem.registered);

	constexpr auto ticket = Trace::Stub::TAKEN | 0xFF000801;
	Expect(mem, ticket);
	CHECK(CallEnds(mem.at) == 321);
	REQUIRE(seen.probes.size() == 2);
	CHECK(seen.probes[0] == (11 | Trace::Stub::TIMED));
	CHECK(seen.probes[1] == (11 | Trace::Stub::EXIT));
	CHECK(InThisProgram(seen.callers[0]));
	CHECK(seen.callers[1] == 0);
	CHECK(seen.rcx == ticket && seen.rdx == 0 && seen.r8 == 0 && seen.r9 == 0);  // the exit hands back what the entry was told
	CHECK(seen.walks == 2);  // a stack walk steps over the stub to this test from both

	// Not taken (a probe not selected): the function runs as from a plain stub, and its return is not asked about.
	Expect(mem, 0);
	CHECK(CallEnds(mem.at) == 321);
	CHECK(seen.probes.size() == 1);
	CHECK(seen.rcx == 1 && seen.r9 == static_cast<std::uint64_t>(-3));

	// Off: nothing recorded.
	on = 0;
	Expect(mem, ticket);
	CHECK(CallEnds(mem.at) == 321);
	CHECK(seen.calls == 0);
	seen = {};
}

TEST("EngineTrace: a timed stub near the end of its stack copies nothing past it, and the function still runs")
{
	Executable mem;
	REQUIRE(mem.at);
	std::atomic<std::uint8_t> on{ 1 };
	REQUIRE(PutTimed(mem, ends, 5, on));
	// The system's word for where this thread's stack begins, moved below the caller for one call.
	auto* const tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
	const auto  base = tib->StackBase;
	Expect(mem, Trace::Stub::TAKEN);
	seen.stubFrom = seen.stubTo = 0;  // no walk
	seen.callers.reserve(4);
	seen.probes.reserve(4);
	tib->StackBase = static_cast<std::uint8_t*>(tib->StackLimit) + 1;
	const auto answer = CallEnds(mem.at);
	tib->StackBase = base;
	CHECK(answer == 321);
	CHECK(seen.probes.size() == 1);  // entered, not timed

	// A thread whose first function is the probed one: as near the real end as a call can be.
	Executable first;
	REQUIRE(first.at);
	constexpr std::array<std::uint8_t, 9> twice{ 0x48, 0x89, 0x4C, 0x24, 0x08,  // mov [rsp+8], rcx
		0x8D, 0x04, 0x09,                                                          // lea eax, [rcx+rcx]
		0xC3 };
	REQUIRE(PutTimed(first, twice, 5, on));
	Expect(first, Trace::Stub::TAKEN);
	seen.stubFrom = seen.stubTo = 0;
	const auto thread = CreateThread(nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(first.at), reinterpret_cast<void*>(std::uintptr_t{ 21 }), 0, nullptr);
	REQUIRE(thread);
	WaitForSingleObject(thread, INFINITE);
	DWORD exit = 0;
	GetExitCodeThread(thread, &exit);
	CloseHandle(thread);
	CHECK(exit == 42);
	CHECK(seen.probes.size() == 1 || seen.probes.size() == 2);
	seen = {};
}

TEST("EngineTrace: a timed stub keeps every volatile register the function leaves, over its return too")
{
	Executable mem;
	REQUIRE(mem.at);
	std::atomic<std::uint8_t> on{ 1 };
	// three(a): rax = a, rdx = a + 1, r10 = a + 2, xmm3 = a (its bits).
	constexpr std::array<std::uint8_t, 17> three{ 0x48, 0x89, 0xC8,  // mov rax, rcx
		0x48, 0x8D, 0x51, 0x01,                                         // lea rdx, [rcx+1]
		0x4C, 0x8D, 0x51, 0x02,                                         // lea r10, [rcx+2]
		0x66, 0x48, 0x0F, 0x6E, 0xD9,                                   // movq xmm3, rcx
		0xC3 };
	REQUIRE(PutTimed(mem, three, 7, on));
	// caller(a): calls it and gives rax + rdx + r10 + r11 + xmm3's low half, r11 set to 1000 before.
	constexpr std::array<std::uint8_t, 38> caller{ 0x48, 0x83, 0xEC, 0x28,  // sub rsp, 0x28
		0x41, 0xBB, 0xE8, 0x03, 0x00, 0x00,                                    // mov r11d, 1000
		0xE8, 0x00, 0x00, 0x00, 0x00,                                          // call three (set below)
		0x48, 0x01, 0xD0,                                                      // add rax, rdx
		0x4C, 0x01, 0xD0,                                                      // add rax, r10
		0x4C, 0x01, 0xD8,                                                      // add rax, r11
		0x66, 0x48, 0x0F, 0x7E, 0xDA,                                          // movq rdx, xmm3
		0x48, 0x01, 0xD0,                                                      // add rax, rdx
		0x48, 0x83, 0xC4, 0x28,                                                // add rsp, 0x28
		0xC3, 0xCC };
	mem.Put(0x200, caller);
	mem.Put(0x20A, *Trace::Stub::CallTo(mem.Address(0x20A), mem.Address(0)));
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x2000);
	Expect(mem, Trace::Stub::TAKEN);
	seen.stubFrom = seen.stubTo = 0;
	CHECK(reinterpret_cast<std::int64_t (*)(std::int64_t)>(mem.at + 0x200)(50) == 50 + 51 + 52 + 1000 + 50);
	CHECK(seen.probes.size() == 2);
	seen = {};
}

TEST("EngineTrace: an exception goes through a timed stub to its caller, and the call has no return row")
{
	Executable mem;
	REQUIRE(mem.at);
	std::atomic<std::uint8_t> on{ 1 };
	// As a call's or a slot's: no moved instructions, the whole function called.
	const auto code = Trace::Stub::BuildTimed(11, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), {}, reinterpret_cast<std::uintptr_t>(&Throwing));
	REQUIRE(code);
	mem.Put(0x1000, code->View());
	mem.UnwindTimed(0x1000, *code);
	REQUIRE(mem.registered);
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x2000);
	const auto fn = reinterpret_cast<std::int64_t (*)(std::int64_t)>(mem.at + 0x1000);
	Expect(mem, Trace::Stub::TAKEN);
	CHECK(fn(5) == 5);
	CHECK(seen.probes.size() == 2);
	Expect(mem, Trace::Stub::TAKEN);
	bool caught = false;
	try {
		fn(7);
	} catch (const std::runtime_error&) {
		caught = true;
	}
	CHECK(caught);
	CHECK(seen.probes.size() == 1);
	seen = {};
}

TEST("EngineTrace: a call or slot probe's stub, run: float arguments and a float result come through")
{
	Executable mem;
	REQUIRE(mem.at);
	// madd(a, b, c) = (a + b) * c, in xmm0..xmm2.
	constexpr std::array<std::uint8_t, 9> madd{ 0xF3, 0x0F, 0x58, 0xC1, 0xF3, 0x0F, 0x59, 0xC2, 0xC3 };
	mem.Put(0, madd);
	std::atomic<std::uint8_t> on{ 1 };
	const auto code = Trace::Stub::Build(3, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), {}, mem.Address(0));
	REQUIRE(code);
	mem.Put(0x1000, code->View());
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x2000);
	using Madd = float (*)(float, float, float);
	seen = {};
	seen.stubFrom = mem.Address(0x1000);  // no unwind data given for this one: the walk can't step over it
	seen.stubTo = mem.Address(0x1000 + Trace::Stub::SIZE);
	CHECK(reinterpret_cast<Madd>(mem.at + 0x1000)(1.5f, 2.5f, 3.0f) == 12.0f);
	CHECK(seen.calls == 1);
	CHECK(seen.probe == 3);
	CHECK(!seen.walked);
	seen = {};
}

TEST("EngineTrace: a moved rip-relative read, run from the stub, reads what the function would have")
{
	Executable mem;
	REQUIRE(mem.at);
	// get() = *(uint64*)(its own address + 0x800), by mov rax, [rip+disp32]; ret.
	constexpr std::uint64_t value = 0x0BADC0DE12345678;
	mem.Put(0x807, std::span{ reinterpret_cast<const std::uint8_t*>(&value), sizeof(value) });
	constexpr std::array<std::uint8_t, 8> get{ 0x48, 0x8B, 0x05, 0x00, 0x08, 0x00, 0x00, 0xC3 };  // disp 0x800 from its end (7)
	mem.Put(0, get);
	std::atomic<std::uint8_t> on{ 1 };
	const auto                stubAt = mem.Address(0x2000);
	const auto code = Trace::Stub::Build(9, reinterpret_cast<std::uintptr_t>(&on), reinterpret_cast<std::uintptr_t>(&TestRecord), std::span{ get }.first(7), mem.Address(7),
		{ .stub = stubAt, .movedFrom = mem.Address(0), .ripDisps = 1u << 3 });
	REQUIRE(code);
	mem.Put(0x2000, code->View());
	mem.Put(0, *Trace::Stub::Jump(mem.Address(0), stubAt));
	FlushInstructionCache(GetCurrentProcess(), mem.at, 0x3000);
	seen = {};
	CHECK(reinterpret_cast<std::uint64_t (*)()>(mem.at)() == value);
	CHECK(seen.calls == 1);
	CHECK(seen.probe == 9);
}
#endif

TEST("EngineTrace: the recorder counts a selected probe's calls by thread kind, frames and threads, and nothing while off")
{
	Trace::Recorder r;
	r.MakeRing(256);
	const auto reset = Index(Samples::ACTOR);
	r.Record(reset, 10, 100, true, 0x14, 0);
	CHECK(r.Read(reset).calls == 0);  // off
	r.on = 1;
	r.Record(reset, 10, 100, true, 0x14, 0);
	CHECK(r.Read(reset).calls == 0);  // not selected
	r.Select(reset, true);
	r.Record(reset, 10, 100, true, 0x14, 0);
	r.Record(reset, 11, 200, false, 0xFF000801, 1);
	r.Record(reset, 12, 200, false, 0x14, 0);
	const auto s = r.Read(reset);
	CHECK(s.calls == 3);
	CHECK(s.main == 1);
	CHECK(s.other == 2);
	CHECK(s.first == 10);
	CHECK(s.last == 12);
	CHECK(s.threads == 2);
	CHECK(!s.moreThreads);
	for (std::uint32_t t = 1; t <= 10; ++t) {
		r.Record(reset, 13, 1000 + t, false, 0x14, 0);
	}
	CHECK(r.Read(reset).threads == Trace::THREAD_SLOTS);
	CHECK(r.Read(reset).moreThreads);
	// An ordered probe's calls are rows; Clear empties both.
	CHECK(r.Rows().size() == 13);
	r.Clear();
	CHECK(r.Read(reset).calls == 0);
	CHECK(r.Read(reset).first == Trace::NO_FRAME);
	CHECK(r.Rows().empty());
	// A probe not ordered is counted, not a row, until `ring` names it.
	const auto wait = Index(Samples::COUNTED);
	r.Select(wait, true);
	r.Record(wait, 1, 1, true, 0, 0);
	CHECK(r.Read(wait).calls == 1);
	CHECK(r.Rows().empty());
	r.Order(wait, true);
	r.Record(wait, 1, 1, true, 0, 0);
	CHECK(r.Rows().size() == 1);
}

TEST("EngineTrace: the filter keeps one actor's calls, or the players', and leaves probes that name no actor alone")
{
	Trace::Recorder r;
	r.on = 1;
	const auto reset = Index(Samples::ACTOR);
	const auto stage = Index(Samples::PLAIN);
	r.Select(reset, true);
	r.Select(stage, true);
	r.filter.Only(0xFF000801);
	r.Record(reset, 1, 1, true, 0xFF000801, 0);
	r.Record(reset, 1, 1, true, 0x00012345, 0);
	r.Record(stage, 1, 1, true, 0x0001BBBB, 10);  // no actor: never filtered
	CHECK(r.Read(reset).calls == 1);
	CHECK(r.Read(reset).filtered == 1);
	CHECK(r.Read(stage).calls == 1);
	CHECK(r.filter.Describe() == "FF000801");

	r.filter.Players();
	const std::array<std::uint32_t, 2> players{ 0x14, 0xFF000900 };
	r.filter.SetPlayers(players);
	CHECK(r.filter.Passes(0x14));
	CHECK(r.filter.Passes(0xFF000900));
	CHECK(!r.filter.Passes(0xFF000801));
	CHECK(!r.filter.Passes(0));
	CHECK(r.filter.Describe() == "players");
	r.filter.All();
	CHECK(r.filter.Passes(0xFF000801));
	CHECK(r.filter.Describe() == "all");
}

TEST("EngineTrace: the ring keeps the newest rows in order and says how many it wrote over")
{
	Trace::Ring ring(8);
	for (std::uint32_t i = 0; i < 20; ++i) {
		ring.Push(static_cast<std::uint16_t>(i % 3), i, 7, i % 2 == 0, i * 10, i);
	}
	std::uint64_t skipped = 99;
	const auto    rows = ring.Read(&skipped);
	REQUIRE(rows.size() == 8);
	CHECK(skipped == 0);
	CHECK(ring.Dropped() == 12);
	CHECK(ring.Lost() == 0);
	CHECK(ring.Written() == 20);
	for (std::size_t k = 0; k < rows.size(); ++k) {
		CHECK(rows[k].seq == 12 + k);
		CHECK(rows[k].frame == 12 + k);
		CHECK(rows[k].tag == (12 + k) * 10);
		CHECK(rows[k].main == ((12 + k) % 2 == 0));
		CHECK(rows[k].probe == (12 + k) % 3);
	}
	// Cleared: empty, nothing dropped, and the next rows numbered from 0 again.
	ring.Clear();
	CHECK(ring.Read().empty());
	CHECK(ring.Dropped() == 0);
	ring.Push(1, 50, 7, true, 1, 2);
	const auto again = ring.Read(&skipped);
	REQUIRE(again.size() == 1);
	CHECK(again[0].seq == 0);
	CHECK(again[0].frame == 50);
	CHECK(skipped == 0);
}

TEST("EngineTrace: threads recording at once lose no count and leave only whole rows, or say they lost some")
{
	Trace::Recorder r;
	r.MakeRing(1 << 12);
	r.on = 1;
	const auto reset = Index(Samples::ACTOR);
	r.Select(reset, true);
	constexpr int THREADS = 4, CALLS = 20000;
	std::vector<std::thread> threads;
	for (int t = 0; t < THREADS; ++t) {
		threads.emplace_back([&r, reset, t] {
			for (int i = 0; i < CALLS; ++i) {
				r.Record(reset, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(t + 1), t == 0, static_cast<std::uint32_t>(t + 1), static_cast<std::uint32_t>(i));
			}
		});
	}
	for (auto& t : threads) {
		t.join();
	}
	const auto s = r.Read(reset);
	CHECK(s.calls == THREADS * CALLS);
	CHECK(s.main == CALLS);
	CHECK(s.threads == THREADS);
	const auto taken = r.Take();
	CHECK(taken.evidence.dropped == THREADS * CALLS - (1 << 12));
	// Every row the ring holds is one call's: a writer that found its slot taken gave its row up and counted it.
	CHECK(taken.rows.size() + taken.evidence.lost >= (1 << 12));
	for (const auto& row : taken.rows) {
		CHECK(row.thread == row.tag);
		CHECK(row.frame == row.extra);
	}
	CHECK(!taken.evidence.Whole());
}

TEST("EngineTrace: after a clear the ring holds only the rows written since, numbered from 0")
{
	Trace::Ring ring(4);
	ring.Push(1, 1, 1, true, 1, 1);
	ring.Push(1, 2, 1, true, 2, 2);
	ring.Clear();
	ring.Push(2, 10, 1, true, 10, 10);
	const auto rows = ring.Read();
	REQUIRE(rows.size() == 1);
	CHECK(rows[0].probe == 2);
	CHECK(ring.Lost() == 0);
}

TEST("EngineTrace: order says in how many frames a's first call came before b's, and passes only with rows to judge and none missing")
{
	const auto a = Index(Samples::ACTOR);
	const auto b = Index(Samples::ACTOR2);
	const auto other = Index(Samples::PLAIN);
	std::vector<Trace::Row> rows;
	std::uint64_t           seq = 0;
	const auto              add = [&](std::uint16_t a_probe, std::uint32_t a_frame, std::uint32_t a_tag) { rows.push_back({ .seq = seq++, .frame = a_frame, .tag = a_tag, .probe = a_probe }); };
	add(a, 1, 0x10);
	add(other, 1, 0);
	add(b, 1, 0x10);  // frame 1: a, b
	add(b, 2, 0x20);
	add(a, 2, 0x10);  // frame 2: b first
	add(a, 3, 0x10);  // frame 3: a only
	add(b, 4, 0x10);  // frame 4: b only
	add(a, 5, 0x10);
	add(b, 5, 0x20);  // frame 5: a then b, other actors
	const auto byFrame = Trace::Order(rows, a, b, false);
	CHECK(byFrame.groups == 3);
	CHECK(byFrame.held == 2);
	CHECK(byFrame.broke == 1);
	CHECK(byFrame.firstBroke == std::optional<std::uint32_t>{ 2 });
	CHECK(byFrame.onlyA == 1);
	CHECK(byFrame.onlyB == 1);
	const auto byActor = Trace::Order(rows, a, b, true);
	CHECK(byActor.groups == 1);  // only frame 1 has both for one actor
	CHECK(byActor.held == 1);
	CHECK(byActor.broke == 0);
	const Trace::Evidence whole{};
	CHECK(Trace::Describe(byFrame, "A", "B", false, whole) == "order A<B groups=3 held=2 broke=1 onlyA=1 onlyB=1 firstBroke=2 dropped=0 lost=0 verdict=fail");
	CHECK(Trace::Describe(byActor, "A", "B", true, whole) == "order A<B same groups=1 held=1 broke=0 onlyA=3 onlyB=3 firstBroke=none dropped=0 lost=0 verdict=pass");
	// No rows to judge is not a pass, and neither is a ring that dropped or lost rows.
	CHECK(Trace::Describe(Trace::Order({}, a, b, false), "A", "B", false, whole).ends_with("groups=0 held=0 broke=0 onlyA=0 onlyB=0 firstBroke=none dropped=0 lost=0 verdict=empty"));
	CHECK(Trace::Describe(byActor, "A", "B", true, { .dropped = 5 }).ends_with("dropped=5 lost=0 verdict=unproven"));
	CHECK(Trace::Describe(byFrame, "A", "B", false, { .lost = 1 }).ends_with("dropped=0 lost=1 verdict=unproven"));
}

TEST("EngineTrace: the dump's lines and rows read as a rig plan's regexes expect")
{
	Trace::Stats s{ .calls = 12, .main = 10, .other = 2, .filtered = 3, .first = 4501, .last = 4620, .threads = 2 };
	CHECK(Trace::Line("X_Reset", "on", s, 12) == "EngineTrace: X_Reset on calls=12 main=10 other=2 threads=2 frames=4501-4620 filtered=3 ring=12");
	CHECK(Trace::Line("X_Wait", "off", Trace::Stats{}, 0) == "EngineTrace: X_Wait off calls=0 main=0 other=0 threads=0 frames=none filtered=0 ring=0");
	s.moreThreads = true;
	CHECK(Trace::Line("X", "on", s, 0).find("threads=2+ ") != std::string::npos);
	const Trace::Row row{ .seq = 5, .frame = 77, .thread = 1234, .tag = 0xFF000801, .extra = 3, .probe = Index(Samples::PLAIN), .main = true };
	CHECK(Trace::CsvRow(row) == std::format("5,77,{},1234,1,FF000801,3,0,", Samples::PLAIN));
	CHECK(Trace::CsvRow(row, "X", 1500, "SomeMod.dll+1A2B") == "5,77,X,1234,1,FF000801,3,1500,SomeMod.dll+1A2B");
	CHECK(Trace::CSV_HEADER == "seq,frame,probe,thread,main,tag,extra,us,caller");
}

TEST("EngineTrace: probe lists and form IDs as the command takes them")
{
	CHECK(Trace::ParseProbes("all")->size() == COUNT);
	const auto two = Trace::ParseProbes(std::format("{0},{1},{0}", Samples::ACTOR, Samples::COUNTED));
	REQUIRE(two);
	CHECK(two->size() == 2);
	std::string bad;
	CHECK(!Trace::ParseProbes(std::format("{},Nope", Samples::ACTOR), &bad));
	CHECK(bad == "Nope");
	CHECK(!Trace::ParseProbes(",", &bad));
	CHECK(bad.empty());
	CHECK(Trace::ParseFormId("FF000801") == std::optional<std::uint32_t>{ 0xFF000801 });
	CHECK(Trace::ParseFormId("0x14") == std::optional<std::uint32_t>{ 0x14 });
	CHECK(!Trace::ParseFormId("0"));
	CHECK(!Trace::ParseFormId("xyz"));
	CHECK(!Trace::ParseFormId("123456789"));
}

TEST("EngineTrace: a mark's message is read only at its type, length and version")
{
	const Trace::MarkMessage sent{ .mark = static_cast<std::uint32_t>(Trace::MarkId::kDisable), .tag = 0xFF000801, .extra = 0 };
	const auto               read = Trace::ReadMark(Trace::MARK_MESSAGE, &sent, sizeof(sent));
	REQUIRE(read);
	CHECK(read->mark == 2);
	CHECK(read->tag == 0xFF000801);
	CHECK(!Trace::ReadMark(Trace::MARK_MESSAGE + 1, &sent, sizeof(sent)));
	CHECK(!Trace::ReadMark(Trace::MARK_MESSAGE, &sent, sizeof(sent) - 1));
	CHECK(!Trace::ReadMark(Trace::MARK_MESSAGE, nullptr, sizeof(sent)));
	Trace::MarkMessage later = sent;
	later.version = 2;
	CHECK(!Trace::ReadMark(Trace::MARK_MESSAGE, &later, sizeof(later)));
	// The numbers are the senders': fixed.
	static_assert(static_cast<std::uint32_t>(Trace::MarkId::kFrame) == 1);
	static_assert(static_cast<std::uint32_t>(Trace::MarkId::kDrop3DRelease) == 5);
	static_assert(Trace::MARK_MESSAGE == 0x4B4D5254);
}
