#include "trace/Decode.h"

#include <Zydis/Zydis.h>

#include <algorithm>
#include <cstring>
#include <format>

namespace Trace::Decode
{
	namespace
	{
		constexpr std::uint8_t UNW_FLAG_CHAININFO = 0x4;
		constexpr std::uint32_t RUNTIME_FUNCTION_INDIRECT = 0x1;  // an entry whose unwind field points at another entry
		constexpr int           MAX_CHAIN = 32;

		const ZydisDecoder& Decoder()
		{
			static const ZydisDecoder decoder = [] {
				ZydisDecoder d{};
				ZydisDecoderInit(&d, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
				return d;
			}();
			return decoder;
		}

		std::uint32_t U32(std::span<const std::uint8_t> a_bytes, std::size_t a_at)
		{
			std::uint32_t value = 0;
			std::memcpy(&value, a_bytes.data() + a_at, sizeof(value));
			return value;
		}

		// The entry an entry's unwind data chains to (the function it is a part of), if it is a chained part.
		std::optional<Function> ChainedTo(const Image& a_image, const Function& a_function)
		{
			if ((a_function.unwind & RUNTIME_FUNCTION_INDIRECT) != 0) {
				const auto next = a_image.Bytes(a_function.unwind & ~RUNTIME_FUNCTION_INDIRECT, sizeof(Function));
				if (next.empty()) {
					return std::nullopt;
				}
				return Function{ U32(next, 0), U32(next, 4), U32(next, 8) };
			}
			// UNWIND_INFO: version and flags, the prolog's size, the count of codes, the frame register; the codes (two
			// bytes each, their count rounded up to even); then, with UNW_FLAG_CHAININFO, the RUNTIME_FUNCTION chained to.
			const auto header = a_image.Bytes(a_function.unwind, 4);
			if (header.empty() || ((header[0] >> 3) & UNW_FLAG_CHAININFO) == 0) {
				return std::nullopt;
			}
			const std::size_t codes = (static_cast<std::size_t>(header[2]) + 1) & ~std::size_t{ 1 };
			const auto        next = a_image.Bytes(a_function.unwind + 4 + static_cast<std::uint32_t>(2 * codes), sizeof(Function));
			if (next.empty()) {
				return std::nullopt;
			}
			return Function{ U32(next, 0), U32(next, 4), U32(next, 8) };
		}

		bool IsPart(const Image& a_image, const Function& a_function)
		{
			if ((a_function.unwind & RUNTIME_FUNCTION_INDIRECT) != 0) {
				return true;
			}
			const auto header = a_image.Bytes(a_function.unwind, 1);
			return !header.empty() && ((header[0] >> 3) & UNW_FLAG_CHAININFO) != 0;
		}

		std::string Hex(std::span<const std::uint8_t> a_bytes)
		{
			std::string out;
			for (const auto b : a_bytes) {
				out += std::format("{}{:02X}", out.empty() ? "" : " ", b);
			}
			return out;
		}
	}

