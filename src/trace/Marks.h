#pragma once

#include "trace/Coverage.h"

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <Windows.h>
#include <winternl.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <vector>

// The Windows half of the coverage marks (Coverage.h): the pages, the stopped threads and the exception handler. It knows
// the game by its Book alone, so the unit tests run real marks on functions written as bytes (tests/CoverageTests.cpp).
// Only Coverage.cpp and that test include it.
namespace Trace::Coverage
{
	// One set of marks. Never destroyed while the process runs: a thread may come to the handler with a mark's exception
	// long after the marks are out, so the handler and the book stay for good.
	//
	// The instruction cache: x64 keeps it in step with memory by itself, and one byte is fetched whole, so another processor runs
	// the int3 or the function's own byte. A thread that ran the int3 passes through the kernel twice on its way back,
	// which also throws away whatever it had decoded ahead. So the handler flushes nothing. Put and TakeOut flush once for
	// all, as Windows asks of anyone who writes code.
	class Marks
	{
	public:
		Marks(Book& a_book, std::uint32_t a_mainThread, const volatile std::uint32_t* a_frame) :
			book(a_book), mainThread(a_mainThread), frame(a_frame), buffer(std::size_t{ 4 } << 20)
		{
			ids.reserve(MAX_THREADS);
			again.reserve(MAX_THREADS);
			held.reserve(MAX_THREADS);
			stopped.reserve(MAX_THREADS);
		}

		Marks(const Marks&) = delete;
		Marks& operator=(const Marks&) = delete;

		// Whether the memory at a_at can be run.
		static bool Executable(std::uintptr_t a_at)
		{
			MEMORY_BASIC_INFORMATION region{};
			return VirtualQuery(reinterpret_cast<const void*>(a_at), &region, sizeof(region)) == sizeof(region) && Runs(region);
		}

		// Marks in (Book::Put), all or none: empty, or why not.
		std::string Put(bool a_again)
		{
			if (book.Size() == 0) {
				return "no function to mark";
			}
			if (IsDebuggerPresent()) {
				return "a debugger is attached, and it would stop at every mark";
			}
			if (const auto why = Open(); !why.empty()) {
				return why;
			}
			// First in line each time, before any handler put in since. The old place is given up only after, so a late
			// exception always finds one. A crash logger or a debugger that gets in front after this sees every mark
			// before us and may take the first for a crash.
			watching.store(this, std::memory_order_release);
			const auto added = AddVectoredExceptionHandler(1, OnException);
			if (!added) {
				Close();
				return "AddVectoredExceptionHandler failed";
			}
			if (handler) {
				RemoveVectoredExceptionHandler(handler);
			}
			handler = added;

			const auto result = Try([&] {
				marked = book.Put(a_again);
				LARGE_INTEGER now{};
				QueryPerformanceCounter(&now);
				putAt = static_cast<std::uint64_t>(now.QuadPart);
			});
			if (result == Result::kDone) {
				in.store(true);
			} else {
				Close();
			}
			return Why(result);
		}

		// Every mark out: empty, or why not (they are all still in then, and harmless).
		std::string TakeOut()
		{
			if (!in.load()) {
				return {};
			}
			const auto result = Try([&] { book.TakeOut(); });
			if (result == Result::kDone) {
				in.store(false);
				Close();
			}
			return Why(result);
		}

		// As the process ends, when Windows has ended every other thread already: the bytes put back, nothing else. What
		// still runs of the game after this runs as it would without us.
		void TakeOutAtExit() noexcept
		{
			if (in.exchange(false)) {
				book.TakeOut();
			}
		}

		[[nodiscard]] bool         In() const noexcept { return in.load(); }
		[[nodiscard]] Book::Marked LastPut() const noexcept { return marked; }
		[[nodiscard]] std::uint64_t PutAt() const noexcept { return putAt; }  // the clock as the last Put's marks were in, nobody running yet
		[[nodiscard]] double       StoppedMs() const noexcept { return stoppedMs; }  // how long the threads stood at the last Put or TakeOut

	private:
		static constexpr std::size_t MAX_THREADS = 4096;
		static constexpr int         TRIES = 50;

		enum class Result
		{
			kDone,
			kBusy,    // a thread that couldn't be stopped, a new one, or one inside our handler: try again
			kFailed,  // the threads couldn't be listed, or a page couldn't be made writable
		};

		struct Pages
		{
			std::uintptr_t base = 0;
			std::size_t    size = 0;
			DWORD          was = 0;
		};

