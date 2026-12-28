#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>

// The machine code of an engine-trace probe (docs/ENGINE-TRACE.md), built here as bytes so it can be tested; Trace.cpp
// writes it into memory of its own near the game's code and points the probed place at it.
//
// A stub (but a wrap's, below Build, and a timed one's, BuildTimed) never wraps the engine's function: it records, puts every register back, and jumps on. The function then runs
// with the arguments, the stack and the return address its caller gave it (the stub is gone from the stack by then), and
// its return goes straight back to that caller with its own value. So one stub serves every signature, float and stack
// arguments included, and nothing of ours is on the stack while the engine's code runs.
//
//   push rax; mov rax, &on; cmp byte [rax], 0; pop rax; je skip     recording off: one load and on to the function
//   pushfq; push rax, rcx, rdx, r8, r9, r10, r11                     every volatile register, and the flags
//   sub rsp, 0x98; movups [rsp+0x30..0x80], xmm0..xmm5               the float arguments (and xmm4, xmm5: vectorcall's)
//   mov rax, [rsp+0xD8]; mov [rsp+0x28], rax                         the return address: who called
//   mov [rsp+0x20], r9; mov r9, r8; mov r8, rdx; mov rdx, rcx; mov ecx, probe    Record(probe, rcx, rdx, r8, r9, caller)
//   mov rax, Record; call rax                                         with rsp 16-aligned, 32 bytes of shadow space, and r9 and the caller above them
//   movups xmm0..xmm5, [...]; add rsp, 0x98; pop ...; popfq
// skip:
//   <the function's first instructions, moved here>                   entry probes only
//   jmp qword [rip+0]; dq <next>                                      the rest of the function, or the call's or slot's target
//
// At entry rsp is 8 past a 16-byte boundary (the call pushed the return address); pushfq and seven pushes keep it so,
// and 0x98 more puts it on the boundary for the call, as the ABI wants.
namespace Trace::Stub
{
	inline constexpr std::size_t SIZE = 384;  // each stub's room in the trace's memory (a wrap's is about 250 bytes)
	inline constexpr std::size_t TIMED_SIZE = 768;  // a timed one's, a room of its own (BuildTimed: about 700 bytes)
	inline constexpr std::size_t JUMP_SIZE = 5;  // the E9/E8 rel32 written at the probed place
	inline constexpr std::size_t MAX_MOVED = 24;  // four bytes short of the jump, then one instruction of up to 15 (Decode::MAX_MOVED)

	struct Code
	{
		std::array<std::uint8_t, TIMED_SIZE> bytes{};
		std::size_t                          size = 0;
		// Where the unwind data's two stretches are (SAVE_UNWIND, WRAP_UNWIND); wrapBegin == wrapEnd: not a wrap. A timed
		// stub has one, wrapBegin to wrapEnd (TIMED_UNWIND), and no save.
		std::uint16_t saveBegin = 0, saveEnd = 0, wrapBegin = 0, wrapEnd = 0;

		[[nodiscard]] std::span<const std::uint8_t> View() const { return { bytes.data(), size }; }
	};

	// A rel32 from the end of an instruction at a_next to a_to, when it reaches (2 GB either way).
	constexpr std::optional<std::int32_t> Rel32(std::uintptr_t a_next, std::uintptr_t a_to)
	{
		const auto delta = static_cast<std::int64_t>(a_to) - static_cast<std::int64_t>(a_next);
		if (delta < INT32_MIN || delta > INT32_MAX) {
			return std::nullopt;
		}
		return static_cast<std::int32_t>(delta);
	}

	// A 5-byte jmp (E9) or call (E8) at a_at to a_to.
	constexpr std::optional<std::array<std::uint8_t, JUMP_SIZE>> Branch(std::uint8_t a_opcode, std::uintptr_t a_at, std::uintptr_t a_to)
	{
		const auto rel = Rel32(a_at + JUMP_SIZE, a_to);
		if (!rel) {
			return std::nullopt;
		}
		const auto raw = static_cast<std::uint32_t>(*rel);
		return std::array<std::uint8_t, JUMP_SIZE>{ a_opcode, static_cast<std::uint8_t>(raw), static_cast<std::uint8_t>(raw >> 8), static_cast<std::uint8_t>(raw >> 16),
			static_cast<std::uint8_t>(raw >> 24) };
	}

