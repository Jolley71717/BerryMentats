// Probes picked by ID (src/trace/Decode.h, Names.h, Picks.h): the decoder on prologues taken from the game (their bytes,
// copied from 1.11.240's exe), the relocation of rip-relative operands, each refusal, the .pdata checks, the stacking
// on other plugins' hooks (E9, FF 25, E8, run on this machine), the name tables and the probe lists; and, with BM_GAME_EXE
// naming the game's exe, every function of the real game.

#include "Test.h"
#include "GameExe.h"
#include "Samples.h"

#include "game/CommonLibNames.h"
#include "trace/Decode.h"
#include "trace/Names.h"
#include "trace/Picks.h"
#include "trace/Probes.h"
#include "trace/Record.h"
#include "trace/Stub.h"

#include <chrono>
#include <cstring>
#include <map>

#if defined(_WIN32) && defined(_M_X64)
#	include <Windows.h>
#	undef ERROR
#endif

namespace
{
	namespace D = Trace::Decode;
	using Trace::Probes::Kind;
	using Trace::Probes::PROBES;

	using Bytes = std::vector<std::uint8_t>;

	D::Reader ImageReader(const D::Image& a_image)
	{
		return [a_image](std::uintptr_t a_address, std::span<std::uint8_t> a_out) {
			const auto base = reinterpret_cast<std::uintptr_t>(a_image.base);
			if (a_address < base || a_address - base + a_out.size() > a_image.size) {
				return false;
			}
			std::memcpy(a_out.data(), a_image.base + (a_address - base), a_out.size());
			return true;
		};
	}

	// An image made here: int3 everywhere but the functions put in it, each with a .pdata entry and plain unwind data
	// (or, for a chained part, unwind data whose UNW_FLAG_CHAININFO names the function it belongs to).
	struct Fake
	{
		Bytes                    bytes = Bytes(0x4000, 0xCC);
		std::vector<D::Function> functions;
		std::uint32_t            nextUnwind = 0x3000;

		std::uint32_t Unwind(std::optional<D::Function> a_chained = std::nullopt)
		{
			const auto at = nextUnwind;
			if (a_chained) {
				// version 1, flags UNW_FLAG_CHAININFO (4 << 3), no prolog, no codes, then the RUNTIME_FUNCTION chained to.
				bytes[at] = 0x01 | (0x4 << 3);
				bytes[at + 1] = bytes[at + 2] = bytes[at + 3] = 0;
				std::memcpy(bytes.data() + at + 4, &*a_chained, sizeof(D::Function));
				nextUnwind += 16;
			} else {
				bytes[at] = 0x01;
				bytes[at + 1] = bytes[at + 2] = bytes[at + 3] = 0;
				nextUnwind += 4;
			}
			return at;
		}

		D::Function Add(std::uint32_t a_rva, const Bytes& a_code, std::optional<std::uint32_t> a_end = std::nullopt)
		{
			std::memcpy(bytes.data() + a_rva, a_code.data(), a_code.size());
			const D::Function f{ a_rva, a_end.value_or(a_rva + static_cast<std::uint32_t>(a_code.size())), Unwind() };
			functions.push_back(f);
			std::ranges::sort(functions, {}, &D::Function::begin);
			return f;
		}

		void AddPart(std::uint32_t a_rva, const Bytes& a_code, const D::Function& a_of)
		{
			std::memcpy(bytes.data() + a_rva, a_code.data(), a_code.size());
			functions.push_back({ a_rva, a_rva + static_cast<std::uint32_t>(a_code.size()), Unwind(a_of) });
			std::ranges::sort(functions, {}, &D::Function::begin);
		}

		[[nodiscard]] D::Image View() const { return { bytes.data(), bytes.size(), functions }; }

		[[nodiscard]] D::Plan Plan(std::uint32_t a_rva) const
		{
			const auto image = View();
			return D::PlanEntry(image, a_rva, ImageReader(image));
		}
	};

	Bytes Cat(std::initializer_list<Bytes> a_parts)
	{
		Bytes out;
		for (const auto& p : a_parts) {
			out.insert(out.end(), p.begin(), p.end());
		}
		return out;
	}

	Bytes Rel32(std::int32_t a_rel)
	{
		Bytes out(4);
		std::memcpy(out.data(), &a_rel, 4);
		return out;
	}

