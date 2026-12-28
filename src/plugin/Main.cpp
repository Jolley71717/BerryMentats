#include "plugin/Console.h"
#include "plugin/Game.h"
#include "plugin/Text.h"
#include "trace/CrashTail.h"
#include "trace/Game.h"
#include "trace/Trace.h"

#include <spdlog/spdlog.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>

// This DLL, as the linker has it: its module handle is its address.
extern "C" IMAGE_DOS_HEADER __ImageBase;

// The plugin around the trace core (src/trace): its host (stub memory, its own log, its rows file), its ini, its console
// command (Console.cpp) and a call on the main thread each frame. The same for every game: what differs is Game.h's.
// The load entry point and the script extender's messages are each game's src/<game>/Plugin.cpp.
namespace Plugin
{
	namespace
	{
		// a_size bytes of our own, executable, within a jump's reach (1.5 GB either way) of the game's code: the probes'
		// stubs (256 KB). Not the script extender's trampoline, which is small and shared.
		std::uintptr_t AllocateNear(std::uintptr_t a_image, std::size_t a_size)
		{
			SYSTEM_INFO info{};
			GetSystemInfo(&info);
			const std::uintptr_t     grain = info.dwAllocationGranularity;
			constexpr std::uintptr_t REACH = 0x60000000;
			const auto               up = [&](std::uintptr_t a_at) { return (a_at + grain - 1) / grain * grain; };
			std::uintptr_t           at = a_image > REACH ? up(a_image - REACH) : grain;
			const std::uintptr_t     end = a_image + REACH;
			while (at < end) {
				MEMORY_BASIC_INFORMATION region{};
				if (VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region)) != sizeof(region)) {
					return 0;
				}
				const auto base = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
				const auto next = base + region.RegionSize;
				if (region.State == MEM_FREE) {
					const auto start = up(base);
					if (start + a_size <= next) {
						if (const auto got = VirtualAlloc(reinterpret_cast<void*>(start), a_size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
							return reinterpret_cast<std::uintptr_t>(got);
						}
					}
				}
				at = next > at ? next : at + grain;
			}
			return 0;
		}

		HMODULE ThisModule() { return reinterpret_cast<HMODULE>(&__ImageBase); }