	constexpr std::optional<std::array<std::uint8_t, JUMP_SIZE>> Jump(std::uintptr_t a_at, std::uintptr_t a_to) { return Branch(0xE9, a_at, a_to); }
	constexpr std::optional<std::array<std::uint8_t, JUMP_SIZE>> CallTo(std::uintptr_t a_at, std::uintptr_t a_to) { return Branch(0xE8, a_at, a_to); }

	// Where a call instruction (E8 rel32) at a_at goes; nothing if a_bytes are not one.
	constexpr std::optional<std::uintptr_t> CallTarget(std::span<const std::uint8_t, JUMP_SIZE> a_bytes, std::uintptr_t a_at)
	{
		if (a_bytes[0] != 0xE8) {
			return std::nullopt;
		}
		const auto raw = static_cast<std::uint32_t>(a_bytes[1]) | (static_cast<std::uint32_t>(a_bytes[2]) << 8) | (static_cast<std::uint32_t>(a_bytes[3]) << 16) |
		                 (static_cast<std::uint32_t>(a_bytes[4]) << 24);
		return static_cast<std::uintptr_t>(static_cast<std::int64_t>(a_at + JUMP_SIZE) + static_cast<std::int32_t>(raw));
	}

	namespace detail
	{
		class Writer
		{
		public:
			constexpr void Put(std::initializer_list<std::uint8_t> a_bytes)
			{
				for (const auto b : a_bytes) {
					Byte(b);
				}
			}

			constexpr void Byte(std::uint8_t a_byte)
			{
				if (code.size < code.bytes.size()) {
					code.bytes[code.size] = a_byte;
				}
				++code.size;  // past the room: Build says so
			}

			constexpr void U32(std::uint32_t a_value)
			{
				for (int i = 0; i < 4; ++i) {
					Byte(static_cast<std::uint8_t>(a_value >> (8 * i)));
				}
			}

			constexpr void U64(std::uint64_t a_value)
			{
				for (int i = 0; i < 8; ++i) {
					Byte(static_cast<std::uint8_t>(a_value >> (8 * i)));
				}
			}

			// A forward jump's rel8 at a_at, to here.
			constexpr void Land8(std::size_t a_at) { code.bytes[a_at] = static_cast<std::uint8_t>(code.size - (a_at + 1)); }

			// A forward jump's or call's rel32 at a_at, to here.
			constexpr void Land32(std::size_t a_at) { Patch32(a_at, static_cast<std::uint32_t>(code.size - (a_at + 4))); }

			[[nodiscard]] constexpr std::size_t Size() const { return code.size; }

			constexpr void Patch32(std::size_t a_at, std::uint32_t a_value)
			{
				for (std::size_t i = 0; i < 4; ++i) {
					code.bytes[a_at + i] = static_cast<std::uint8_t>(a_value >> (8 * i));
				}
			}

			Code code;
		};
	}

	// Where the stub is to live, and where its moved instructions came from (an entry probe's function): what a moved
	// instruction that reads rip-relative needs to read the same place from the stub.
	struct Place
	{
		std::uintptr_t stub = 0;
		std::uintptr_t movedFrom = 0;
		std::uint32_t  ripDisps = 0;  // bit k set: a rip-relative disp32 at moved byte k (k > 0: an opcode comes first)
	};

	// The probe number a wrap's or a timed stub passes as it returns (Record's a_probe | EXIT): Record writes the row with extra 1.
	inline constexpr std::uint32_t EXIT = 0x80000000;
	// ... and a timed stub's as it is entered: the row's extra is 0, not what the probe's table entry reads.
	inline constexpr std::uint32_t TIMED = 0x40000000;
	// In what Record returns to a timed stub: it took the entry, so the return is to be recorded too. The low half is the
	// entry's tag, which the stub hands back (in rcx's place) as the function returns.
	inline constexpr std::uint64_t TAKEN = std::uint64_t{ 1 } << 32;