	// Real prologues of 1.11.240, as its exe has them (the bytes only).
	const Bytes RESET3D{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57 };  // +C742F0 Actor_Reset3D
	const Bytes DRAIN{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x18, 0x57 };    // +C45150 TaskQueue_Drain
	const Bytes PUMP{ 0x48, 0x83, 0xEC, 0x68, 0x48, 0x8B, 0x05, 0xD5, 0xAC, 0x69, 0x02, 0x48, 0x85, 0xC0 };                 // +C42470 Pump_C42470
	const Bytes PICKED{ 0x4C, 0x89, 0x44, 0x24, 0x18, 0x48, 0x89, 0x54, 0x24, 0x10, 0x48, 0x89, 0x4C, 0x24, 0x08, 0x55 };   // +500BA0 (ID 2200919)
	const Bytes THUNK{ 0x48, 0x8B, 0xD1, 0x33, 0xC9, 0xE9, 0xF6, 0x04, 0x00, 0x00 };                                       // +BD6D40: mov, xor, jmp
	const Bytes TAIL{ 0x48, 0x83, 0xC4, 0x20, 0x5F, 0xC3 };                                                                 // add rsp, 0x20; pop rdi; ret
}

// --- the decoder ---

TEST("Decode: the game's prologues decode to their instructions' lengths, and a rip-relative read says where its disp32 is")
{
	const auto lengths = [](const Bytes& a_bytes, std::size_t a_count) {
		std::vector<int> out;
		std::size_t      at = 0;
		for (std::size_t i = 0; i < a_count; ++i) {
			const auto ins = D::DecodeOne({ a_bytes.data() + at, a_bytes.size() - at }, 0x140000000 + at);
			REQUIRE(ins);
			out.push_back(ins->length);
			at += ins->length;
		}
		return out;
	};
	CHECK(lengths(RESET3D, 4) == std::vector<int>({ 5, 5, 5, 1 }));
	CHECK(lengths(DRAIN, 5) == std::vector<int>({ 3, 4, 4, 4, 1 }));
	CHECK(lengths(PUMP, 3) == std::vector<int>({ 4, 7, 3 }));
	CHECK(lengths(PICKED, 4) == std::vector<int>({ 5, 5, 5, 1 }));
	CHECK(lengths(THUNK, 3) == std::vector<int>({ 3, 2, 5 }));

	const auto mov = D::DecodeOne({ PUMP.data() + 4, 7 }, 0x140C42474);
	REQUIRE(mov);
	CHECK(mov->relative && mov->ripDisp == 3 && !mov->branch);
	CHECK(mov->target == 0x140C42474ull + 7 + 0x0269ACD5);

	const auto jmp = D::DecodeOne({ THUNK.data() + 5, 5 }, 0x140BD6D45);
	REQUIRE(jmp);
	CHECK(jmp->branch && jmp->jump && jmp->relative && jmp->ripDisp == 0);
	CHECK(jmp->target == 0x140BD6D4Aull + 0x4F6);
}

TEST("Decode: branches, calls, returns, int3 and rip-relative forms are told apart")
{
	const auto one = [](const Bytes& a_bytes) {
		const auto ins = D::DecodeOne(a_bytes, 0x1000);
		REQUIRE(ins);
		CHECK(std::size_t{ ins->length } == a_bytes.size());
		return *ins;
	};
	const auto call = one(Cat({ { 0xE8 }, Rel32(0x10) }));
	CHECK(call.branch && call.call && call.target == 0x1015u);
	const auto jcc = one(Cat({ { 0x0F, 0x84 }, Rel32(-6) }));
	CHECK(jcc.branch && !jcc.call && !jcc.jump && jcc.target == 0x1000u);
	const auto shortJ = one({ 0xEB, 0xFE });
	CHECK(shortJ.jump && shortJ.target == 0x1000u);
	CHECK(one({ 0xC3 }).ret);
	CHECK(one({ 0xCC }).interrupt);
	const auto indirect = one({ 0xFF, 0xE0 });  // jmp rax
	CHECK(indirect.branch && indirect.jump && !indirect.target);
	const auto through = one(Cat({ { 0xFF, 0x25 }, Rel32(0) }));  // jmp [rip+0]
	CHECK(through.branch && through.jump && through.ripDisp == 2 && through.target == 0x1006u);
	const auto movss = one(Cat({ { 0xF3, 0x0F, 0x10, 0x05 }, Rel32(0x100) }));  // movss xmm0, [rip+0x100]
	CHECK(movss.ripDisp == 4 && movss.target == 0x1108u && !movss.branch);
	const auto lea = one(Cat({ { 0x48, 0x8D, 0x0D }, Rel32(-7) }));  // lea rcx, [rip-7]
	CHECK(lea.ripDisp == 3 && lea.target == 0x1000u);
	const auto cmpImm = one(Cat({ { 0x83, 0x3D }, Rel32(0x20), { 0x05 } }));  // cmp dword [rip+0x20], 5: the disp32, then an imm8
	CHECK(cmpImm.ripDisp == 2 && cmpImm.target == 0x1007u + 0x20);
	const auto eip = one(Cat({ { 0x67, 0x8B, 0x05 }, Rel32(0) }));  // mov eax, [eip+0]: an address-size prefix
	CHECK(eip.relative && eip.ripDisp == 0);
	const auto absolute = one({ 0x48, 0x8B, 0x04, 0x25, 0x10, 0x00, 0x00, 0x00 });  // mov rax, [0x10]: absolute, not rip
	CHECK(!absolute.relative && absolute.ripDisp == 0);
	CHECK(!D::DecodeOne(Bytes{ 0x06 }, 0));        // push es: none in 64-bit code
	CHECK(!D::DecodeOne(Bytes{ 0x48, 0x8B }, 0));  // cut short
	CHECK(!D::DecodeOne(Bytes{}, 0));
}

