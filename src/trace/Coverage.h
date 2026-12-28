#pragma once

#include "trace/Decode.h"
#include "trace/Piece.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Every function of the game that ran in a stretch of play (docs/ENGINE-TRACE.md, "Every function that ran"). A probe
// sees each call of a few functions; this sees the first call of every one. The first byte of each function becomes an
// int3 (a mark). The first call of it faults into a handler of ours (Marks.h), which puts the byte back, notes the
// function and lets the call go on from the same address, so a function costs one exception and then nothing.
//
// This header is the bookkeeping: which functions, their bytes, who ran when. It is game-free and knows no Windows, so
// the unit tests run it on Linux too, on plain memory. Marks.h has the exceptions, the pages and the stopped threads.
namespace Trace::Coverage
{
	inline constexpr std::uint8_t INT3 = 0xCC;

	// A function not marked, and why.
	struct LeftOut
	{
		enum class Why : std::uint8_t
		{
			kHandler,  // an exception handler of the exe's (below)
			kNotCode,  // not in memory that can be run
		};
		std::uint32_t rva = 0;
		Why           why = Why::kHandler;
	};

	struct Choice
	{
		std::vector<std::uint32_t> starts;  // sorted, each once
		std::vector<LeftOut>       out;
	};

	// The exe's own exception handlers: what its functions' unwind data names (__C_specific_handler's kind, the C++ frame
	// handler, the stack cookie's checks), sorted.
	inline std::vector<std::uint32_t> Handlers(const Decode::Image& a_image)
	{
		constexpr std::uint8_t     EXCEPTION_OR_UNWIND = 0x1 | 0x2;  // UNW_FLAG_EHANDLER, UNW_FLAG_UHANDLER
		std::vector<std::uint32_t> out;
		for (const auto& f : a_image.functions) {
			if (f.end <= f.begin || (f.unwind & 1) != 0) {
				continue;  // padding, or it points at another entry, which has the unwind data
			}
			const auto header = a_image.Bytes(f.unwind, 4);
			if (header.empty() || ((header[0] >> 3) & EXCEPTION_OR_UNWIND) == 0) {
				continue;
			}
			// After the unwind codes, two bytes each, their count rounded up to even: the handler's RVA.
			const auto at = f.unwind + 4 + 2 * ((std::uint32_t{ header[2] } + 1) & ~1u);
			if (const auto bytes = a_image.Bytes(at, 4); !bytes.empty()) {
				std::uint32_t handler = 0;
				std::memcpy(&handler, bytes.data(), sizeof(handler));
				if (out.empty() || out.back() != handler) {  // the same few over and over
					out.push_back(handler);
				}
			}
		}
		std::ranges::sort(out);
		out.erase(std::ranges::unique(out).begin(), out.end());
		return out;
	}

	// Which functions to mark: each start in .pdata that isn't a chained part. a_code says whether an RVA can be run.
	//
	// A start another DLL's hook or a probe of ours sits on is marked like any other. The mark only takes the first byte
	// of their jump for a while and gives the same byte back: the hook runs from the first call on, and nothing jumps to a
	// function's start from the inside of a hook.
	//
	// Left out are the exe's exception handlers. Windows runs them while it looks for who takes an exception, on a thread
	// that may have little stack left (after an overflow), where one exception more would end the game before a crash
	// logger wrote anything. Nothing else has to be: our handler and the probes' stubs run only this DLL's code and
	// Windows', never the game's.
	inline Choice Choose(const Decode::Image& a_image, const std::function<bool(std::uint32_t)>& a_code)
	{
		std::vector<Decode::Part> own;
		auto                      parts = a_image.parts;
		if (!a_image.partsKnown) {
			own = Decode::ChainedParts(a_image);
			parts = own;
		}
		std::vector<std::uint32_t> partStarts;
		partStarts.reserve(parts.size());
		for (const auto& p : parts) {
			partStarts.push_back(p.range.begin);
		}
		std::ranges::sort(partStarts);

		Choice out;
		out.starts.reserve(a_image.functions.size());
		for (const auto& f : a_image.functions) {
			if (f.end > f.begin && !std::ranges::binary_search(partStarts, f.begin)) {
				out.starts.push_back(f.begin);
			}
		}
		std::ranges::sort(out.starts);
		out.starts.erase(std::ranges::unique(out.starts).begin(), out.starts.end());

		const auto handlers = Handlers(a_image);
		std::erase_if(out.starts, [&](std::uint32_t a_rva) {
			if (std::ranges::binary_search(handlers, a_rva)) {
				out.out.push_back({ a_rva, LeftOut::Why::kHandler });
				return true;
			}
			if (a_image.Bytes(a_rva, 1).empty() || !a_code(a_rva)) {
				out.out.push_back({ a_rva, LeftOut::Why::kNotCode });
				return true;
			}
			return false;
		});
		return out;
	}