	namespace detail
	{
		// Whether a_moved and its rip-relative places make sense.
		constexpr bool Movable(std::span<const std::uint8_t> a_moved, const Place& a_place)
		{
			if (a_moved.size() > MAX_MOVED || (a_place.ripDisps & 1u) != 0) {
				return false;
			}
			for (std::size_t k = 0; k < 32; ++k) {
				if ((a_place.ripDisps >> k & 1u) != 0 && k + 4 > a_moved.size()) {
					return false;
				}
			}
			return true;
		}

		// The function's first instructions, here. False when a rip-relative read can't reach its target.
		constexpr bool PutMoved(Writer& a_w, std::span<const std::uint8_t> a_moved, const Place& a_place)
		{
			const auto movedAt = a_w.Size();
			for (const auto b : a_moved) {
				a_w.Byte(b);
			}
			for (std::size_t k = 1; k + 4 <= a_moved.size(); ++k) {
				if ((a_place.ripDisps >> k & 1u) == 0) {
					continue;
				}
				// The instruction reads [its own end + disp]: from the stub, the same place is (movedFrom - stub's copy) further.
				const auto& b = a_moved;
				const auto  disp = static_cast<std::int32_t>(static_cast<std::uint32_t>(b[k]) | (static_cast<std::uint32_t>(b[k + 1]) << 8) |
				                                            (static_cast<std::uint32_t>(b[k + 2]) << 16) | (static_cast<std::uint32_t>(b[k + 3]) << 24));
				const auto  shift = static_cast<std::int64_t>(a_place.movedFrom) - static_cast<std::int64_t>(a_place.stub + movedAt);
				const auto  moved = static_cast<std::int64_t>(disp) + shift;
				if (moved < INT32_MIN || moved > INT32_MAX) {
					return false;
				}
				a_w.Patch32(movedAt + k, static_cast<std::uint32_t>(static_cast<std::int32_t>(moved)));
			}
			return true;
		}
	}

