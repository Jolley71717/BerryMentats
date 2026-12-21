#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

// What a probe may patch at a place nobody checked by hand (docs/ENGINE-TRACE.md, "Probes picked by ID"), and whose hook
// it stacks on: game-free, so the unit tests run it on bytes taken from the game and on code written for them.
//
// A function picked by its Address Library ID has no table entry whose bytes someone read in the decompile, so the plugin
// reads them itself, with a real x64 decoder (Zydis, lib/zydis): its first whole instructions (5 bytes at least, for the
// jump) are moved to the probe's stub only when each can run there the same. A rip-relative operand is set again for the
// stub's place (Stub::Place's ripDisps); anything else that depends on where it runs, or that ends the function, is a
// refusal: a branch or a call among them, an int3 (padding: the function is shorter than a jump), a return. The function's
// bounds come from the exe's .pdata (its RUNTIME_FUNCTIONs): the ID must be where a function starts, the moved bytes must
// end inside it, and nothing in the function's own code (its range and its chained parts) may jump into them, or take the
// address of a byte inside them.
//
// A function another plugin has hooked already starts with that hook's jump: a 5-byte `E9 rel32` or a 6-byte `FF 25 disp32`
// (`jmp qword [rip+disp32]`), the forms detour libraries, the script extenders' BranchTrampoline (Write5Branch, Write6Branch) and
// CommonLib's write_branch leave. Such a start is stacked on, not refused: the probe's stub records and then jumps where
// their jump went (read from their jump, never copied as bytes), so their hook still runs, and the game's code through it.
namespace Trace::Decode
{
	inline constexpr std::size_t MAX_MOVED = 24;  // four bytes short of a jump, then one instruction of up to 15: 19 at most
	inline constexpr std::size_t JUMP_SIZE = 5;   // the E9 rel32 written at the function's start

	// One .pdata entry, as IMAGE_RUNTIME_FUNCTION_ENTRY lays it out: the function's range and its unwind data, by RVA.
	struct Function
	{
		std::uint32_t begin = 0;
		std::uint32_t end = 0;
		std::uint32_t unwind = 0;
	};
	static_assert(sizeof(Function) == 12);

	// The game's image as this process maps it (or, in a test, bytes laid out as one): RVA 0 at a_base, a_size bytes, and
	// its .pdata entries, sorted by begin as the format has them. Runtime addresses are base + RVA.
	struct Range
	{
		std::uint32_t begin = 0;
		std::uint32_t end = 0;
	};

	// A chained part of a function (code the compiler moved out of line, its .pdata entry's unwind data chained to the
	// function's): the function's start, and the part's range.
	struct Part
	{
		std::uint32_t root = 0;
		Range         range;
	};

	struct Image
	{
		const std::uint8_t*       base = nullptr;
		std::size_t               size = 0;
		std::span<const Function> functions;
		std::span<const Part>     parts;       // ChainedParts' answer, sorted by root: PartsOf looks there, when partsKnown
		bool                      partsKnown = false;

		[[nodiscard]] std::uintptr_t Address(std::uint32_t a_rva) const { return reinterpret_cast<std::uintptr_t>(base) + a_rva; }

		// The bytes at [a_rva, a_rva + a_size), or none when any is outside the image.
		[[nodiscard]] std::span<const std::uint8_t> Bytes(std::uint32_t a_rva, std::size_t a_size) const
		{
			if (!base || a_rva > size || a_size > size - a_rva) {
				return {};
			}
			return { base + a_rva, a_size };
		}
	};

	// Reads a_out.size() bytes at a_address (another module's memory, a trampoline); false when they can't be read. The
	// plugin's reads with ReadProcessMemory, so an address freed or never mapped is a false, not a fault.
	using Reader = std::function<bool(std::uintptr_t a_address, std::span<std::uint8_t> a_out)>;

