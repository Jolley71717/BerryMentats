#pragma once

#include "trace/Modules.h"
#include "trace/Record.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// What led up to a fault, written as the game may be going down (docs/ENGINE-TRACE.md, "What led up to it"): the last
// recorded calls before it, on every thread and on the faulting one, and whose code is on the faulting thread's stack.
//
// Everything here runs in the plugin's exception handler (src/plugin/Main.cpp), on whatever thread faulted, which may
// hold any lock there is: no lock, no allocation, no std::format, every loop bounded. It is free of the game and of
// Windows: memory that isn't ours is read by the reader the handler passes in, which must not fault.
namespace Trace::CrashTail
{
	inline constexpr std::size_t LAST_CALLS = 40;              // the last calls on any thread
	inline constexpr std::size_t LAST_OWN = 15;                // ... and on the thread that faulted
	inline constexpr std::size_t MOST_LOOKED = 1 << 16;        // ring rows gone through for them, at most (a few milliseconds)
	inline constexpr std::size_t STACK_BYTES = 64 * 1024;      // of the stack looked through
	inline constexpr std::size_t MOST_ADDRESSES = 32;          // code addresses named from it
	inline constexpr std::size_t PAGE = 4096;                  // what one read of the stack never crosses
	inline constexpr std::size_t NAME_WIDTH = 64;              // a probe's or a DLL's name, cut to it
	inline constexpr std::size_t TEXT_SIZE = 20 * 1024;        // all of a tail: about 16 KB with every line at its longest

	// Text into a fixed buffer: cut short, never overrun.
	class Writer
	{
	public:
		explicit Writer(std::span<char> a_out) noexcept :
			out(a_out)
		{}

		Writer& Put(std::string_view a_text) noexcept
		{
			for (const auto c : a_text) {
				if (size < out.size()) {
					out[size++] = c;
				}
			}
			return *this;
		}

		// A name from elsewhere: cut to NAME_WIDTH, and nothing in it that would break the line.
		Writer& Name(std::string_view a_name) noexcept
		{
			for (const auto c : a_name.substr(0, NAME_WIDTH)) {
				const char shown = static_cast<unsigned char>(c) < 0x20 || c == 0x7F ? '?' : c;
				Put({ &shown, 1 });
			}
			return *this;
		}

		// a_value in base 10 or 16 (capitals), with zeros in front up to a_width digits.
		Writer& Number(std::uint64_t a_value, int a_base = 10, std::size_t a_width = 0) noexcept
		{
			char       digits[24]{};
			const auto end = std::to_chars(digits, digits + sizeof(digits), a_value, a_base).ptr;
			for (auto i = static_cast<std::size_t>(end - digits); i < a_width; ++i) {
				Put("0");
			}
			for (auto* c = digits; c != end; ++c) {
				const char shown = *c >= 'a' && *c <= 'f' ? static_cast<char>(*c - 'a' + 'A') : *c;
				Put({ &shown, 1 });
			}
			return *this;
		}

		Writer& Hex(std::uint64_t a_value, std::size_t a_width = 0) noexcept { return Number(a_value, 16, a_width); }
		Writer& Line() noexcept { return Put("\r\n"); }

		[[nodiscard]] std::string_view Text() const noexcept { return { out.data(), size }; }

	private:
		std::span<char> out;
		std::size_t     size = 0;
	};

	// The fault, and what is needed to say whose an address is and which probe a row is of.
	struct Scene
	{
		std::uint32_t    thread = 0;          // the thread that faulted
		std::uint64_t    now = 0;             // the clock of Row::time as the fault came
		std::uint64_t    ticksPerSecond = 0;  // of it (0: not known)
		const ModuleMap* modules = nullptr;
		std::uintptr_t   stubs = 0;           // the probes' stubs' memory
		std::size_t      stubsSize = 0;
		std::string_view (*nameOf)(std::size_t) noexcept = nullptr;

		[[nodiscard]] bool InStubs(std::uint64_t a_address) const noexcept { return stubs != 0 && a_address >= stubs && a_address - stubs < stubsSize; }
	};

	// Whose a_address is, as Modules.h's Describe says it, and "stub+40" for a probe's stub.
	inline void PutAddress(Writer& a_out, std::uint64_t a_address, const Scene& a_scene) noexcept
	{
		if (a_scene.InStubs(a_address)) {
			a_out.Put("stub+").Hex(a_address - a_scene.stubs);
		} else if (const auto m = a_scene.modules ? a_scene.modules->Find(a_address) : nullptr) {
			if (!m->game) {
				a_out.Name(m->Name());
			}
			a_out.Put("+").Hex(a_address - m->base);
		} else {
			a_out.Put("?").Hex(a_address);
		}
	}