	// The stub for probe a_probe: a_on is the recording byte's address, a_record the recorder's (void(uint32, uint64,
	// uint64, uint64, uint64, uint64)), a_moved the function's first whole instructions (none for a call or a slot), a_next where it goes
	// on. With a_wrap the stub calls a_next instead of jumping there, and records again as it returns (see Wrap below).
	// Nothing when it doesn't fit its room, a_moved is too long, or a rip-relative read can't reach its target from the stub.
	//
	// A wrap, after the moved instructions:
	//   sub rsp, 0x58; call qword [next]                 a frame of its own: 0x20 shadow, Record's fifth and sixth arguments at 0x20 and 0x28, xmm0 at 0x30, rax at 0x40
	//   mov [rsp+0x40], rax; mov rax, &on; cmp byte [rax], 0; je out
	//   movups [rsp+0x30], xmm0; Record(probe | EXIT, 0, 0, 0, 0, 0); movups xmm0, [rsp+0x30]
	// out:
	//   mov rax, [rsp+0x40]; add rsp, 0x58; ret          the function's value (rax or xmm0) back to its caller
	//   dq next
	// Only for a function that takes no stack arguments, and moved instructions that neither move rsp nor address memory
	// by it (the rest of the function runs in the stub's frame, not the one they saw) (Probes::Wrap).
	constexpr std::optional<Code> Build(std::uint32_t a_probe, std::uintptr_t a_on, std::uintptr_t a_record, std::span<const std::uint8_t> a_moved, std::uintptr_t a_next,
		const Place& a_place = {}, bool a_wrap = false)
	{
		if (!detail::Movable(a_moved, a_place)) {
			return std::nullopt;
		}
		detail::Writer w;
		// Off: rax is saved around the flag's read; cmp sets flags only, which no function takes as an argument.
		w.Put({ 0x50 });              // push rax
		w.Put({ 0x48, 0xB8 });        // mov rax, imm64
		w.U64(a_on);
		w.Put({ 0x80, 0x38, 0x00 });  // cmp byte ptr [rax], 0
		w.Put({ 0x58 });              // pop rax (flags kept)
		w.Put({ 0x0F, 0x84 });        // je rel32 skip
		const auto skipRel = w.Size();
		w.U32(0);
		const auto afterJe = w.Size();
		w.code.saveBegin = static_cast<std::uint16_t>(afterJe);

		w.Put({ 0x9C });                                     // pushfq
		w.Put({ 0x50, 0x51, 0x52 });                         // push rax, rcx, rdx
		w.Put({ 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53 });  // push r8, r9, r10, r11
		w.Put({ 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00 });  // sub rsp, 0x98
		// movups to (0x11) or from (0x10) [rsp+0x30+16x], xmmx: above the shadow space and the two stack arguments
		const auto floats = [&w](std::uint8_t a_opcode) {
			for (std::uint8_t x = 0; x < 6; ++x) {
				w.Put({ 0x0F, a_opcode, static_cast<std::uint8_t>(0x84 | (x << 3)), 0x24 });  // [rsp+disp32]: xmm5's 0x80 is past a disp8
				w.U32(0x30u + 0x10u * x);
			}
		};
		floats(0x11);
		w.Put({ 0x48, 0x8B, 0x84, 0x24, 0xD8, 0x00, 0x00, 0x00 });  // mov rax, [rsp+0xD8]: past the 0x98 and the eight pushes, the return address
		w.Put({ 0x48, 0x89, 0x44, 0x24, 0x28 });  // mov [rsp+0x28], rax: Record's sixth argument
		w.Put({ 0x4C, 0x89, 0x4C, 0x24, 0x20 });  // mov [rsp+0x20], r9: Record's fifth argument
		w.Put({ 0x4D, 0x89, 0xC1 });  // mov r9, r8
		w.Put({ 0x49, 0x89, 0xD0 });  // mov r8, rdx
		w.Put({ 0x48, 0x89, 0xCA });  // mov rdx, rcx
		w.Put({ 0xB9 });              // mov ecx, imm32
		w.U32(a_probe);
		w.Put({ 0x48, 0xB8 });  // mov rax, imm64
		w.U64(a_record);
		w.Put({ 0xFF, 0xD0 });                         // call rax
		floats(0x10);
		w.code.saveEnd = static_cast<std::uint16_t>(w.Size());  // rsp still where the save left it: the unwind data's range ends here
		w.Put({ 0x48, 0x81, 0xC4, 0x98, 0x00, 0x00, 0x00 });  // add rsp, 0x98
		w.Put({ 0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58 });  // pop r11, r10, r9, r8
		w.Put({ 0x5A, 0x59, 0x58 });                         // pop rdx, rcx, rax
		w.Put({ 0x9D });                                     // popfq

		w.Patch32(skipRel, static_cast<std::uint32_t>(w.Size() - afterJe));
		if (!detail::PutMoved(w, a_moved, a_place)) {
			return std::nullopt;
		}
		if (!a_wrap) {
			w.Put({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });  // jmp qword ptr [rip+0]
			w.U64(a_next);
		} else {
			w.code.wrapBegin = static_cast<std::uint16_t>(w.Size());
			w.Put({ 0x48, 0x83, 0xEC, 0x58 });  // sub rsp, 0x58
			w.Put({ 0xFF, 0x15 });              // call qword ptr [rip+disp32]: next, kept after the ret (no register touched)
			const auto nextRel = w.Size();
			w.U32(0);
			const auto afterCall = w.Size();
			w.Put({ 0x48, 0x89, 0x44, 0x24, 0x40 });  // mov [rsp+0x40], rax
			w.Put({ 0x48, 0xB8 });                    // mov rax, imm64
			w.U64(a_on);
			w.Put({ 0x80, 0x38, 0x00 });  // cmp byte ptr [rax], 0
			w.Put({ 0x0F, 0x84 });        // je rel32 out
			const auto outRel = w.Size();
			w.U32(0);
			const auto afterOut = w.Size();
			w.Put({ 0x0F, 0x11, 0x44, 0x24, 0x30 });  // movups [rsp+0x30], xmm0
			w.Put({ 0xB9 });                          // mov ecx, imm32
			w.U32(a_probe | EXIT);
			w.Put({ 0x31, 0xD2 });        // xor edx, edx
			w.Put({ 0x48, 0x89, 0x54, 0x24, 0x20 });  // mov [rsp+0x20], rdx
			w.Put({ 0x48, 0x89, 0x54, 0x24, 0x28 });  // mov [rsp+0x28], rdx
			w.Put({ 0x45, 0x31, 0xC0 });  // xor r8d, r8d
			w.Put({ 0x45, 0x31, 0xC9 });  // xor r9d, r9d
			w.Put({ 0x48, 0xB8 });        // mov rax, imm64
			w.U64(a_record);
			w.Put({ 0xFF, 0xD0 });                    // call rax
			w.Put({ 0x0F, 0x10, 0x44, 0x24, 0x30 });  // movups xmm0, [rsp+0x30]
			w.Patch32(outRel, static_cast<std::uint32_t>(w.Size() - afterOut));
			w.Put({ 0x48, 0x8B, 0x44, 0x24, 0x40 });  // mov rax, [rsp+0x40]
			w.Put({ 0x48, 0x83, 0xC4, 0x58 });        // add rsp, 0x58
			w.Put({ 0xC3 });                          // ret
			w.code.wrapEnd = static_cast<std::uint16_t>(w.Size());
			w.Patch32(nextRel, static_cast<std::uint32_t>(w.Size() - afterCall));
			w.U64(a_next);
		}
		if (w.Size() > SIZE) {
			return std::nullopt;
		}
		return w.code;
	}