	// The first call of a function, as its thread came to it.
	struct Note
	{
		std::uint32_t site = 0;  // the function: its place in the book's starts
		std::uint32_t thread = 0;
		std::uint32_t frame = 0;
		bool          main = false;
		std::uint64_t time = 0;    // the performance counter
		std::uint64_t caller = 0;  // the return address
	};

	// The marks and the notes. Everything is allocated when it is made. Hit is for the exception handler: any thread, any
	// number at once, no lock, no allocation. Put and TakeOut are for one thread while nobody else runs the marked code or
	// is inside Hit (Marks.h stops the other threads). The rest is the main thread's.
	class Book
	{
	public:
		static constexpr std::uint32_t NONE = 0xFFFFFFFF;

		Book(std::uint8_t* a_image, std::vector<std::uint32_t> a_starts) :
			image(a_image), starts(std::move(a_starts)), originals(starts.size()), states(starts.size()), background(starts.size()), notes(starts.size())
		{}

		// An int3 ran at a_at. True: it is one of ours, and the thread goes on from a_at. False: it is somebody else's. The
		// first thread there is noted; a_fill fills its Note but for the site.
		//
		// Two threads can fault at one mark. Whichever comes first claims it, and both put the byte back (the second may
		// get here before the first has written). One that comes later finds the byte back and only goes on: Windows had
		// already taken its exception when the byte changed. So a mark once ours is answered for good, after TakeOut too.
		template <class Fill>
		[[nodiscard]] bool Hit(std::uintptr_t a_at, Fill&& a_fill) noexcept
		{
			const auto i = Find(a_at);
			if (i == NONE) {
				return false;
			}
			inside.fetch_add(1);
			const bool ours = Answer(i, a_fill);
			inside.fetch_sub(1);
			return ours;
		}

		struct Marked
		{
			std::size_t in = 0;
			std::size_t foreign = 0;  // an int3 there already, not ours (a debugger's, say): left alone, and not watched
		};

		// Marks put in. a_again false: on every function, the notes forgotten. a_again true: on every function but those
		// that ran as background, the action's notes forgotten, and a new action begins.
		Marked Put(bool a_again) noexcept
		{
			std::ranges::fill(background, std::uint8_t{ 0 });
			if (a_again) {
				const auto keep = (std::min)(actionFrom.load(), next.load());
				for (std::uint32_t n = 0; n < keep; ++n) {
					background[notes[n].site] = 1;
				}
				next.store(keep);
				actionFrom.store(keep);
			} else {
				next.store(0);
				actionFrom.store(NONE);
			}
			Marked out;
			for (std::uint32_t i = 0; i < starts.size(); ++i) {
				if (background[i] != 0) {
					continue;
				}
				auto       byte = Byte(i);
				const auto now = byte.load(std::memory_order_relaxed);
				if (now == INT3) {
					if (states[i].load(std::memory_order_relaxed) == State::kIn) {
						++out.in;  // still in from before
					} else {
						states[i].store(State::kNever, std::memory_order_relaxed);
						++out.foreign;
					}
					continue;
				}
				originals[i] = now;  // read each time: another DLL may have hooked it since
				states[i].store(State::kIn, std::memory_order_release);
				byte.store(INT3, std::memory_order_release);
				++out.in;
			}
			return out;
		}