// --- planning a picked probe ---

TEST("Decode: a function's first whole instructions are moved, five bytes at least, the rip-relative ones marked for the stub")
{
	Fake fake;
	fake.Add(0x1000, Cat({ RESET3D, TAIL }));
	fake.Add(0x1100, Cat({ DRAIN, TAIL }));
	fake.Add(0x1200, Cat({ PUMP, TAIL }));
	fake.Add(0x1300, Cat({ PICKED, TAIL }));

	const auto reset = fake.Plan(0x1000);
	REQUIRE(reset.Ok());
	CHECK(reset.form == D::Form::kMove && reset.size == 5 && reset.ripDisps == 0);
	CHECK(std::equal(reset.moved.begin(), reset.moved.begin() + 5, RESET3D.begin()));

	const auto drain = fake.Plan(0x1100);
	REQUIRE(drain.Ok());
	CHECK(drain.size == 7);  // mov rax, rsp (3) and mov [rax+8], rbx (4)

	const auto pump = fake.Plan(0x1200);
	REQUIRE(pump.Ok());
	CHECK(pump.size == 11 && pump.ripDisps == 1u << 7);  // sub rsp, 0x68 (4), then the rip-relative mov's disp32 at 4 + 3

	const auto picked = fake.Plan(0x1300);
	REQUIRE(picked.Ok());
	CHECK(picked.size == 5);
}

TEST("Decode: refused, an ID that isn't a function's start by .pdata (inside one, a leaf, a chained part)")
{
	Fake       fake;
	const auto f = fake.Add(0x1000, Cat({ RESET3D, TAIL }));
	fake.AddPart(0x1800, Cat({ RESET3D, TAIL }), f);
	CHECK(D::FunctionAt(fake.View(), 0x1000));
	CHECK(fake.Plan(0x1005).refused.contains("no function starts at +1005"));
	CHECK(fake.Plan(0x2000).refused.contains("leaf function"));  // code with no .pdata entry
	CHECK(fake.Plan(0x1800).refused.contains("chained part"));
	CHECK(D::PartsOf(fake.View(), 0x1000).size() == 1);
	const auto parts = D::ChainedParts(fake.View());
	CHECK(parts.size() == 1 && parts[0].root == 0x1000 && parts[0].range.begin == 0x1800);
}

TEST("Decode: refused, a relative branch or a call among the first five bytes, an int3, a return, or too few bytes")
{
	Fake fake;
	fake.Add(0x1000, Cat({ { 0x48, 0x85, 0xC9, 0x74, 0x03 }, TAIL, TAIL }));  // test rcx, rcx; je +3
	fake.Add(0x1100, Cat({ { 0xE8 }, Rel32(0x100), TAIL }));                   // call at the start
	fake.Add(0x1200, Cat({ { 0x48, 0x8B, 0xC1, 0xFF, 0xE0 }, TAIL }));        // mov rax, rcx; jmp rax
	fake.Add(0x1300, { 0x33, 0xC0, 0xC3 }, 0x1310);                            // xor eax, eax; ret: then int3 padding
	fake.Add(0x1400, { 0x90, 0x90, 0xCC, 0xCC, 0xCC, 0xCC });                  // nop; nop; int3
	fake.Add(0x1500, { 0x48, 0x8B, 0xC4 });                                    // three bytes, by .pdata
	fake.Add(0x1600, Cat({ { 0x48, 0x83, 0xEC, 0x28, 0xEB, 0x00 }, TAIL }));   // a short jmp at +4

	CHECK(fake.Plan(0x1000).refused.contains("relative branch at +3"));
	CHECK(fake.Plan(0x1100).refused.contains("relative branch at +0"));
	CHECK(fake.Plan(0x1200).refused.contains("call or indirect branch at +3"));
	CHECK(fake.Plan(0x1300).refused.contains("returns at +2"));
	CHECK(fake.Plan(0x1400).refused.contains("int3 at +2"));
	CHECK(fake.Plan(0x1500).refused.contains("3 bytes long"));
	CHECK(fake.Plan(0x1600).refused.contains("relative branch at +4"));
}