	// --- the timed stub ---
	//
	// Records as the function is entered and again as it returns, whatever its first instructions and its stack arguments:
	// the function runs with a frame of ours above it that holds a copy of the caller's shadow space and stack arguments,
	// so [rsp+8], [rsp+0x28] and on are where its code expects them.
	//
	//   push rax; mov rax, &on; cmp byte [rax], 0; pop rax; je inner     recording off: one load, and on as a plain stub
	//   sub rsp, FRAME                                                   one frame for all of it
	//   mov [..], rax, rcx, rdx, r8..r11; movups [..], xmm0..xmm5        every volatile register
	//   Record(probe | TIMED, rcx, rdx, r8, r9, caller)                  rax: TAKEN and the tag, or 0 (the probe is not selected)
	//   rsp, or the end of what is to be copied, outside this thread's stack (gs:[0x10], gs:[8]): rax = 0
	//   mov [TICKET], rax; if not 0, copy COPIED qwords from above the return address to rsp
	//   the registers back
	//   cmp qword [TICKET], 0; je plain
	//   call inner
	//   mov [..], rax; cmp byte [on], 0; je out
	//   the other volatile registers saved; Record(probe | EXIT, ticket, 0, 0, 0, 0); and back
	// out:
	//   mov rax, [..]; add rsp, FRAME; ret
	// plain:
	//   add rsp, FRAME                                                   not timed: the caller's own stack again
	// inner:
	//   <the function's first instructions, moved here>; jmp qword [rip+0]; dq <next>
	//
	// Every volatile register is kept across the return too, not only rax and xmm0: a compiler that sees both sides of a
	// call may count on one the function leaves alone. The arithmetic flags are not saved: as in every stub, the function
	// already gets those of the recording byte's cmp, and none takes flags as an argument. The rest of them Record keeps, as
	// the ABI has it.
	//
	// The copy never reads past the end of the stack. The outermost functions of a thread or a fiber can have less than
	// COPIED qwords above them, and code on a stack the system doesn't know of (one switched to by hand) can't be checked:
	// both run as from a plain stub, entered and not timed (Timing.h: unfinished).
	//
	// What it can't do:
	// - a function with more than ARGS stack arguments (4 + ARGS in all) reads the rest from our frame: wrong values, and
	//   nothing here can see it. No way to tell from the outside how many a function takes.
	// - code that reads its own return address (to see who called) finds the stub's, and code that walks to its caller's
	//   frame by a fixed distance finds ours.
	// - each timed call under way holds FRAME bytes more of the stack.
	inline constexpr std::size_t ARGS = 16;  // stack arguments copied
	inline constexpr std::size_t COPIED = 4 + ARGS;  // qwords: the shadow space and those