		// Every mark still in taken out. A start that no longer holds our int3 was written over by another DLL while the
		// mark was in: its bytes are left as they are, and Lost has it.
		void TakeOut() noexcept
		{
			for (std::uint32_t i = 0; i < starts.size(); ++i) {
				const auto state = states[i].load(std::memory_order_relaxed);
				if (state == State::kRan) {
					states[i].store(State::kOut, std::memory_order_relaxed);
				} else if (state == State::kIn) {
					auto       byte = Byte(i);
					const bool ours = byte.load(std::memory_order_relaxed) == INT3;
					if (ours) {
						byte.store(originals[i], std::memory_order_release);
					}
					states[i].store(ours ? State::kOut : State::kLost, std::memory_order_release);
				}
			}
		}

		// What has run up to now is the background; what runs from now on is the action.
		void Action() noexcept { actionFrom.store(next.load()); }

		[[nodiscard]] bool HasAction() const noexcept { return actionFrom.load() != NONE; }

		// The notes so far, in order, and how many of them, from the first, are background. Whole only when no thread is
		// inside Hit: after TakeOut.
		[[nodiscard]] std::span<const Note> Notes() const noexcept { return { notes.data(), next.load() }; }
		[[nodiscard]] std::size_t           Background() const noexcept { return (std::min)(actionFrom.load(), next.load()); }

		// Threads inside Hit. Put and TakeOut wait for none: a note half written would be read, or written over.
		[[nodiscard]] std::uint32_t Inside() const noexcept { return inside.load(); }

		[[nodiscard]] std::size_t    Size() const noexcept { return starts.size(); }
		[[nodiscard]] std::uint32_t  Start(std::uint32_t a_site) const noexcept { return starts[a_site]; }
		[[nodiscard]] std::uint8_t*  At(std::uint32_t a_site) const noexcept { return image + starts[a_site]; }
		[[nodiscard]] bool           Owns(std::uintptr_t a_at) const noexcept { return Find(a_at) != NONE; }

		[[nodiscard]] std::vector<std::uint32_t> Lost() const { return Those(State::kLost); }    // RVAs
		[[nodiscard]] std::vector<std::uint32_t> Foreign() const { return Those(State::kNever); }  // after a Put

		[[nodiscard]] std::size_t StillIn() const noexcept
		{
			return static_cast<std::size_t>(std::ranges::count_if(states, [](const auto& a_state) { return a_state.load(std::memory_order_relaxed) == State::kIn; }));
		}

	private:
		enum class State : std::uint8_t
		{
			kNever,  // not marked by us: an int3 here is somebody else's
			kIn,
			kRan,   // hit, and its byte put back by whoever came
			kOut,   // taken out unhit, or everything was taken out after it ran
			kLost,  // written over by another DLL while it was in
		};

		// A byte of code other threads are running: one byte is written and fetched whole, so they see the int3 or the
		// function's own byte and nothing between.
		[[nodiscard]] std::atomic_ref<std::uint8_t> Byte(std::uint32_t a_site) const noexcept { return std::atomic_ref<std::uint8_t>{ image[starts[a_site]] }; }

		[[nodiscard]] std::uint32_t Find(std::uintptr_t a_at) const noexcept
		{
			const auto base = reinterpret_cast<std::uintptr_t>(image);
			if (a_at < base || a_at - base >= NONE) {
				return NONE;
			}
			const auto rva = static_cast<std::uint32_t>(a_at - base);
			const auto at = std::lower_bound(starts.begin(), starts.end(), rva);
			return at != starts.end() && *at == rva ? static_cast<std::uint32_t>(at - starts.begin()) : NONE;
		}

		template <class Fill>
		bool Answer(std::uint32_t a_site, Fill& a_fill) noexcept
		{
			auto state = states[a_site].load(std::memory_order_acquire);
			if (state == State::kNever) {
				return false;
			}
			if (state == State::kIn && states[a_site].compare_exchange_strong(state, State::kRan, std::memory_order_acq_rel)) {
				// One note a function between two Puts, so there is always room.
				auto& note = notes[next.fetch_add(1)];
				note.site = a_site;
				a_fill(note);
			}
			// Written only over our own int3, so a hook another DLL has put here since stays. Looked at first: the write
			// needs a writable page even when it changes nothing, and after TakeOut the page no longer is.
			auto byte = Byte(a_site);
			auto now = byte.load(std::memory_order_acquire);
			if (now == INT3) {
				if (state == State::kOut || state == State::kLost) {
					return false;  // ours are all out: this one is somebody else's
				}
				byte.compare_exchange_strong(now, originals[a_site], std::memory_order_acq_rel);
			}
			return true;
		}