		static bool Runs(const MEMORY_BASIC_INFORMATION& a_region)
		{
			return a_region.State == MEM_COMMIT && (a_region.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0 &&
			       (a_region.Protect & PAGE_GUARD) == 0;
		}

		static std::string Why(Result a_result)
		{
			switch (a_result) {
			case Result::kDone:
				return {};
			case Result::kBusy:
				return std::format("a thread of the game could not be stopped, or kept starting, through {} tries: try again", TRIES);
			default:
				return "the game's code could not be made writable, or its threads could not be listed";
			}
		}

		// First in line, on the thread that called the function, on its stack. Windows has put about 1.5 to 3 KB there by
		// itself (the thread's registers), and this adds little: no buffer, no call but the clock and the thread's number,
		// which are Windows' own. It takes no lock, allocates nothing and runs none of the game's code, which could be
		// marked too or be what the thread was in the middle of.
		static LONG CALLBACK OnException(EXCEPTION_POINTERS* a_info) noexcept
		{
			const auto  self = watching.load(std::memory_order_acquire);
			const auto& record = *a_info->ExceptionRecord;
			if (!self) {
				return EXCEPTION_CONTINUE_SEARCH;
			}
			if (record.ExceptionCode == EXCEPTION_BREAKPOINT) {
				auto&      context = *a_info->ContextRecord;
				const auto at = reinterpret_cast<std::uintptr_t>(record.ExceptionAddress);
				const bool ours = self->book.Hit(at, [&](Note& a_note) {
					LARGE_INTEGER now{};
					QueryPerformanceCounter(&now);
					a_note.time = static_cast<std::uint64_t>(now.QuadPart);
					a_note.thread = GetCurrentThreadId();
					a_note.main = a_note.thread == self->mainThread;
					a_note.frame = self->frame ? *self->frame : 0;
					// Before a function's first instruction the return address is on top of the stack.
					a_note.caller = *reinterpret_cast<const std::uint64_t*>(context.Rsp);
				});
				if (!ours) {
					return EXCEPTION_CONTINUE_SEARCH;  // the next handler's, the plugin's crash line among them
				}
				context.Rip = at;  // where Windows has it already
				return EXCEPTION_CONTINUE_EXECUTION;
			}
			// Our own write of the byte, on a page that isn't writable any more: another DLL patched something on it and put
			// back the protection it had seen before we came, or the marks went out in the middle of it. Made writable
			// again, and the write runs once more.
			if (record.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record.NumberParameters >= 2 && record.ExceptionInformation[0] == 1 && self->book.Inside() != 0 &&
				self->book.Owns(record.ExceptionInformation[1])) {
				DWORD was = 0;
				if (VirtualProtect(reinterpret_cast<void*>(record.ExceptionInformation[1]), 1, PAGE_EXECUTE_READWRITE, &was)) {
					return EXCEPTION_CONTINUE_EXECUTION;
				}
			}
			return EXCEPTION_CONTINUE_SEARCH;
		}

		// The code from the first function to the last made writable, once, and what it was before kept for Close. A write
		// to a page of the exe also makes Windows copy it, some microseconds each over ten thousand pages, so each page is
		// written to here (with what it holds), before any thread is stopped.
		std::string Open()
		{
			if (!pages.empty()) {
				return {};
			}
			auto       at = reinterpret_cast<std::uintptr_t>(book.At(0));
			const auto last = reinterpret_cast<std::uintptr_t>(book.At(static_cast<std::uint32_t>(book.Size() - 1)));
			while (at <= last) {
				MEMORY_BASIC_INFORMATION region{};
				if (VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region)) != sizeof(region)) {
					break;
				}
				const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
				if (Runs(region)) {
					pages.push_back({ base, region.RegionSize, region.Protect });
				}
				at = base + region.RegionSize;
			}
			if (!Writable()) {
				Close();
				return Why(Result::kFailed);
			}
			constexpr std::uintptr_t PAGE = 4096;
			std::uintptr_t           page = 0;
			for (std::uint32_t i = 0; i < book.Size(); ++i) {
				const auto byte = book.At(i);
				if (const auto its = reinterpret_cast<std::uintptr_t>(byte) / PAGE; its != page) {
					page = its;
					std::atomic_ref<std::uint8_t>{ *byte }.fetch_or(0);  // whole, whoever else writes there
				}
			}
			return {};
		}

		// Only system calls, so it can run while threads are stopped.
		bool Writable() noexcept
		{
			for (const auto& p : pages) {
				DWORD was = 0;
				if (!VirtualProtect(reinterpret_cast<void*>(p.base), p.size, PAGE_EXECUTE_READWRITE, &was)) {
					return false;
				}
			}
			return !pages.empty();
		}

		// The protections as they were, once no mark is in.
		void Close()
		{
			if (in.load()) {
				return;
			}
			for (const auto& p : pages) {
				DWORD was = 0;
				VirtualProtect(reinterpret_cast<void*>(p.base), p.size, p.was, &was);
			}
			pages.clear();
		}