	// The function that starts at a_rva by .pdata, or why there is none: no entry begins there (not a function's start,
	// or a leaf function with no unwind data, whose end nobody can tell), or the entry is a chained part of another one.
	std::optional<Range> FunctionAt(const Image& a_image, std::uint32_t a_rva, std::string* a_why = nullptr);

	// The function's other parts: the .pdata entries whose chain of unwind data leads back to the one at a_begin (code the
	// compiler moved out of line, still the same function's).
	std::vector<Range> PartsOf(const Image& a_image, std::uint32_t a_begin);

	// Every chained part in the image, sorted by its function's start (one pass over .pdata, for an Image's parts).
	std::vector<Part> ChainedParts(const Image& a_image);

	// One instruction, as far as moving it and scanning for jumps needs.
	struct Instruction
	{
		std::uint8_t                 length = 0;
		bool                         branch = false;     // it transfers control: a jump, a call, a return, an interrupt, a system call
		bool                         interrupt = false;  // int3 and the like (int3 is the compiler's padding between functions)
		bool                         ret = false;
		bool                         call = false;
		bool                         jump = false;       // an unconditional jump (relative or not)
		bool                         relative = false;   // it depends on where it is: a relative branch or a rip-relative operand
		std::uint8_t                 ripDisp = 0;        // a rip-relative operand: where its disp32 is in the instruction (0: none)
		std::optional<std::uint64_t> target;             // a relative branch's target, or a rip-relative operand's address
	};

	// The instruction at a_bytes' start, as if at a_at; nothing when the bytes are not a whole valid one.
	std::optional<Instruction> DecodeOne(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at);

	enum class Form : std::uint8_t
	{
		kMove,      // the function's own first instructions are moved to the stub
		kJump,      // another hook's E9 rel32 at its start: the stub goes on where it went
		kIndirect,  // another hook's FF 25 disp32 at its start: likewise, through the pointer it reads
	};

	// How to probe a function at its start, or why not (refused not empty).
	struct Plan
	{
		Form                                form = Form::kMove;
		std::array<std::uint8_t, MAX_MOVED> moved{};  // kMove: the whole instructions to move, as the game has them
		std::uint8_t                        size = 0;
		std::uint32_t                       ripDisps = 0;  // kMove: bit k set, a rip-relative disp32 at moved byte k
		std::uint64_t                       target = 0;    // kJump, kIndirect: where their jump goes
		std::uint8_t                        replaced = 0;  // kJump, kIndirect: their jump's length (5 or 6; ours covers 5)
		std::string                         refused;

		[[nodiscard]] bool Ok() const { return refused.empty(); }
		[[nodiscard]] bool Stacked() const { return Ok() && form != Form::kMove; }
	};

	// A hook's jump at a function's start (a_bytes, 6 of them at least, at a_at): E9 rel32 or FF 25 disp32, the latter's
	// pointer read with a_read. Nothing when a_bytes start with neither; a refusal when the pointer can't be read.
	std::optional<Plan> StackOn(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at, const Reader& a_read);

	// The plan for a probe at the start of the function at a_rva (picked by ID): refused unless it is a function's start
	// by .pdata; stacked on a hook already there; else its first whole instructions, checked as the header says.
	Plan PlanEntry(const Image& a_image, std::uint32_t a_rva, const Reader& a_read);

	// Where a jump of the kinds trampolines are made of goes: E9 rel32, EB rel8, FF 25 disp32 (through its pointer),
	// `mov rax, imm64; jmp rax` and `mov r11, imm64; jmp r11`. Nothing for anything else.
	std::optional<std::uint64_t> JumpTarget(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at, const Reader& a_read);

	// a_target followed through trampolines (JumpTarget) while a_owned says no module owns it, a_hops at most: where a
	// stacked-on hook's own code is, so the log can say whose it is.
	std::uint64_t Follow(std::uint64_t a_target, const Reader& a_read, const std::function<bool(std::uint64_t)>& a_owned, int a_hops = 3);
}