TEST("Decode: refused, a jump in the function's own code, its chained part or its switch table landing inside the moved bytes; its start is fine")
{
	Fake fake;
	// TaskQueue_Drain's first instructions, mov rax, rsp (3) and mov [rax+8], rbx (4): 7 moved; test rax, rax; then a jne at +10.
	const Bytes body{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x85, 0xC0 };
	fake.Add(0x1000, Cat({ body, { 0x75, static_cast<std::uint8_t>(3 - 12) }, TAIL }));  // back to +3, the second moved: inside
	fake.Add(0x1100, Cat({ body, { 0x75, static_cast<std::uint8_t>(0 - 12) }, TAIL }));  // back to +0: the start
	// A switch's table after the code, naming +0x1203 (inside the moved bytes) as an RVA.
	fake.Add(0x1200, Cat({ body, TAIL, { 0x00, 0x00, 0x00 }, Rel32(0x1203) }));
	// A chained part, reached from the function, that jumps back into the moved bytes.
	const auto f = fake.Add(0x1300, Cat({ body, { 0xE9 }, Rel32(0x1800 - (0x1300 + 15)) }));
	fake.AddPart(0x1800, Cat({ { 0xE9 }, Rel32(0x1302 - 0x1805) }), f);
	// A rip-relative lea of a byte inside them.
	fake.Add(0x1400, Cat({ body, { 0x48, 0x8D, 0x0D }, Rel32(0x1402 - (0x1400 + 17)), TAIL }));

	CHECK(fake.Plan(0x1000).refused.contains("jumps to +3 in"));
	CHECK(fake.Plan(0x1100).Ok());
	CHECK(fake.Plan(0x1200).refused.contains("name +3 in"));
	CHECK(fake.Plan(0x1300).refused.contains("+1800 jumps to +2 in"));
	CHECK(fake.Plan(0x1400).refused.contains("takes the address +2 in"));
}

TEST("Decode: code that can't be decoded where the start reaches is refused; after a call (it may not return), or past a ret, it is data")
{
	Fake        fake;
	const Bytes prologue{ 0x48, 0x89, 0x5C, 0x24, 0x08 };
	fake.Add(0x1000, Cat({ prologue, { 0x06, 0x06 }, TAIL }));  // reached: refused
	fake.Add(0x1100, Cat({ prologue, { 0xE8 }, Rel32(0x100), { 0x06, 0x06, 0x06, 0x06 } }));
	fake.Add(0x1200, Cat({ prologue, TAIL, { 0x06, 0x06, 0x06 } }));
	CHECK(fake.Plan(0x1000).refused.contains("can't be decoded at +1005"));
	CHECK(fake.Plan(0x1100).Ok());
	CHECK(fake.Plan(0x1200).Ok());
}

// --- stacking on other plugins' hooks ---

TEST("Decode: a start that is another hook's E9 or FF 25 is stacked on, its target read from their jump")
{
	Fake fake;
	// E9 to +2000 (their hook), then the game's leftover bytes.
	fake.Add(0x1000, Cat({ { 0xE9 }, Rel32(0x2000 - 0x1005), { 0x24, 0x10 }, TAIL }));
	// FF 25 through a pointer at +3800, and the 7th byte of the game's first instructions after it (F4SE's Write6Branch
	// over TaskQueue_Drain's 7: mov rax, rsp; mov [rax+8], rbx).
	fake.Add(0x1100, Cat({ { 0xFF, 0x25 }, Rel32(0x3800 - 0x1106), { 0x08 }, TAIL }));
	const std::uint64_t pointer = 0x123456789A;
	std::memcpy(fake.bytes.data() + 0x3800, &pointer, 8);
	// FF 25 through a pointer outside the image: unreadable.
	fake.Add(0x1200, Cat({ { 0xFF, 0x25 }, Rel32(0x100000), TAIL }));

	const auto base = reinterpret_cast<std::uintptr_t>(fake.bytes.data());
	const auto e9 = fake.Plan(0x1000);
	REQUIRE(e9.Ok());
	CHECK(e9.Stacked() && e9.form == D::Form::kJump && e9.replaced == 5 && e9.size == 0);
	CHECK(e9.target == base + 0x2000);

	const auto ff25 = fake.Plan(0x1100);
	REQUIRE(ff25.Ok());
	CHECK(ff25.form == D::Form::kIndirect && ff25.replaced == 6 && ff25.target == pointer);

	CHECK(fake.Plan(0x1200).refused.contains("can't be read"));
	CHECK(!D::StackOn(RESET3D, base, ImageReader(fake.View())));  // the game's own bytes: nothing to stack on
}