	// --- the last calls ---

	// Big for a stack that may be nearly used up: the handler keeps one, for the one thread at a time that writes.
	struct Calls
	{
		std::array<Row, LAST_CALLS> last{};  // newest first
		std::array<Row, LAST_OWN>   own{};   // likewise, the faulting thread's
		std::size_t                 lastCount = 0;
		std::size_t                 ownCount = 0;
		std::uint64_t               skipped = 0;  // rows passed over: being written as they were read, or given up
	};

	// The other threads run on, so a row whose time is after the fault's is left out: it didn't lead up to it.
	inline void Gather(const Ring& a_ring, const Scene& a_scene, Calls& a_out) noexcept
	{
		a_out.lastCount = a_out.ownCount = 0;
		a_out.skipped = a_ring.Newest(MOST_LOOKED, [&](const Row& a_row) noexcept {
			if (a_row.time > a_scene.now) {
				return true;
			}
			if (a_out.lastCount < LAST_CALLS) {
				a_out.last[a_out.lastCount++] = a_row;
			}
			if (a_row.thread == a_scene.thread && a_out.ownCount < LAST_OWN) {
				a_out.own[a_out.ownCount++] = a_row;
			}
			return a_out.lastCount < LAST_CALLS || a_out.ownCount < LAST_OWN;
		});
	}

	// "  0.412 ms before  main  frame 4521  Actor_Reset3D  tag FF000801  extra 0  from +C74310". In whole numbers: the
	// faulting code may have left the floating point unit set to raise.
	inline void PutCall(Writer& a_out, const Row& a_row, const Scene& a_scene) noexcept
	{
		a_out.Put("  ");
		if (a_row.time == 0 || a_scene.ticksPerSecond == 0) {
			a_out.Put("? ms before  ");
		} else {
			const auto ticks = a_scene.now - a_row.time;
			const auto us = ticks / a_scene.ticksPerSecond * 1'000'000 + ticks % a_scene.ticksPerSecond * 1'000'000 / a_scene.ticksPerSecond;
			a_out.Number(us / 1000).Put(".").Number(us % 1000, 10, 3).Put(" ms before  ");
		}
		if (a_row.main) {
			a_out.Put("main");
		} else {
			a_out.Put("thread ").Number(a_row.thread);
		}
		const auto name = a_scene.nameOf ? a_scene.nameOf(a_row.probe) : std::string_view{};
		a_out.Put("  frame ").Number(a_row.frame).Put("  ").Name(name.empty() ? std::string_view{ "?" } : name);
		a_out.Put("  tag ").Hex(a_row.tag, 8).Put("  extra ").Number(a_row.extra);
		if (a_row.caller != 0) {
			a_out.Put("  from ");
			PutAddress(a_out, a_row.caller, a_scene);
		}
		a_out.Line();
	}

	inline void PutCalls(Writer& a_out, const Calls& a_calls, const Scene& a_scene) noexcept
	{
		if (a_calls.lastCount == 0) {
			a_out.Put("No recorded calls before it: the ring has none (only ordered probes' calls are kept there)").Line();
		} else {
			a_out.Put("The last ").Number(a_calls.lastCount).Put(" recorded calls before it, oldest first:").Line();
			for (auto i = a_calls.lastCount; i-- > 0;) {
				PutCall(a_out, a_calls.last[i], a_scene);
			}
			if (a_calls.ownCount == 0) {
				a_out.Put("None of the ring's last ").Number(MOST_LOOKED).Put(" rows is from the thread that faulted").Line();
			} else {
				a_out.Put("The last ").Number(a_calls.ownCount).Put(" on the thread that faulted, oldest first:").Line();
				for (auto i = a_calls.ownCount; i-- > 0;) {
					PutCall(a_out, a_calls.own[i], a_scene);
				}
			}
		}
		if (a_calls.skipped != 0) {
			a_out.Number(a_calls.skipped).Put(" rows left out: being written as they were read, or lost").Line();
		}
	}

	// --- the stack ---

	inline constexpr std::size_t CALL_BYTES = 7;  // the longest call instruction without its prefixes