		[[nodiscard]] std::vector<std::uint32_t> Those(State a_state) const
		{
			std::vector<std::uint32_t> out;
			for (std::size_t i = 0; i < starts.size(); ++i) {
				if (states[i].load(std::memory_order_relaxed) == a_state) {
					out.push_back(starts[i]);
				}
			}
			return out;
		}

		std::uint8_t*                   image;
		std::vector<std::uint32_t>      starts;
		std::vector<std::uint8_t>       originals;
		std::vector<std::atomic<State>> states;
		std::vector<std::uint8_t>       background;  // Put's own
		std::vector<Note>               notes;
		std::atomic<std::uint32_t>      next{ 0 };
		std::atomic<std::uint32_t>      actionFrom{ NONE };
		std::atomic<std::uint32_t>      inside{ 0 };
	};

	// The file's columns. New ones go at the end.
	inline constexpr std::string_view CSV_HEADER = "order,us,frame,thread,main,id,rva,name,caller,phase";

	// What a function is called: its Address Library ID and its name, either of them missing when there is none.
	struct Called
	{
		std::optional<std::uint32_t> id;
		std::string                  name;
	};

	// One value of a line, in quotes when it holds a comma (a DLL's file name can).
	inline std::string Field(std::string_view a_text)
	{
		return a_text.find(',') == std::string_view::npos ? std::string{ a_text } : std::format("\"{}\"", a_text);
	}

	// The file: a line for each function that ran, in the order of their first calls. The action's alone, or with a_all the
	// background's too. a_start is the counter as the marks went in, which `us` counts from.
	inline std::vector<std::string> Lines(const Book& a_book, bool a_all, std::uint64_t a_start, double a_ticksPerMicrosecond,
		const std::function<Called(std::uint32_t)>& a_called, const std::function<std::string(std::uint64_t)>& a_describe)
	{
		const auto notes = a_book.Notes();
		const auto background = a_book.Background();
		std::vector<std::string> out;
		out.reserve(notes.size() + 1);
		out.emplace_back(CSV_HEADER);
		for (std::size_t n = a_all ? 0 : background; n < notes.size(); ++n) {
			const auto& note = notes[n];
			const auto  rva = a_book.Start(note.site);
			const auto  called = a_called(rva);
			const auto  us = note.time > a_start ? static_cast<std::uint64_t>(static_cast<double>(note.time - a_start) / a_ticksPerMicrosecond) : 0;
			out.push_back(std::format("{},{},{},{},{},{},+{:X},{},{},{}", n + 1, us, note.frame, note.thread, note.main ? 1 : 0, called.id ? std::to_string(*called.id) : std::string{}, rva,
				Field(called.name), Field(a_describe(note.caller)), n < background ? "background" : "action"));
		}
		return out;
	}

	enum class Verb : std::uint8_t
	{
		kStatus,
		kStart,
		kAction,
		kAgain,
		kStop,
		kStopAll,
	};

	// The words after `ran`, or nothing for words it doesn't know.
	inline std::optional<Verb> ParseVerb(std::span<const Word> a_words)
	{
		if (a_words.size() <= 1) {
			return Verb::kStatus;
		}
		const auto verb = a_words[1].text;
		if (a_words.size() == 3) {
			return verb == "stop" && a_words[2].text == "all" ? std::optional{ Verb::kStopAll } : std::nullopt;
		}
		if (a_words.size() == 2) {
			if (verb == "start") {
				return Verb::kStart;
			}
			if (verb == "action") {
				return Verb::kAction;
			}
			if (verb == "again") {
				return Verb::kAgain;
			}
			if (verb == "stop") {
				return Verb::kStop;
			}
		}
		return std::nullopt;
	}

	// `enginetrace ran ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);

	// Whether marks are in the game's code now. Nothing may patch it or compare it then: a patch would keep an int3 as the
	// function's own byte. Any thread.
	[[nodiscard]] bool MarksIn() noexcept;
}