	namespace detail
	{
		// The timed frame, from rsp as inner is called (16-aligned): the copy (Record's shadow space and stack arguments
		// before and after it is needed), xmm0..xmm5, rax to r11, the ticket.
		inline constexpr std::uint32_t FLOATS = 8 * COPIED;
		inline constexpr std::uint32_t INTS = FLOATS + 6 * 16;
		inline constexpr std::uint32_t TICKET = INTS + 7 * 8;
		inline constexpr std::uint32_t FRAME = TICKET + 8 + 8;  // 8 past a 16-byte boundary, as rsp is at entry
		static_assert(FLOATS % 16 == 0 && FRAME % 16 == 8);

		// mov [rsp+a_at], reg (0x89) or mov reg, [rsp+a_at] (0x8B); a_reg by its number.
		constexpr void Int(Writer& a_w, std::uint8_t a_opcode, std::uint8_t a_reg, std::uint32_t a_at)
		{
			a_w.Put({ static_cast<std::uint8_t>(a_reg >= 8 ? 0x4C : 0x48), a_opcode, static_cast<std::uint8_t>(0x84 | ((a_reg & 7) << 3)), 0x24 });
			a_w.U32(a_at);
		}

		// rcx, rdx, r8..r11 and xmm0..xmm5 (rax is the caller's concern) to the frame, or back.
		constexpr void Volatiles(Writer& a_w, bool a_save)
		{
			constexpr std::array<std::uint8_t, 6> regs{ 1, 2, 8, 9, 10, 11 };
			for (std::uint32_t i = 0; i < regs.size(); ++i) {
				Int(a_w, a_save ? 0x89 : 0x8B, regs[i], INTS + 8 + 8 * i);
			}
			for (std::uint32_t x = 0; x < 6; ++x) {
				a_w.Put({ 0x0F, static_cast<std::uint8_t>(a_save ? 0x11 : 0x10), static_cast<std::uint8_t>(0x84 | (x << 3)), 0x24 });  // movups
				a_w.U32(FLOATS + 16 * x);
			}
		}
	}