TEST("Decode: a trampoline is followed to whose code it is (E9, EB, FF 25, mov rax/r11 + jmp), and only so far")
{
	Fake       fake;
	const auto base = reinterpret_cast<std::uintptr_t>(fake.bytes.data());
	const auto put = [&](std::uint32_t a_at, const Bytes& a_bytes) { std::memcpy(fake.bytes.data() + a_at, a_bytes.data(), a_bytes.size()); };
	const auto u64 = [](std::uint64_t a_value) {
		Bytes out(8);
		std::memcpy(out.data(), &a_value, 8);
		return out;
	};
	// +100: E9 -> +200: FF 25 [+300] -> +400: mov rax, imm64; jmp rax -> +500: mov r11, imm64; jmp r11 -> +600: EB to +610.
	put(0x100, Cat({ { 0xE9 }, Rel32(0x200 - 0x105) }));
	put(0x200, Cat({ { 0xFF, 0x25 }, Rel32(0x300 - 0x206) }));
	put(0x300, u64(base + 0x400));
	put(0x400, Cat({ { 0x48, 0xB8 }, u64(base + 0x500), { 0xFF, 0xE0 } }));
	put(0x500, Cat({ { 0x49, 0xBB }, u64(base + 0x600), { 0x41, 0xFF, 0xE3 } }));
	put(0x600, { 0xEB, 0x0E });

	const auto read = ImageReader(fake.View());
	const auto none = [](std::uint64_t) { return false; };
	CHECK(D::Follow(base + 0x100, read, none, 5) == base + 0x610);
	CHECK(D::Follow(base + 0x100, read, none, 2) == base + 0x300 + 0x100);  // two hops: E9, then FF 25
	CHECK(D::Follow(base + 0x100, read, [&](std::uint64_t a_at) { return a_at >= base + 0x400; }, 5) == base + 0x400);  // a module owns it
	CHECK(!D::JumpTarget(RESET3D, base, read));
}

#if defined(_WIN32) && defined(_M_X64)
namespace
{
	int  records = 0;
	void CountRecord(std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t) { ++records; }

	std::atomic<std::uint8_t> recording{ 1 };

	struct Memory
	{
		std::uint8_t* at = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
		~Memory() { VirtualFree(at, 0, MEM_RELEASE); }
		void           Put(std::size_t a_offset, std::span<const std::uint8_t> a_bytes) { std::memcpy(at + a_offset, a_bytes.data(), a_bytes.size()); }
		std::uintptr_t Address(std::size_t a_offset) const { return reinterpret_cast<std::uintptr_t>(at + a_offset); }
		void           Flush() const { FlushInstructionCache(GetCurrentProcess(), at, 0x10000); }
	};

	using Fn = std::int64_t (*)(std::int64_t);

	// Every stacking test's scene: the game's function at +0 (its argument + 1), another plugin's hook at +0x800 (adds
	// 16, then on to the game's code through its trampoline at +0x900: the game's first instructions, then a jump back
	// past them, to +7).
	const Bytes GAME{ 0x48, 0x89, 0xC8, 0x48, 0x83, 0xC0, 0x01, 0xC3 };  // mov rax, rcx; add rax, 1; ret

	void Scene(Memory& a_mem)
	{
		a_mem.Put(0, GAME);
		a_mem.Put(0x800, Cat({ { 0x48, 0x83, 0xC1, 0x10, 0xE9 }, Rel32(0x900 - 0x809) }));                    // add rcx, 16; jmp +900
		a_mem.Put(0x900, Cat({ { 0x48, 0x89, 0xC8, 0x48, 0x83, 0xC0, 0x01 }, { 0xE9 }, Rel32(7 - 0x90C) }));  // the game's 7 bytes; jmp +7
	}

	D::Reader MemoryReader()
	{
		return [](std::uintptr_t a_address, std::span<std::uint8_t> a_out) {
			std::memcpy(a_out.data(), reinterpret_cast<const void*>(a_address), a_out.size());
			return true;
		};
	}

	// Our probe put on a_at, stacked on the hook its bytes name (Decode::StackOn), as Trace.cpp does it.
	void Stack(Memory& a_mem, std::size_t a_at)
	{
		std::array<std::uint8_t, 8> start{};
		std::memcpy(start.data(), a_mem.at + a_at, start.size());
		const auto plan = D::StackOn(start, a_mem.Address(a_at), MemoryReader());
		REQUIRE(plan && plan->Ok());
		CHECK(plan->target == a_mem.Address(0x800));
		const auto code = Trace::Stub::Build(7, reinterpret_cast<std::uintptr_t>(&recording), reinterpret_cast<std::uintptr_t>(&CountRecord), {},
			static_cast<std::uintptr_t>(plan->target), { .stub = a_mem.Address(0x2000) });
		REQUIRE(code);
		a_mem.Put(0x2000, code->View());
		const auto jump = Trace::Stub::Jump(a_mem.Address(a_at), a_mem.Address(0x2000));
		REQUIRE(jump);
		a_mem.Put(a_at, *jump);  // over their jump's first five bytes; an FF 25's sixth stays, never run
		a_mem.Flush();
	}
}