	static std::optional<std::string> IntoMoved(const Image& a_image, std::span<const Range> a_ranges, std::uint32_t a_start, std::uint8_t a_size)
	{
		const auto inside = [&](std::uint64_t a_rva) { return a_rva > a_start && a_rva < a_start + a_size; };
		const auto base = a_image.Address(0);
		const auto rangeOf = [&](std::uint32_t a_rva) -> const Range* {
			for (const auto& r : a_ranges) {
				if (a_rva >= r.begin && a_rva < r.end) {
					return &r;
				}
			}
			return nullptr;
		};

		// A jump table's entries, or any other data in the function's ranges, that name a byte inside the moved ones: MSVC
		// puts a switch's tables of RVAs after the function's code, inside its .pdata range. Any 4 bytes, at any alignment:
		// a stray match only costs a refusal. The aligned values that name the function's own code are where its
		// switches go, places to decode from below.
		for (const auto& r : a_ranges) {
			const auto bytes = a_image.Bytes(r.begin, r.end - r.begin);
			for (std::size_t i = 0; i + 4 <= bytes.size(); ++i) {
				const auto value = U32(bytes, i);
				if (inside(value)) {
					return std::format("4 bytes at +{:X} in its code name +{} in (a switch's table of addresses, or data), inside the bytes a probe moves",
						r.begin + i, value - a_start);
				}
			}
		}
		std::vector<std::uint32_t> tables;
		for (const auto& r : a_ranges) {
			const auto bytes = a_image.Bytes(r.begin, r.end - r.begin);
			for (std::size_t i = (4 - (r.begin & 3)) & 3; i + 4 <= bytes.size(); i += 4) {
				const auto value = U32(bytes, i);
				if (rangeOf(value) && value != a_start) {
					tables.push_back(value);
				}
			}
		}

		// The function's code, followed from its start, its parts' starts and its switches' targets as the processor
		// would: on past a conditional branch and a call, on to an unconditional jump's target, stopping at a return, an
		// int3, an indirect jump, and anything that leaves the function's ranges (a tail call). Nothing it reaches may
		// branch into the moved bytes or take an address inside them.
		std::vector<std::vector<bool>> seen;  // by range, by byte: an instruction decoded there already
		for (const auto& r : a_ranges) {
			seen.emplace_back(r.end - r.begin, false);
		}
		std::vector<std::pair<std::uint32_t, bool>> work;  // where, and whether a decode failure there refuses
		for (const auto table : tables) {
			work.push_back({ table, false });
		}
		for (const auto& r : a_ranges) {
			work.push_back({ r.begin, false });  // a part may be a switch's tables, given an entry of its own
		}
		work.push_back({ a_start, true });   // first: what its start reaches is code for sure
		while (!work.empty()) {
			auto [rva, sure] = work.back();
			work.pop_back();
			for (;;) {
				const auto* range = rangeOf(rva);
				if (!range) {
					break;
				}
				auto&& mark = seen[static_cast<std::size_t>(range - a_ranges.data())][rva - range->begin];
				if (mark) {
					break;
				}
				mark = true;
				const auto bytes = a_image.Bytes(rva, std::min<std::size_t>(15, range->end - rva));
				const auto ins = DecodeOne(bytes, a_image.Address(rva));
				if (!ins) {
					if (sure) {
						return std::format("its code can't be decoded at +{:X} ({}), so jumps into its first bytes can't be ruled out", rva,
							Hex(bytes.first(std::min<std::size_t>(bytes.size(), 8))));
					}
					break;
				}
				if (ins->target && *ins->target >= base && inside(*ins->target - base)) {
					return std::format("the instruction at +{:X} {} +{} in, inside the bytes a probe moves", rva,
						ins->branch ? "jumps to" : "takes the address", *ins->target - base - a_start);
				}
				if (ins->ret || ins->interrupt) {
					break;
				}
				if (ins->call) {
					sure = false;  // it may not return (a no-return call can sit right before a switch's table): what follows may be data
				}
				if (ins->branch && !ins->call) {
					if (ins->target && *ins->target >= base && *ins->target - base < UINT32_MAX) {
						work.push_back({ static_cast<std::uint32_t>(*ins->target - base), sure });
					}
					if (ins->jump || !ins->target) {
						break;  // an unconditional or indirect jump: nothing falls through
					}
				}
				rva += ins->length;
			}
		}
		return std::nullopt;
	}

	std::optional<Range> FunctionAt(const Image& a_image, std::uint32_t a_rva, std::string* a_why)
	{
		const auto at = std::ranges::lower_bound(a_image.functions, a_rva, {}, &Function::begin);
		if (at == a_image.functions.end() || at->begin != a_rva) {
			if (a_why) {
				*a_why = std::format("no function starts at +{:X} by the exe's .pdata (an address inside one, data, or a leaf function with no unwind data)", a_rva);
			}
			return std::nullopt;
		}
		if (IsPart(a_image, *at)) {
			if (a_why) {
				*a_why = std::format("+{:X} begins a chained part of another function by the exe's .pdata, not a function", a_rva);
			}
			return std::nullopt;
		}
		if (at->end <= at->begin) {
			if (a_why) {
				*a_why = std::format("the .pdata entry at +{:X} has no length", a_rva);
			}
			return std::nullopt;
		}
		return Range{ at->begin, at->end };
	}

	std::vector<Part> ChainedParts(const Image& a_image)
	{
		std::vector<Part> out;
		for (const auto& f : a_image.functions) {
			if (!IsPart(a_image, f)) {
				continue;
			}
			// Up the chain to the function it belongs to: the first entry that isn't itself a part.
			auto chained = ChainedTo(a_image, f);
			for (int depth = 0; chained && depth < MAX_CHAIN; ++depth) {
				if (!IsPart(a_image, *chained)) {
					out.push_back({ chained->begin, { f.begin, f.end } });
					break;
				}
				chained = ChainedTo(a_image, *chained);
			}
		}
		std::ranges::sort(out, {}, [](const Part& a_part) { return std::pair{ a_part.root, a_part.range.begin }; });
		return out;
	}