	// The timed stub for probe a_probe: as Build, but a_record returns a uint64 (TAKEN), and a_moved may be anything Build takes,
	// rsp in it included; none for a call, a slot, or a function another hook begins (a_next is then the whole of it).
	constexpr std::optional<Code> BuildTimed(std::uint32_t a_probe, std::uintptr_t a_on, std::uintptr_t a_record, std::span<const std::uint8_t> a_moved, std::uintptr_t a_next,
		const Place& a_place = {})
	{
		using namespace detail;
		if (!Movable(a_moved, a_place)) {
			return std::nullopt;
		}
		Writer w;
		w.Put({ 0x50 });              // push rax
		w.Put({ 0x48, 0xB8 });        // mov rax, imm64
		w.U64(a_on);
		w.Put({ 0x80, 0x38, 0x00 });  // cmp byte ptr [rax], 0
		w.Put({ 0x58 });              // pop rax
		w.Put({ 0x0F, 0x84 });        // je rel32 inner
		const auto offRel = w.Size();
		w.U32(0);

		w.code.wrapBegin = static_cast<std::uint16_t>(w.Size());
		w.Put({ 0x48, 0x81, 0xEC });  // sub rsp, FRAME
		w.U32(FRAME);
		Int(w, 0x89, 0, INTS);  // mov [rsp+INTS], rax
		Volatiles(w, true);
		Int(w, 0x8B, 0, FRAME);                   // mov rax, [rsp+FRAME]: the return address
		w.Put({ 0x48, 0x89, 0x44, 0x24, 0x28 });  // mov [rsp+0x28], rax: Record's sixth argument
		w.Put({ 0x4C, 0x89, 0x4C, 0x24, 0x20 });  // mov [rsp+0x20], r9: its fifth
		w.Put({ 0x4D, 0x89, 0xC1 });              // mov r9, r8
		w.Put({ 0x49, 0x89, 0xD0 });              // mov r8, rdx
		w.Put({ 0x48, 0x89, 0xCA });              // mov rdx, rcx
		w.Put({ 0xB9 });                          // mov ecx, imm32
		w.U32(a_probe | TIMED);
		w.Put({ 0x48, 0xB8 });  // mov rax, imm64
		w.U64(a_record);
		w.Put({ 0xFF, 0xD0 });  // call rax

		// Within this thread's stack? rsp not below its limit, the copy's end not above its base (the TEB's, which a fiber
		// switch keeps right).
		w.Put({ 0x65, 0x48, 0x3B, 0x24, 0x25, 0x10, 0x00, 0x00, 0x00 });  // cmp rsp, gs:[0x10]
		w.Put({ 0x72 });                                                  // jb no
		const auto lowRel = w.Size();
		w.Byte(0);
		w.Put({ 0x48, 0x8D, 0x8C, 0x24 });  // lea rcx, [rsp+disp32]
		w.U32(FRAME + 8 + 8 * COPIED);
		w.Put({ 0x65, 0x48, 0x3B, 0x0C, 0x25, 0x08, 0x00, 0x00, 0x00 });  // cmp rcx, gs:[8]
		w.Put({ 0x76 });                                                  // jbe yes
		const auto yesRel = w.Size();
		w.Byte(0);
		w.Land8(lowRel);
		w.Put({ 0x31, 0xC0 });  // no: xor eax, eax
		w.Land8(yesRel);
		Int(w, 0x89, 0, TICKET);      // yes: mov [rsp+TICKET], rax
		w.Put({ 0x48, 0x85, 0xC0 });  // test rax, rax
		w.Put({ 0x74 });              // je copied
		const auto copiedRel = w.Size();
		w.Byte(0);
		w.Put({ 0xB9 });  // mov ecx, COPIED
		w.U32(static_cast<std::uint32_t>(COPIED));
		const auto loop = w.Size();
		w.Put({ 0x48, 0x8B, 0x84, 0xCC });  // mov rax, [rsp+rcx*8+FRAME]: qword rcx above the return address
		w.U32(FRAME);
		w.Put({ 0x48, 0x89, 0x44, 0xCC, 0xF8 });  // mov [rsp+rcx*8-8], rax
		w.Put({ 0xFF, 0xC9 });                    // dec ecx
		w.Put({ 0x75, static_cast<std::uint8_t>(loop - (w.Size() + 2)) });  // jnz loop
		w.Land8(copiedRel);

		Volatiles(w, false);
		Int(w, 0x8B, 0, INTS);              // mov rax, [rsp+INTS]
		w.Put({ 0x48, 0x83, 0xBC, 0x24 });  // cmp qword ptr [rsp+TICKET], 0
		w.U32(TICKET);
		w.Byte(0);
		w.Put({ 0x0F, 0x84 });  // je rel32 plain
		const auto plainRel = w.Size();
		w.U32(0);
		w.Put({ 0xE8 });  // call rel32 inner
		const auto innerRel = w.Size();
		w.U32(0);

		Int(w, 0x89, 0, INTS);  // mov [rsp+INTS], rax
		w.Put({ 0x48, 0xB8 });  // mov rax, imm64
		w.U64(a_on);
		w.Put({ 0x80, 0x38, 0x00 });  // cmp byte ptr [rax], 0
		w.Put({ 0x0F, 0x84 });        // je rel32 out
		const auto outRel = w.Size();
		w.U32(0);
		Volatiles(w, true);
		w.Put({ 0xB9 });  // mov ecx, imm32
		w.U32(a_probe | EXIT);
		Int(w, 0x8B, 2, TICKET);                  // mov rdx, [rsp+TICKET]
		w.Put({ 0x45, 0x31, 0xC0 });              // xor r8d, r8d
		w.Put({ 0x45, 0x31, 0xC9 });              // xor r9d, r9d
		w.Put({ 0x4C, 0x89, 0x44, 0x24, 0x20 });  // mov [rsp+0x20], r8
		w.Put({ 0x4C, 0x89, 0x44, 0x24, 0x28 });  // mov [rsp+0x28], r8
		w.Put({ 0x48, 0xB8 });                    // mov rax, imm64
		w.U64(a_record);
		w.Put({ 0xFF, 0xD0 });  // call rax
		Volatiles(w, false);
		w.Land32(outRel);
		Int(w, 0x8B, 0, INTS);        // out: mov rax, [rsp+INTS]
		w.Put({ 0x48, 0x81, 0xC4 });  // add rsp, FRAME
		w.U32(FRAME);
		w.Put({ 0xC3 });  // ret
		w.Land32(plainRel);
		w.Put({ 0x48, 0x81, 0xC4 });  // plain: add rsp, FRAME
		w.U32(FRAME);
		w.code.wrapEnd = static_cast<std::uint16_t>(w.Size());

		w.Land32(offRel);  // inner:
		w.Land32(innerRel);
		if (!PutMoved(w, a_moved, a_place)) {
			return std::nullopt;
		}
		w.Put({ 0xFF, 0x25, 0x00, 0x00, 0x00, 0x00 });  // jmp qword ptr [rip+0]
		w.U64(a_next);
		if (w.Size() > TIMED_SIZE) {
			return std::nullopt;
		}
		return w.code;
	}