TEST("Decode: stacked on another hook's E9, run: our stub records, their hook runs, then the game's code through their trampoline")
{
	Memory mem;
	REQUIRE(mem.at);
	Scene(mem);
	mem.Put(0, Cat({ { 0xE9 }, Rel32(0x800 - 5) }));  // their hook's jump over the game's first bytes
	mem.Flush();
	const auto fn = reinterpret_cast<Fn>(mem.at);
	CHECK(fn(5) == 22);  // their hook alone: 5 + 16 + 1
	Stack(mem, 0);
	records = 0;
	CHECK(fn(5) == 22);
	CHECK(records == 1);
}

TEST("Decode: stacked on another hook's FF 25 (F4SE's Write6Branch form), run: likewise, the pointer read from their jump")
{
	Memory mem;
	REQUIRE(mem.at);
	Scene(mem);
	const std::uint64_t hook = mem.Address(0x800);
	mem.Put(0xA00, { reinterpret_cast<const std::uint8_t*>(&hook), 8 });  // their trampoline's slot
	mem.Put(0, Cat({ { 0xFF, 0x25 }, Rel32(0xA00 - 6) }));
	mem.Flush();
	const auto fn = reinterpret_cast<Fn>(mem.at);
	CHECK(fn(5) == 22);
	Stack(mem, 0);
	records = 0;
	CHECK(fn(5) == 22);
	CHECK(fn(100) == 117);
	CHECK(records == 2);
}

TEST("Decode: a call site another hook took (E8 to code outside the game's), run: our stub records, then calls their target")
{
	Memory mem;
	REQUIRE(mem.at);
	Scene(mem);
	// The caller at +0x400: sub rsp, 0x28; call <their hook at +0x800>; add rsp, 0x28; ret.
	mem.Put(0x400, Cat({ { 0x48, 0x83, 0xEC, 0x28, 0xE8 }, Rel32(0x800 - 0x409), { 0x48, 0x83, 0xC4, 0x28, 0xC3 } }));
	mem.Flush();
	const auto fn = reinterpret_cast<Fn>(mem.at + 0x400);
	CHECK(fn(5) == 22);

	std::array<std::uint8_t, 5> site{};
	std::memcpy(site.data(), mem.at + 0x404, 5);
	const auto target = Trace::Stub::CallTarget(site, mem.Address(0x404));
	REQUIRE(target);
	CHECK(*target == mem.Address(0x800));  // what Trace.cpp stacks on when it is outside the game's image
	const auto code = Trace::Stub::Build(8, reinterpret_cast<std::uintptr_t>(&recording), reinterpret_cast<std::uintptr_t>(&CountRecord), {}, *target,
		{ .stub = mem.Address(0x2000) });
	REQUIRE(code);
	mem.Put(0x2000, code->View());
	const auto call = Trace::Stub::CallTo(mem.Address(0x404), mem.Address(0x2000));
	REQUIRE(call);
	mem.Put(0x404, *call);
	mem.Flush();
	records = 0;
	CHECK(fn(5) == 22);
	CHECK(records == 1);
}

TEST("Decode: a function picked by ID, planned from its bytes and run: its moved rip-relative read reads the same place from the stub")
{
	Memory mem;
	REQUIRE(mem.at);
	// The image is this memory: f(x) = [+0x3000] + x: mov rax, [rip+disp] (7, rip-relative); add rax, rcx; ret.
	const std::int64_t constant = 1000;
	mem.Put(0x3000, { reinterpret_cast<const std::uint8_t*>(&constant), 8 });
	mem.Put(0x100, Cat({ { 0x48, 0x8B, 0x05 }, Rel32(0x3000 - 0x107), { 0x48, 0x01, 0xC8, 0xC3 } }));
	mem.at[0x3800] = 0x01;  // its unwind data: version 1, nothing else
	const std::array<D::Function, 1> pdata{ { { 0x100, 0x10B, 0x3800 } } };
	const D::Image                   image{ mem.at, 0x10000, pdata };
	const auto                       plan = D::PlanEntry(image, 0x100, MemoryReader());
	REQUIRE(plan.Ok());
	CHECK(plan.size == 7 && plan.ripDisps == 1u << 3);

	const auto code = Trace::Stub::Build(9, reinterpret_cast<std::uintptr_t>(&recording), reinterpret_cast<std::uintptr_t>(&CountRecord), { plan.moved.data(), plan.size },
		mem.Address(0x100 + plan.size), { .stub = mem.Address(0x2000), .movedFrom = mem.Address(0x100), .ripDisps = plan.ripDisps });
	REQUIRE(code);
	mem.Put(0x2000, code->View());
	const auto jump = Trace::Stub::Jump(mem.Address(0x100), mem.Address(0x2000));
	REQUIRE(jump);
	mem.Put(0x100, *jump);
	mem.Flush();
	records = 0;
	CHECK(reinterpret_cast<Fn>(mem.at + 0x100)(5) == 1005);
	CHECK(records == 1);
}
#endif