		// a_do with every other thread stopped and none of them inside the handler. Tried again while one is.
		template <class Do>
		Result Try(Do&& a_do)
		{
			auto result = Result::kBusy;
			for (int i = 0; i < TRIES && result == Result::kBusy; ++i) {
				if (i != 0) {
					Sleep(1);
				}
				result = Once(a_do);
			}
			return result;
		}

		// As Trace.cpp's Apply stops them: listed by the kernel into memory of our own, stopped, listed again for a new one.
		// Where a stopped thread stands doesn't matter, unlike there. Only a function's first byte changes, so a thread
		// is before the function, exactly at it (it then runs the byte it finds) or past the byte. Between the first
		// thread stopped and the last let go there are system calls and plain memory only: a stopped thread may hold the
		// heap's lock, or the one Windows takes to call exception handlers, so nothing here may allocate or fault.
		template <class Do>
		Result Once(Do& a_do)
		{
			if (!List(ids)) {
				return Result::kFailed;
			}
			held.clear();
			stopped.clear();
			LARGE_INTEGER from{}, to{}, perSecond{};
			QueryPerformanceFrequency(&perSecond);
			QueryPerformanceCounter(&from);

			const auto self = GetCurrentThreadId();
			auto       result = Result::kDone;
			for (const auto id : ids) {
				if (id == self) {
					continue;
				}
				const auto thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, id);
				if (!thread) {
					continue;  // ended since the list: the second list says if it is still there
				}
				if (SuspendThread(thread) == static_cast<DWORD>(-1)) {
					CloseHandle(thread);
					continue;  // likewise
				}
				stopped.push_back(thread);
				held.push_back(id);
				CONTEXT context{};
				context.ContextFlags = CONTEXT_CONTROL;
				if (!GetThreadContext(thread, &context)) {  // returns once the thread has really stopped
					result = Result::kBusy;
					break;
				}
			}
			if (result == Result::kDone) {
				if (book.Inside() != 0 || !List(again) ||
					std::ranges::any_of(again, [&](DWORD a_id) { return a_id != self && std::ranges::find(held, a_id) == held.end(); })) {
					result = Result::kBusy;
				} else if (!Writable()) {  // again, now that nobody can put a protection back
					result = Result::kFailed;
				} else {
					a_do();
					for (const auto& p : pages) {
						FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(p.base), p.size);
					}
				}
			}
			for (const auto thread : stopped) {
				ResumeThread(thread);
				CloseHandle(thread);
			}
			QueryPerformanceCounter(&to);
			stoppedMs = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) / static_cast<double>(perSecond.QuadPart);
			return result;
		}

		// This process's threads (NtQuerySystemInformation): no allocation, no lock. False if they don't fit.
		bool List(std::vector<DWORD>& a_ids)
		{
			using QuerySystem = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
			constexpr ULONG SYSTEM_PROCESS_INFORMATION_CLASS = 5;
			static_assert(sizeof(SYSTEM_PROCESS_INFORMATION) == 0x100 && sizeof(SYSTEM_THREAD_INFORMATION) == 0x50);
			// Found at the first List, before any thread is stopped.
			static const auto query = reinterpret_cast<QuerySystem>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation")));

			a_ids.clear();
			ULONG needed = 0;
			if (!query || query(SYSTEM_PROCESS_INFORMATION_CLASS, buffer.data(), static_cast<ULONG>(buffer.size()), &needed) < 0) {
				return false;
			}
			const auto  process = GetCurrentProcessId();
			std::size_t offset = 0;
			for (;;) {
				const auto p = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(buffer.data() + offset);
				if (static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(p->UniqueProcessId)) == process) {
					const auto threads = reinterpret_cast<const SYSTEM_THREAD_INFORMATION*>(p + 1);
					for (ULONG t = 0; t < p->NumberOfThreads; ++t) {
						if (a_ids.size() == a_ids.capacity()) {
							return false;
						}
						a_ids.push_back(static_cast<DWORD>(reinterpret_cast<std::uintptr_t>(threads[t].ClientId.UniqueThread)));
					}
					return true;
				}
				if (p->NextEntryOffset == 0) {
					return false;
				}
				offset += p->NextEntryOffset;
			}
		}

		static inline std::atomic<Marks*> watching{ nullptr };  // whose marks the handler answers for
		static inline void*               handler = nullptr;

		Book&                         book;
		std::uint32_t                 mainThread;
		const volatile std::uint32_t* frame;
		std::vector<std::byte>        buffer;  // every process's threads: a few hundred KB
		std::vector<DWORD>            ids, again, held;
		std::vector<HANDLE>           stopped;
		std::vector<Pages>            pages;  // writable now, and what they were
		std::atomic<bool>             in{ false };
		Book::Marked                  marked;
		std::uint64_t                 putAt = 0;
		double                        stoppedMs = 0;
	};
}