		class PluginHost final : public Trace::Host
		{
		public:
			std::uintptr_t StubMemory(std::size_t a_size) override { return AllocateNear(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)), a_size); }

			void Info(std::string_view a_line) override { Game::Info(a_line); }
			void Warn(std::string_view a_line) override { Game::Warn(a_line); }
			void Flush() override { spdlog::default_logger_raw()->flush(); }

			bool WriteRows(std::string_view a_name, std::span<const std::string> a_lines) override
			{
				const auto folder = Game::LogFolder();
				if (folder.empty()) {
					return false;
				}
				std::ofstream file{ folder / a_name, std::ios::trunc };
				for (const auto& line : a_lines) {
					file << line << '\n';
				}
				return static_cast<bool>(file);
			}

			std::optional<std::string> ReadRows(std::string_view a_name, std::size_t a_most) override
			{
				const auto folder = Game::LogFolder();
				if (folder.empty()) {
					return std::nullopt;
				}
				std::ifstream file{ folder / a_name, std::ios::binary | std::ios::ate };
				const auto    size = file ? static_cast<std::streamoff>(file.tellg()) : -1;
				if (size < 0 || static_cast<std::uint64_t>(size) > a_most) {
					return std::nullopt;
				}
				std::string text(static_cast<std::size_t>(size), '\0');
				file.seekg(0);
				if (!file.read(text.data(), size)) {
					return std::nullopt;
				}
				return text;
			}

			std::optional<std::string> ReadBeside(std::string_view a_name) override;
		};

		PluginHost                 host;
		DWORD                      mainThread = 0;
		std::string                pending;  // the ini's probes, put in at the first frame after the game's data is ready
		std::atomic<bool>          dataReady{ false };
		bool                       warnedThread = false;
		constexpr std::uint32_t    PLAYER = 0x14;  // the player character, the `players` filter's one actor here

		// The plugin's DLL's own path (Data\<F4SE or SKSE>\Plugins\<the plugin>.dll), or nothing.
		std::filesystem::path DllPath()
		{
			std::array<wchar_t, 32768> buffer{};
			const auto                 length = GetModuleFileNameW(ThisModule(), buffer.data(), static_cast<DWORD>(buffer.size()));
			if (length == 0 || length >= buffer.size()) {
				return {};
			}
			return std::filesystem::path{ std::wstring_view{ buffer.data(), length } };
		}

		std::optional<std::string> PluginHost::ReadBeside(std::string_view a_name)
		{
			const auto dll = DllPath();
			if (dll.empty()) {
				return std::nullopt;
			}
			std::ifstream file{ dll.parent_path() / a_name, std::ios::binary };
			if (!file) {
				return std::nullopt;
			}
			std::ostringstream text;
			text << file.rdbuf();
			return text.str();
		}

		// The plugin's ini: the DLL's own path with .ini for .dll (Data\<F4SE or SKSE>\Plugins\<the plugin>.ini), so it is named
		// as the DLL is. Its [Trace] sProbes (built-in probes' names, Address Library IDs, CommonLib's names: Picks.h),
		// or nothing.
		std::string ReadProbes()
		{
			auto path = DllPath();
			if (path.empty()) {
				return {};
			}
			path.replace_extension(L".ini");
			std::ifstream file{ path, std::ios::binary };
			if (!file) {
				Game::Info(std::format("EngineTrace: no {}: nothing is put in until the console command asks", path.filename().string()));
				return {};
			}
			std::ostringstream text;
			text << file.rdbuf();
			return Text::IniValue(text.str(), "Trace", "sProbes").value_or("");
		}

		// The call in the game's frame that goes through ours (Game::FRAME_CALL, each game's own and read in its code): the
		// game's first, then the frame's work here. Its bytes are checked before (E8 and that target), so a game or another
		// plugin that differs gets a line in the log, not a patch.
		namespace Frame
		{
			void (*original)() = nullptr;

			void Run()
			{
				if (GetCurrentThreadId() != mainThread) {
					if (!warnedThread) {
						warnedThread = true;
						Game::Warn(std::format("EngineTrace: the frame call came on thread {}, not the main thread {}: nothing done there", GetCurrentThreadId(), mainThread));
					}
					return;
				}
				if (!pending.empty() && dataReady.load()) {
					// Not at load: once every plugin has hooked what it hooks at load and the game's data is in. A probe's
					// place another plugin has patched by then is refused (its bytes checked first).
					Game::Info(std::format("EngineTrace: sProbes: {}", Trace::Command("on " + pending)));
					pending.clear();
				}
				Console::RunQueued();
				Trace::Tick();
			}

			void Hook()
			{
				original();
				Run();
			}

			std::string Install()
			{
				const auto& call = Game::FRAME_CALL;
				const auto  function = Trace::Game::BuiltInOffset(call.function);
				const auto  target = Trace::Game::BuiltInOffset(call.target);
				if (!function || !target) {
					return std::format("the Address Library has no ID {}", function ? call.target : call.function);
				}
				if (*function + call.offset != call.rva || *target != call.targetRva) {
					return std::format("the Address Library puts the frame's call at +{:X} and its target at +{:X}, not {}'s", *function + call.offset, *target, Trace::Game::VERSION);
				}
				const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
				const auto site = image + call.rva;
				const auto bytes = reinterpret_cast<const std::uint8_t*>(site);
				std::int32_t rel = 0;
				std::memcpy(&rel, bytes + 1, sizeof(rel));
				if (bytes[0] != 0xE8 || site + 5 + rel != image + call.targetRva) {
					return std::format("+{:X} is not {}'s call of +{:X} (another plugin's hook?)", call.rva, Trace::Game::VERSION, call.targetRva);
				}
				// Set before the call is written: nothing runs the hook without it, whichever way the write is ordered.
				original = reinterpret_cast<void (*)()>(image + call.targetRva);
				Game::WriteCall(site, &Hook);
				return {};
			}
		}

		// A line in the log when the game faults, so the last seconds before a crash are in it. The log's own lines are
		// flushed one by one (both CommonLibs' Init sets spdlog's flush_on to the log's level), but between the
		// 10-second lines, and with recording off, the plugin writes nothing: a crash left no line of ours near it. A
		// vectored exception handler put first in line sees a fault on the faulting thread before any frame handler, and
		// before any crash logger's vectored handler put in earlier (one put first in line later runs before it).
		// It writes one line straight to the log file through a handle of its own, opened at load, then what led up to the
		// fault to a file beside it: no spdlog (its lock may be held by the thread that faulted), no allocation,
		// no lock. A handler that terminates the game after it (a crash
		// logger) still finds the line written. It can't tell a crash from a fault someone will catch (the game's own
		// __try, the trace's form ID read), so it writes each faulting address once (FAULT_PLACES of them, then one line
		// a second at most) and says "first chance". A fast fail (__fastfail) ends the process without an exception
		// handler, and so without a line.
		namespace Faults
		{
			HANDLE                 file = INVALID_HANDLE_VALUE;  // the log, opened again to append to
			std::uintptr_t         gameBase = 0, gameEnd = 0, ownBase = 0, ownEnd = 0;
			std::atomic<DWORD>     writer{ 0 };  // the thread writing about its fault, 0 when none is
			constexpr std::size_t  FAULT_PLACES = 32;
			std::array<std::atomic<std::uint64_t>, FAULT_PLACES> places{};
			std::atomic<std::uint64_t>                           lastLate{ 0 };  // GetTickCount64 of the last line past them

			// What led up to a fault (CrashTail.h) goes to a file of its own beside the log, <plugin>-crash.txt: it is up to a
			// hundred lines, and a fault the game handles comes here as a crash does, so in the log it would bury the lines
			// around it. The first TAIL_PLACES faults keep theirs; past them each new one is written over the last, so
			// the file stays small and the crash itself, the last fault there is, is always in it. An earlier game's text is
			// left there until this one's first fault: a player who starts the game again before looking still has it.
			HANDLE                tailFile = INVALID_HANDLE_VALUE;
			std::array<char, 96>  tailName{};
			constexpr std::size_t TAIL_PLACES = 8;

			// The writing thread's alone (`writer`). Here, not on its stack, which may be nearly used up.
			std::size_t                                    tails = 0;
			LONGLONG                                       tailEnd = 0;  // where the next one goes
			Trace::CrashTail::Calls                        calls;
			Trace::CrashTail::Stack                        stack;
			std::array<char, Trace::CrashTail::TEXT_SIZE> text{};

			// The codes a crash ends with, not the ones the game and the runtime raise to be caught (a C++ throw, a
			// thread's name for a debugger). Not a stack overflow: this handler runs first, on the thread
			// that overflowed, with only the guard page's slack left, and a second overflow in here ends the process with no
			// handler after ours, so a crash logger would write nothing for it.
			bool Fatal(DWORD a_code)
			{
				switch (a_code) {
				case EXCEPTION_ACCESS_VIOLATION:
				case EXCEPTION_IN_PAGE_ERROR:
				case EXCEPTION_ILLEGAL_INSTRUCTION:
				case EXCEPTION_PRIV_INSTRUCTION:
				case EXCEPTION_NONCONTINUABLE_EXCEPTION:
				case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
				case EXCEPTION_INT_DIVIDE_BY_ZERO:
				case EXCEPTION_INT_OVERFLOW:
				case EXCEPTION_BREAKPOINT:  // an int3: code run into a function's padding
				case 0xC0000374:            // STATUS_HEAP_CORRUPTION
				case 0xC0000409:            // STATUS_STACK_BUFFER_OVERRUN
					return true;
				default:
					return false;
				}
			}

			// Whether a fault at a_at gets a line: the first time at each place, then one a second.
			bool Worth(std::uint64_t a_at)
			{
				for (auto& place : places) {
					auto seen = place.load(std::memory_order_relaxed);
					if (seen == a_at) {
						return false;
					}
					if (seen == 0 && (place.compare_exchange_strong(seen, a_at, std::memory_order_relaxed) || seen == a_at)) {
						return seen == 0;
					}
				}
				const auto now = GetTickCount64();
				auto       last = lastLate.load(std::memory_order_relaxed);
				return now - last >= 1000 && lastLate.compare_exchange_strong(last, now, std::memory_order_relaxed);
			}

			// Whether a_at has had its line already, read only: what a fault taken over and over costs.
			bool Seen(std::uint64_t a_at)
			{
				return std::ranges::any_of(places, [&](const auto& a_place) { return a_place.load(std::memory_order_relaxed) == a_at; });
			}

			// One thread writes at a time, and never again inside itself (a fault while writing comes back here). A second
			// thread that faults meanwhile waits for the first, not for long: it may be the crash.
			bool Claim()
			{
				const auto self = GetCurrentThreadId();
				for (int i = 0; i < 20; ++i) {
					DWORD now = 0;
					if (writer.compare_exchange_strong(now, self, std::memory_order_acquire)) {
						return true;
					}
					if (now == self) {
						return false;
					}
					Sleep(1);
				}
				return false;
			}

			// Memory that may be gone: the system copies it, so nothing faults.
			bool Read(std::uint64_t a_address, std::span<std::byte> a_out) noexcept
			{
				SIZE_T read = 0;
				return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a_address), a_out.data(), a_out.size(), &read) && read == a_out.size();
			}

			bool Runs(std::uint64_t a_address) noexcept
			{
				MEMORY_BASIC_INFORMATION region{};
				return VirtualQuery(reinterpret_cast<const void*>(a_address), &region, sizeof(region)) == sizeof(region) && region.State == MEM_COMMIT &&
				       (region.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
			}

			void WriteTail(std::string_view a_line, const CONTEXT* a_context, const Trace::CrashFacts& a_facts, std::uint64_t a_now) noexcept
			{
				namespace Tail = Trace::CrashTail;
				const Tail::Scene scene{ .thread = GetCurrentThreadId(), .now = a_now, .ticksPerSecond = a_facts.ticksPerSecond, .modules = a_facts.modules,
					.stubs = a_facts.stubs, .stubsSize = a_facts.stubsSize, .nameOf = &Trace::CrashNameOf };
				Tail::Writer out{ text };
				out.Put(a_line);
				if (tails >= TAIL_PLACES) {
					out.Put("(past the first ").Number(TAIL_PLACES).Put(" faults only the newest is kept here)").Line();
				}
				if (a_facts.recording && a_facts.ring) {
					Tail::Gather(*a_facts.ring, scene, calls);
					Tail::PutCalls(out, calls, scene);
				} else {
					out.Put("Recording was off: no calls to show (enginetrace on)").Line();
				}
				if (a_context) {
					// To the stack's own end when the pointer is in it; a pointer gone astray is read as far as it can be.
					const auto tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
					const auto top = reinterpret_cast<std::uint64_t>(tib->StackBase);
					const auto from = a_context->Rsp;
					const bool own = from < top && from >= reinterpret_cast<std::uint64_t>(tib->StackLimit);
					Tail::Scan(from, own ? top : from + Tail::STACK_BYTES, scene, Read, Runs, stack);
					Tail::PutStack(out, stack, scene);
				}
				out.Line();
				LARGE_INTEGER at{};
				at.QuadPart = tailEnd;
				DWORD written = 0;
				if (SetFilePointerEx(tailFile, at, nullptr, FILE_BEGIN) && WriteFile(tailFile, out.Text().data(), static_cast<DWORD>(out.Text().size()), &written, nullptr)) {
					SetEndOfFile(tailFile);  // an earlier game's text, or a longer one written over
				}
				if (++tails < TAIL_PLACES + 1) {
					tailEnd += written;
				}
			}

			// The last net: nothing in WriteTail should fault, but the heap the ring and the names are in may be what broke.
			// The log's line is written by then.
			void TryWriteTail(std::string_view a_line, const CONTEXT* a_context, const Trace::CrashFacts& a_facts, std::uint64_t a_now)
			{
				__try {
					WriteTail(a_line, a_context, a_facts, a_now);
				} __except (EXCEPTION_EXECUTE_HANDLER) {
				}
			}

			LONG CALLBACK OnException(EXCEPTION_POINTERS* a_info)
			{
				if (!a_info || !a_info->ExceptionRecord || file == INVALID_HANDLE_VALUE || !Fatal(a_info->ExceptionRecord->ExceptionCode)) {
					return EXCEPTION_CONTINUE_SEARCH;
				}
				const auto at = reinterpret_cast<std::uintptr_t>(a_info->ExceptionRecord->ExceptionAddress);
				LARGE_INTEGER now{};
				QueryPerformanceCounter(&now);
				const auto place = std::uint64_t{ at } + 1;  // a jump to null faults at 0, which is an empty place
				if (Seen(place) || !Claim()) {
					return EXCEPTION_CONTINUE_SEARCH;
				}
				if (!Worth(place)) {
					writer.store(0, std::memory_order_release);
					return EXCEPTION_CONTINUE_SEARCH;
				}
				SYSTEMTIME time{};
				GetLocalTime(&time);
				const auto  facts = Trace::Facts();
				Text::Fault fault{ .hour = time.wHour, .minute = time.wMinute, .second = time.wSecond, .millis = time.wMilliseconds,
					.thread = GetCurrentThreadId(), .main = GetCurrentThreadId() == mainThread, .code = a_info->ExceptionRecord->ExceptionCode,
					.recording = facts.recording, .frame = facts.frame, .rows = facts.rows, .dropped = facts.dropped,
					.tail = tailFile != INVALID_HANDLE_VALUE ? std::string_view{ tailName.data() } : std::string_view{} };
				if (at >= gameBase && at < gameEnd) {
					fault.where = Text::Fault::Where::kGame;
					fault.at = at - gameBase;
				} else if (facts.stubs != 0 && at >= facts.stubs && at < facts.stubs + facts.stubsSize) {
					fault.where = Text::Fault::Where::kStubs;
					fault.at = at - facts.stubs;
				} else if (at >= ownBase && at < ownEnd) {
					fault.where = Text::Fault::Where::kPlugin;
					fault.at = at - ownBase;
				} else {
					fault.at = at;
				}
				std::array<char, 448> line{};
				const auto            size = Text::FaultLine(line, fault);
				DWORD                 written = 0;
				WriteFile(file, line.data(), static_cast<DWORD>(size), &written, nullptr);
				if (tailFile != INVALID_HANDLE_VALUE) {
					TryWriteTail({ line.data(), size }, a_info->ContextRecord, facts, static_cast<std::uint64_t>(now.QuadPart));
				}
				writer.store(0, std::memory_order_release);
				return EXCEPTION_CONTINUE_SEARCH;
			}

			// The image a module spans in memory.
			std::pair<std::uintptr_t, std::uintptr_t> Span(HMODULE a_module)
			{
				const auto base = reinterpret_cast<std::uintptr_t>(a_module);
				const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
				const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
				return { base, base + nt->OptionalHeader.SizeOfImage };
			}

			// At load, once the script extender's Init has made the log: the log opened again to append to, and the handler put first in
			// line. Appends from the two handles don't overwrite each other (FILE_APPEND_DATA here, spdlog's "ab").
			std::string Install()
			{
				const auto folder = Game::LogFolder();
				if (folder.empty()) {
					return "no log folder";
				}
				file = CreateFileW((folder / std::format("{}.log", Game::PluginName())).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
					OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file == INVALID_HANDLE_VALUE) {
					return std::format("the log could not be opened again (error {})", GetLastError());
				}
				const auto name = std::format("{}-crash.txt", Game::PluginName());
				std::copy_n(name.data(), (std::min)(name.size(), tailName.size() - 1), tailName.data());
				tailFile = CreateFileW((folder / name).c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (tailFile == INVALID_HANDLE_VALUE) {
					Game::Warn(std::format("EngineTrace: {} could not be opened (error {}): a fault gets its line in the log only", name, GetLastError()));
				}
				std::tie(gameBase, gameEnd) = Span(GetModuleHandleW(nullptr));
				std::tie(ownBase, ownEnd) = Span(ThisModule());
				if (!AddVectoredExceptionHandler(1, OnException)) {
					return "AddVectoredExceptionHandler failed";
				}
				return {};
			}
		}
	}

	void Start()
	{
		if (Game::PluginName() != Trace::RECEIVER) {
			Game::Warn(std::format("EngineTrace: {} knows the plugin as {}, the trace as {}: marks sent to {} won't arrive (xmake.lua's NAME and Mark.h's RECEIVER differ)",
				Trace::Game::EXTENDER, Game::PluginName(), Trace::RECEIVER, Trace::RECEIVER));
		}
		Game::Info(std::format("EngineTrace: for {} {}", Trace::Game::NAME, Trace::Game::VERSION));
		mainThread = GetCurrentThreadId();  // the script extenders load plugins on the game's main thread
		Trace::Init(host, static_cast<std::uint32_t>(mainThread));
		// The players filter's list: the player character, the one player the game itself knows. A co-op mod's stand-ins
		// aren't known here (docs/ENGINE-TRACE.md, "The players filter"): `only <formid>` names one of them.
		const std::array players{ PLAYER };
		Trace::SetPlayers(players);

		const auto frameWhy = Frame::Install();
		if (!frameWhy.empty()) {
			Game::Warn(std::format("EngineTrace: no frame call ({}): the ini's probes aren't put in and the 10-second lines don't come; the console command still works on the main thread", frameWhy));
		}
		Game::Info(std::format("EngineTrace: {}", Console::Install(static_cast<std::uint32_t>(mainThread), frameWhy.empty())));
		if (const auto why = Faults::Install(); !why.empty()) {
			Game::Warn(std::format("EngineTrace: no line in the log when the game faults ({})", why));
		}

		pending = ReadProbes();
		if (!pending.empty()) {
			Game::Info(std::format("EngineTrace: sProbes = {}: put in at the first frame after the game's data is loaded, recording from then", pending));
		}
	}

	void DataReady()
	{
		dataReady = true;
		Trace::SetDataReady();
	}
}