// --- names and lists ---

TEST("Names: the shipped table is sorted by ID, every name usable, and agrees with the built-in table where both name a function")
{
	const auto& table = Trace::Names::COMMONLIB;
	CHECK(table.size() > 500);
	CHECK(std::ranges::is_sorted(table, {}, &Trace::Names::Entry::id));
	for (const auto& e : table) {
		CHECK(e.id != 0);
		CHECK(Trace::Names::Usable(e.name));
	}
	CHECK(Trace::Names::NameIn(table, Samples::NAMED_ID) == Samples::NAMED);
	CHECK(Trace::Names::IdsIn(table, Samples::NAMED) == std::vector<std::uint32_t>{ Samples::NAMED_ID });
	CHECK(Trace::Names::NameIn(table, 1).empty());
	CHECK(Trace::Names::IdsIn(table, "No::Such").empty());
}

TEST("Names: IDs as typed, and the local names file in either form (ID<TAB>name, or a header naming its columns)")
{
	using Trace::Names::ParseId;
	CHECK(ParseId("2200919") == 2200919u);
	CHECK(!ParseId("0") && !ParseId("") && !ParseId("12a") && !ParseId("-1") && !ParseId("99999999999") && !ParseId("4294967296"));
	CHECK(ParseId("4294967295") == 4294967295u);

	const auto scan = [](std::string_view a_text) {
		std::vector<std::pair<std::uint32_t, std::string>> out;
		Trace::Names::ScanLocal(a_text, [&](std::uint32_t a_id, std::string_view a_name) {
			out.emplace_back(a_id, a_name);
			return true;
		});
		return out;
	};
	const auto plain = scan("\xEF\xBB\xBF# made from my own game\r\n2200919\tTESObjectREFR::RemoveItem\r\n\r\nbad\tline\n2229913\tActor::Reset3D\textra\n12\tspaces in name\n");
	REQUIRE(plain.size() == 2);
	CHECK(plain[0].first == 2200919 && plain[0].second == "TESObjectREFR::RemoveItem");
	CHECK(plain[1].second == "Actor::Reset3D");

	const auto headed = scan("rva\tid\tname\tsize\n500BA0\t2200919\tTESObjectREFR::RemoveItem\t2941\nC742F0\t2229913\tActor::Reset3D\t147\n");
	REQUIRE(headed.size() == 2);
	CHECK(headed[0].first == 2200919 && headed[0].second == "TESObjectREFR::RemoveItem");

	const auto swapped = scan("Name\tID\nFoo::Bar\t5\n");
	REQUIRE(swapped.size() == 1);
	CHECK(swapped[0].first == 5 && swapped[0].second == "Foo::Bar");
}

TEST("Picks: a word names a built-in probe, an ID, a CommonLib name, or a local one, and says why not")
{
	using Trace::Picks::Resolve;
	const Trace::Picks::LocalNames none;
	Trace::Picks::LocalNames       local;
	local.Load("2200919\tTESObjectREFR::RemoveItem\n7\tTwice\n8\tTwice\n");
	const std::array<Trace::Names::Entry, 3> shipped{ { { 5, "A::B" }, { 6, "A::C" }, { 9, "A::C" } } };

	CHECK(Resolve(Samples::ACTOR, shipped, none, "x.tsv").builtin == Trace::Probes::Find(Samples::ACTOR));
	const auto byId = Resolve("2200919", shipped, local, "x.tsv");
	CHECK(byId.id == 2200919u && byId.name == "TESObjectREFR::RemoveItem" && byId.source == "x.tsv");
	const auto bare = Resolve("ID_42", shipped, none, "x.tsv");
	CHECK(bare.id == 42u && bare.name == "ID_42" && bare.source.empty());
	const auto named = Resolve("A::B", shipped, none, "x.tsv");
	CHECK(named.id == 5u && named.name == "A::B" && named.source == Trace::Game::COMMONLIB);
	CHECK(Resolve("5", shipped, local, "x.tsv").name == "A::B");  // the shipped name first
	CHECK(Resolve("A::C", shipped, none, "x.tsv").error.contains("IDs 6 9"));
	CHECK(Resolve("Twice", shipped, local, "x.tsv").error.contains("more than one"));
	CHECK(Resolve("TESObjectREFR::RemoveItem", shipped, local, "x.tsv").id == 2200919u);
	CHECK(Resolve("Nope", shipped, none, "x.tsv").error.contains(std::format("no probe, ID or {} name Nope", Trace::Game::COMMONLIB)));
	CHECK(Resolve("Nope", shipped, local, "x.tsv").error.contains("x.tsv"));

	Trace::Picks::Table table;
	CHECK(table.Count() == 0);
	const auto k = table.Add({ .id = 2200919, .rva = 0x500BA0, .name = "ID_2200919" });
	REQUIRE(k);
	CHECK(table.FindId(2200919) == k && table.FindName("ID_2200919") == k && !table.FindName("x"));
	for (std::size_t i = 1; i < Trace::Probes::MAX_PICKED; ++i) {
		CHECK(table.Add({ .id = static_cast<std::uint32_t>(i) }));
	}
	CHECK(!table.Add({ .id = 99999 }));  // full
}