	// The x64 unwind data for a stub's two framed stretches (Code's saveBegin..saveEnd, and a wrap's wrapBegin..wrapEnd),
	// so a stack walk taken inside Record (a crash report, a profiler, the exception dispatch) steps over the stub to the
	// engine's caller. Outside them (the off check's push and pop, the restore, the moved instructions) a stub is taken for
	// a leaf: right, but for the few instructions where it has pushed. Each code is UWOP_ALLOC_SMALL (op 2) or, for
	// 0x98, UWOP_ALLOC_LARGE (op 1) with the size / 8 in the next slot; the volatile registers saved need no restoring.
	//   UNWIND_INFO: version 1, no flags; prolog size; count of codes; no frame register; codes, latest first.
	inline constexpr std::array<std::uint8_t, 24> SAVE_UNWIND{
		0x01, 19, 10, 0x00,  // the prolog: pushfq (1), seven pushes (2, 3, 4, 6, 8, 10, 12), sub rsp, 0x98 (19)
		19, 0x01, 0x13, 0x00,  // 19: alloc 0x98 (19 * 8)
		12, 0x02, 10, 0x02, 8, 0x02, 6, 0x02, 4, 0x02, 3, 0x02, 2, 0x02, 1, 0x02,  // each push: alloc 8
	};
	inline constexpr std::array<std::uint8_t, 8> WRAP_UNWIND{
		0x01, 4, 1, 0x00,  // the prolog: sub rsp, 0x58 (4 bytes)
		4, 0xA2, 0x00, 0x00,  // 4: alloc 0x58 ((10 + 1) * 8); a slot of padding
	};
	// A timed stub's one stretch, from its sub to its last add: the sub is its whole prolog and rsp stays put until an add.
	inline constexpr std::array<std::uint8_t, 8> TIMED_UNWIND{
		0x01, 7, 2, 0x00,  // the prolog: sub rsp, FRAME (7 bytes)
		7, 0x01, static_cast<std::uint8_t>(detail::FRAME / 8), 0x00,  // 7: alloc FRAME
	};
	static_assert(detail::FRAME / 8 <= 0xFF);
}