	std::vector<Range> PartsOf(const Image& a_image, std::uint32_t a_begin)
	{
		std::vector<Part> all;
		auto              parts = a_image.parts;
		if (!a_image.partsKnown) {
			all = ChainedParts(a_image);
			parts = all;
		}
		std::vector<Range> out;
		for (auto at = std::ranges::lower_bound(parts, a_begin, {}, &Part::root); at != parts.end() && at->root == a_begin; ++at) {
			out.push_back(at->range);
		}
		return out;
	}

	std::optional<Instruction> DecodeOne(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at)
	{
		ZydisDecodedInstruction z;
		if (a_bytes.empty() || !ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&Decoder(), nullptr, a_bytes.data(), a_bytes.size(), &z))) {
			return std::nullopt;
		}
		Instruction out;
		out.length = z.length;
		switch (z.meta.category) {
		case ZYDIS_CATEGORY_CALL:
			out.branch = out.call = true;
			break;
		case ZYDIS_CATEGORY_COND_BR:
			out.branch = true;
			break;
		case ZYDIS_CATEGORY_UNCOND_BR:
			out.branch = out.jump = true;
			break;
		case ZYDIS_CATEGORY_RET:
			out.branch = out.ret = true;
			break;
		case ZYDIS_CATEGORY_INTERRUPT:
			out.branch = out.interrupt = true;
			break;
		case ZYDIS_CATEGORY_SYSCALL:
		case ZYDIS_CATEGORY_SYSRET:
			out.branch = true;
			break;
		default:
			out.branch = z.meta.branch_type != ZYDIS_BRANCH_TYPE_NONE;
			break;
		}
		out.relative = (z.attributes & ZYDIS_ATTRIB_IS_RELATIVE) != 0;
		const auto end = a_at + z.length;
		for (const auto& imm : z.raw.imm) {
			if (imm.is_relative) {
				out.target = end + static_cast<std::uint64_t>(imm.value.s);
			}
		}
		const bool modrm = (z.attributes & ZYDIS_ATTRIB_HAS_MODRM) != 0;
		const bool sib = (z.attributes & ZYDIS_ATTRIB_HAS_SIB) != 0;
		if (modrm && !sib && z.raw.modrm.mod == 0 && z.raw.modrm.rm == 5 && z.raw.disp.size == 32) {
			// [rip + disp32]: relative to the instruction's end, wherever it runs. With an address-size prefix it is
			// eip's: a place the stub can't keep, so leave ripDisp 0 with relative set and the caller refuses it.
			out.relative = true;
			if (z.address_width == 64) {
				out.ripDisp = z.raw.disp.offset;
				out.target = end + static_cast<std::uint64_t>(z.raw.disp.value);
			}
		}
		return out;
	}

	std::optional<Plan> StackOn(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at, const Reader& a_read)
	{
		if (a_bytes.size() >= 5 && a_bytes[0] == 0xE9) {
			Plan plan;
			plan.form = Form::kJump;
			plan.replaced = 5;
			plan.target = a_at + 5 + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(U32(a_bytes, 1))));
			return plan;
		}
		if (a_bytes.size() >= 6 && a_bytes[0] == 0xFF && a_bytes[1] == 0x25) {
			Plan plan;
			plan.form = Form::kIndirect;
			plan.replaced = 6;
			const auto                  slot = a_at + 6 + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(U32(a_bytes, 2))));
			std::array<std::uint8_t, 8> pointer{};
			if (!a_read || !a_read(static_cast<std::uintptr_t>(slot), pointer)) {
				plan.refused = std::format("it starts with another hook's jmp qword [rip+x] (FF 25), whose pointer at {:X} can't be read", slot);
				return plan;
			}
			std::memcpy(&plan.target, pointer.data(), sizeof(plan.target));
			if (plan.target == 0) {
				plan.refused = "it starts with another hook's jmp qword [rip+x] (FF 25), whose pointer is null";
			}
			return plan;
		}
		return std::nullopt;
	}

	Plan PlanEntry(const Image& a_image, std::uint32_t a_rva, const Reader& a_read)
	{
		Plan       plan;
		const auto function = FunctionAt(a_image, a_rva, &plan.refused);
		if (!function) {
			return plan;
		}
		const auto at = a_image.Address(a_rva);
		const auto length = function->end - function->begin;

		// Another plugin's hook already at the start: stacked on. Their jump is one instruction (no thread can stand inside
		// it), and ours covers its first five bytes only, so a trampoline of theirs that goes back past it still finds the
		// game's bytes there.
		if (const auto start = a_image.Bytes(a_rva, std::min<std::size_t>(6, a_image.size - a_rva)); !start.empty()) {
			if (auto stacked = StackOn(start, at, a_read)) {
				return std::move(*stacked);
			}
		}

		// The function's own first whole instructions, five bytes at least.
		while (plan.size < JUMP_SIZE) {
			const auto offset = static_cast<std::uint32_t>(plan.size);
			if (offset >= length) {
				plan.refused = std::format("the function is {} bytes long, too short for a 5-byte jump", length);
				return plan;
			}
			const auto bytes = a_image.Bytes(a_rva + offset, std::min<std::size_t>(15, length - offset));
			const auto ins = DecodeOne(bytes, at + offset);
			if (!ins) {
				plan.refused = std::format("the instruction at +{:X} (+{} in) can't be decoded within the function ({})", a_rva + offset, offset,
					Hex(bytes.first(std::min<std::size_t>(bytes.size(), 8))));
				return plan;
			}
			if (ins->interrupt) {
				plan.refused = std::format("an int3 at +{} in: padding, the function is too short for a 5-byte jump", offset);
				return plan;
			}
			if (ins->ret) {
				plan.refused = std::format("it returns at +{} in: too short for a 5-byte jump", offset);
				return plan;
			}
			if (ins->branch) {
				plan.refused = std::format("a {} branch at +{} in, among the first five bytes: it can't run from the stub", ins->relative ? "relative" : "call or indirect", offset);
				return plan;
			}
			if (ins->relative && ins->ripDisp == 0) {
				plan.refused = std::format("the instruction at +{} in is relative to where it is in a way the stub can't keep", offset);
				return plan;
			}
			if (plan.size + ins->length > MAX_MOVED) {
				plan.refused = "its first instructions are too long to move";
				return plan;
			}
			std::memcpy(plan.moved.data() + plan.size, bytes.data(), ins->length);
			if (ins->ripDisp != 0) {
				plan.ripDisps |= 1u << (plan.size + ins->ripDisp);
			}
			plan.size = static_cast<std::uint8_t>(plan.size + ins->length);
		}

		// Nothing in the function's own code may land inside the moved bytes, or take an address inside them: a jump there
		// would run half our jump. Its start itself is fine (it goes through the stub, as a call does).
		std::vector<Range> ranges{ *function };
		for (const auto& part : PartsOf(a_image, function->begin)) {
			ranges.push_back(part);
		}
		if (auto into = IntoMoved(a_image, ranges, a_rva, plan.size)) {
			plan.refused = std::move(*into);
		}
		return plan;
	}

	std::optional<std::uint64_t> JumpTarget(std::span<const std::uint8_t> a_bytes, std::uint64_t a_at, const Reader& a_read)
	{
		if (auto stacked = StackOn(a_bytes, a_at, a_read)) {
			return stacked->Ok() ? std::optional{ stacked->target } : std::nullopt;
		}
		if (a_bytes.size() >= 2 && a_bytes[0] == 0xEB) {
			return a_at + 2 + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(a_bytes[1])));
		}
		// mov rax, imm64; jmp rax  /  mov r11, imm64; jmp r11
		if (a_bytes.size() >= 12 && a_bytes[0] == 0x48 && a_bytes[1] == 0xB8 && a_bytes[10] == 0xFF && a_bytes[11] == 0xE0) {
			std::uint64_t to = 0;
			std::memcpy(&to, a_bytes.data() + 2, sizeof(to));
			return to;
		}
		if (a_bytes.size() >= 13 && a_bytes[0] == 0x49 && a_bytes[1] == 0xBB && a_bytes[10] == 0x41 && a_bytes[11] == 0xFF && a_bytes[12] == 0xE3) {
			std::uint64_t to = 0;
			std::memcpy(&to, a_bytes.data() + 2, sizeof(to));
			return to;
		}
		return std::nullopt;
	}

	std::uint64_t Follow(std::uint64_t a_target, const Reader& a_read, const std::function<bool(std::uint64_t)>& a_owned, int a_hops)
	{
		auto at = a_target;
		for (int hop = 0; hop < a_hops; ++hop) {
			if (a_owned && a_owned(at)) {
				return at;
			}
			std::array<std::uint8_t, 16> bytes{};
			if (!a_read || !a_read(static_cast<std::uintptr_t>(at), bytes)) {
				return at;
			}
			const auto next = JumpTarget(bytes, at, a_read);
			if (!next) {
				return at;
			}
			at = *next;
		}
		return at;
	}
}