TEST("Picks: a probe list splits at commas and spaces, as the ini writes it")
{
	const std::vector<std::string_view> words{ "2200919", "Actor::Reset3D", "Actor_Reset3D" };
	CHECK(Trace::ProbeWords(" 2200919, Actor::Reset3D ,Actor_Reset3D") == words);
	CHECK(Trace::ProbeWords(" , ").empty());
	const auto list = Trace::ParseProbes(std::format("{0}, {1} {0}", Samples::ACTOR, Samples::COUNTED));
	REQUIRE(list);
	CHECK(list->size() == 2);
	std::string bad;
	const auto  none = Trace::ParseProbes(
        "a,b", 2,
        [](std::string_view a_word, std::string& a_why) -> std::optional<std::size_t> {
            if (a_word == "a") {
                return 0;
            }
            a_why = "no b here";
            return std::nullopt;
        },
        &bad);
	CHECK(!none && bad == "no b here");
}

// --- the real game ---

TEST("Decode: on the game's own exe (BM_GAME_EXE), every hand-checked entry probe is planned as its table entry")
{
	const auto exe = GameExe::Load();
	if (!exe) {
		Test::Print("  skipped: BM_GAME_EXE does not name the game's exe\n");
		return;
	}
	const auto image = exe->View();
	const auto read = ImageReader(image);
	for (const auto& p : PROBES) {
		if (p.kind != Kind::kEntry) {
			continue;
		}
		if (!D::FunctionAt(image, p.rva)) {
			// A leaf function (JobList_Wait): no .pdata entry, so no end to check. By ID it is refused; the table's was read by hand.
			CHECK(!D::PlanEntry(image, p.rva, read).Ok());
			Test::Print("  %s: a leaf function, refused by ID\n", std::string{ p.name }.c_str());
			continue;
		}
		const auto plan = D::PlanEntry(image, p.rva, read);
		if (!plan.Ok()) {
			Test::Fail(__FILE__, __LINE__, std::format("{}: refused: {}", p.name, plan.refused));
			continue;
		}
		CHECK(plan.form == D::Form::kMove);
		if (plan.size != p.movedSize || !std::equal(plan.moved.begin(), plan.moved.begin() + plan.size, p.moved.begin())) {
			Test::Fail(__FILE__, __LINE__, std::format("{}: planned {} bytes, the table moves {}", p.name, plan.size, p.movedSize));
		}
		CHECK(plan.ripDisps == (p.ripDisp != 0 ? 1u << p.ripDisp : 0u));
	}
	const auto picked = D::PlanEntry(image, Samples::PICKED_RVA, read);  // Samples::PICKED_ID, in no table
	CHECK(picked.Ok() && picked.size == Samples::PICKED_MOVED);

	if (!GameExe::Env("BM_SWEEP")) {
		return;
	}
	std::map<std::string, std::size_t> reasons;
	std::size_t                        ok = 0, total = 0;
	const auto                         start = std::chrono::steady_clock::now();
	for (const auto& f : exe->functions) {
		if (!D::FunctionAt(image, f.begin)) {
			continue;  // a chained part
		}
		++total;
		const auto plan = D::PlanEntry(image, f.begin, read);
		if (plan.Ok()) {
			++ok;
			continue;
		}
		++reasons[plan.refused.substr(0, plan.refused.find_first_of("0123456789+("))];
	}
	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
	Test::Print("  %zu of %zu functions planned in %lld ms\n", ok, total, static_cast<long long>(ms));
	for (const auto& [why, n] : reasons) {
		Test::Print("  %6zu refused: %s\n", n, why.c_str());
	}
}