	// Whether the code that ends with a_before's last byte is a call: a return address has one right before it. E8 rel32,
	// or FF /2 with its addressing bytes at every length it can have.
	constexpr bool EndsWithCall(std::span<const std::uint8_t, CALL_BYTES> a_before) noexcept
	{
		if (a_before[CALL_BYTES - 5] == 0xE8) {
			return true;
		}
		for (std::size_t size = 2; size <= CALL_BYTES; ++size) {
			const auto at = CALL_BYTES - size;
			if (a_before[at] != 0xFF || ((a_before[at + 1] >> 3) & 7) != 2) {
				continue;
			}
			const auto  mod = a_before[at + 1] >> 6;
			const auto  rm = a_before[at + 1] & 7;
			std::size_t length = 2;
			if (mod != 3 && rm == 4) {
				++length;  // a SIB byte, whose base 5 with mod 0 is a disp32
				if (mod == 0 && size > 2 && (a_before[at + 2] & 7) == 5) {
					length += 4;
				}
			} else if (mod == 0 && rm == 5) {
				length += 4;  // rip-relative
			}
			length += mod == 1 ? 1 : mod == 2 ? 4 : 0;
			if (length == size) {
				return true;
			}
		}
		return false;
	}

	// Kept by the handler, as Calls is.
	struct Stack
	{
		std::array<std::uint64_t, PAGE / sizeof(std::uint64_t)> page{};
		std::array<std::uint64_t, MOST_ADDRESSES>               found{};
		std::size_t                                             count = 0;
		std::size_t                                             looked = 0;  // bytes of the stack read
	};

	// The return addresses between a_from (the thread's stack pointer) and a_end, newest first: values in a module or a
	// stub, in memory that can run, with a call right before them.
	//
	// A scan rather than an unwind: RtlVirtualUnwind needs RtlLookupFunctionEntry, which takes the loader's function table
	// locks (the faulting thread may hold them) and faults on a damaged stack, the very case of many crashes. A scan reads
	// what is there, and can't tell a live frame from what a call that has returned left behind: the text says so.
	//
	// a_read(address, bytes) copies memory, false when any of it can't be read; a_runs(address) says whether it can run.
	template <class Read, class Runs>
	void Scan(std::uint64_t a_from, std::uint64_t a_end, const Scene& a_scene, Read&& a_read, Runs&& a_runs, Stack& a_out) noexcept
	{
		a_out.count = a_out.looked = 0;
		auto at = (a_from + 7) & ~std::uint64_t{ 7 };
		if (at < a_from || a_end <= at) {
			return;
		}
		const auto end = a_end - at > STACK_BYTES ? at + STACK_BYTES : a_end;
		while (at + sizeof(std::uint64_t) <= end) {
			const auto next = (std::min)(end, (at | (PAGE - 1)) + 1);
			const auto words = std::span{ a_out.page }.first(static_cast<std::size_t>(next - at) / sizeof(std::uint64_t));
			if (words.empty() || !a_read(at, std::as_writable_bytes(words))) {
				return;
			}
			a_out.looked += words.size_bytes();
			for (const auto word : words) {
				if (word < 0x10000 || (!a_scene.InStubs(word) && !(a_scene.modules && a_scene.modules->Find(word)))) {
					continue;
				}
				std::array<std::uint8_t, CALL_BYTES> before{};
				if (!a_read(word - CALL_BYTES, std::as_writable_bytes(std::span{ before })) || !EndsWithCall(before) || !a_runs(word)) {
					continue;
				}
				a_out.found[a_out.count++] = word;
				if (a_out.count == a_out.found.size()) {
					return;
				}
			}
			at = next;
		}
	}

	inline void PutStack(Writer& a_out, const Stack& a_stack, const Scene& a_scene) noexcept
	{
		if (a_stack.looked == 0) {
			a_out.Put("The faulting thread's stack can't be read").Line();
			return;
		}
		if (a_stack.count == 0) {
			a_out.Put("No code addresses on the faulting thread's stack (").Number(a_stack.looked).Put(" bytes looked through)").Line();
			return;
		}
		a_out.Put("Code addresses on the faulting thread's stack, newest first (a scan, not a call stack: some may be left from calls that had returned):").Line();
		for (std::size_t i = 0; i < a_stack.count; ++i) {
			a_out.Put("  ");
			PutAddress(a_out, a_stack.found[i], a_scene);
			a_out.Line();
		}
	}
}
