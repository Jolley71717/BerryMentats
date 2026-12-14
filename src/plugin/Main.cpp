#include "plugin/Console.h"
#include "plugin/Text.h"
#include "trace/Trace.h"

#include <spdlog/spdlog.h>

#include <Windows.h>
#include <ShlObj.h>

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

// wingdi.h defines ERROR, which collides with REX::ERROR.
#undef ERROR

// The plugin around the trace core (src/trace): its host (stub memory, its own log, its rows file), its ini, its console
// command (Console.cpp), F4SE's messages (other plugins' marks, Mark.h) and a call on the main thread each frame.
namespace Plugin
{
	namespace
	{
		// a_size bytes of our own, executable, within a jump's reach (1.5 GB either way) of the game's code: the probes'
		// stubs (up to 64 KB). Not F4SE's trampoline, which is small and shared.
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

		// The folder F4SE writes the plugin's log to: Documents\My Games\<the game's save folder>\F4SE (F4SE::Init).
		std::filesystem::path LogFolder()
		{
			wchar_t* documents = nullptr;
			if (SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents) != 0 || !documents) {
				if (documents) {
					CoTaskMemFree(documents);
				}
				return {};
			}
			std::filesystem::path folder{ documents };
			CoTaskMemFree(documents);
			return folder / "My Games" / F4SE::GetSaveFolderName() / "F4SE";
		}

		class PluginHost final : public Trace::Host
		{
		public:
			std::uintptr_t StubMemory(std::size_t a_size) override { return AllocateNear(reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)), a_size); }

			void Info(std::string_view a_line) override { REX::INFO("{}", a_line); }
			void Warn(std::string_view a_line) override { REX::WARN("{}", a_line); }
			void Flush() override { spdlog::default_logger_raw()->flush(); }

			bool WriteRows(std::string_view a_name, std::span<const std::string> a_lines) override
			{
				const auto folder = LogFolder();
				if (folder.empty()) {
					return false;
				}
				std::ofstream file{ folder / a_name, std::ios::trunc };
				for (const auto& line : a_lines) {
					file << line << '\n';
				}
				return static_cast<bool>(file);
			}

			std::optional<std::string> ReadBeside(std::string_view a_name) override;
		};

		PluginHost                 host;
		DWORD                      mainThread = 0;
		std::string                pending;  // the ini's probes, put in at the first frame after the game's data is ready
		std::atomic<bool>          dataReady{ false };
		bool                       warnedThread = false;
		constexpr std::uint32_t    PLAYER = 0x14;  // the player character, the `players` filter's one actor here

		// The plugin's DLL's own path (Data\F4SE\Plugins\<the plugin>.dll), or nothing.
		std::filesystem::path DllPath()
		{
			std::array<wchar_t, 32768> buffer{};
			const auto                 length = GetModuleFileNameW(reinterpret_cast<HMODULE>(REX::W32::GetCurrentModule()), buffer.data(), static_cast<DWORD>(buffer.size()));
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

		// The plugin's ini: the DLL's own path with .ini for .dll (Data\F4SE\Plugins\<the plugin>.ini), so it is named
		// as the DLL is. Its [Trace] sProbes (built-in probes' names, Address Library IDs, CommonLibF4's names: Picks.h),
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
				REX::INFO("EngineTrace: no {}: nothing is put in until the console command asks", path.filename().string());
				return {};
			}
			std::ostringstream text;
			text << file.rdbuf();
			return Text::IniValue(text.str(), "Trace", "sProbes").value_or("");
		}

		// Main::OnIdle +C339D0 (ID 2228917) runs once a frame on the main thread. At +C34799 (+0xDC9), right after its call
		// of Console_RunQueuedCommands (+C34794, which F4Multiplayer hooks: not that one), it calls +BB91E0 (ID 4483602), a
		// void function of no arguments with that one caller. That call goes through ours: the game's first, then the
		// frame's work here. Its bytes are checked before (E8 and that target), so a game or another plugin that differs
		// gets a line in the log, not a patch.
		namespace Frame
		{
			constexpr std::uintptr_t ON_IDLE_CALL = 0xDC9;
			constexpr std::uintptr_t CALL_RVA = 0xC34799;
			constexpr std::uintptr_t TARGET_RVA = 0xBB91E0;

			REL::Relocation<void()> original;

			void Run()
			{
				if (GetCurrentThreadId() != mainThread) {
					if (!warnedThread) {
						warnedThread = true;
						REX::WARN("EngineTrace: the frame call came on thread {}, not the main thread {}: nothing done there", GetCurrentThreadId(), mainThread);
					}
					return;
				}
				if (!pending.empty() && dataReady.load()) {
					// Not at load: once every plugin has hooked what it hooks at load and the game's data is in. A probe's
					// place another plugin has patched by then is refused (its bytes checked first).
					REX::INFO("EngineTrace: sProbes: {}", Trace::Command("on " + pending));
					pending.clear();
				}
				Trace::Tick();
			}

			void Hook()
			{
				original();
				Run();
			}

			std::string Install()
			{
				const REL::Relocation<std::uintptr_t> onIdle{ REL::ID{ 2228917 } };  // +C339D0 Main::OnIdle
				const REL::Relocation<std::uintptr_t> target{ REL::ID{ 4483602 } };  // +BB91E0
				const auto                            image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
				const auto                            site = onIdle.address() + ON_IDLE_CALL;
				if (site - image != CALL_RVA || target.address() - image != TARGET_RVA) {
					return std::format("the Address Library puts OnIdle's call at +{:X} and its target at +{:X}, not 1.11.240's", site - image, target.address() - image);
				}
				const auto bytes = reinterpret_cast<const std::uint8_t*>(site);
				std::int32_t rel = 0;
				std::memcpy(&rel, bytes + 1, sizeof(rel));
				if (bytes[0] != 0xE8 || site + 5 + rel != target.address()) {
					return std::format("+{:X} is not 1.11.240's call of +{:X} (another plugin's hook?)", CALL_RVA, TARGET_RVA);
				}
				original = REL::GetTrampoline().write_call<5>(site, &Hook);
				return {};
			}
		}

		// A line in the log when the game faults, so the last seconds before a crash are in it. The log's own lines are
		// flushed one by one (CommonLibF4's F4SE::Init sets spdlog's flush_on to the log's level), but between the
		// 10-second lines, and with recording off, the plugin writes nothing: a crash left no line of ours near it. A
		// vectored exception handler put first in line sees a fault on the faulting thread before any frame handler, and
		// before any crash logger's vectored handler put in earlier (one put first in line later runs before it).
		// It writes one line straight to the log file through a handle of its own, opened at load: no spdlog (its lock may
		// be held by the thread that faulted), no allocation, no lock. A handler that terminates the game after it (a crash
		// logger) still finds the line written. It can't tell a crash from a fault someone will catch (the game's own
		// __try, the trace's form ID read), so it writes each faulting address once (FAULT_PLACES of them, then one line
		// a second at most) and says "first chance". A fast fail (__fastfail) ends the process without an exception
		// handler, and so without a line.
		namespace Faults
		{
			HANDLE                 file = INVALID_HANDLE_VALUE;  // the log, opened again to append to
			std::uintptr_t         gameBase = 0, gameEnd = 0, ownBase = 0, ownEnd = 0;
			std::atomic<bool>      busy{ false };
			constexpr std::size_t  FAULT_PLACES = 32;
			std::array<std::atomic<std::uint64_t>, FAULT_PLACES> places{};
			std::atomic<std::uint64_t>                           lastLate{ 0 };  // GetTickCount64 of the last line past them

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

			LONG CALLBACK OnException(EXCEPTION_POINTERS* a_info)
			{
				if (!a_info || !a_info->ExceptionRecord || file == INVALID_HANDLE_VALUE || !Fatal(a_info->ExceptionRecord->ExceptionCode)) {
					return EXCEPTION_CONTINUE_SEARCH;
				}
				const auto at = reinterpret_cast<std::uintptr_t>(a_info->ExceptionRecord->ExceptionAddress);
				// One thread at a time, and never again inside itself (a fault while writing comes back here).
				if (!Worth(at) || busy.exchange(true, std::memory_order_acquire)) {
					return EXCEPTION_CONTINUE_SEARCH;
				}
				SYSTEMTIME time{};
				GetLocalTime(&time);
				const auto  facts = Trace::Facts();
				Text::Fault fault{ .hour = time.wHour, .minute = time.wMinute, .second = time.wSecond, .millis = time.wMilliseconds,
					.thread = GetCurrentThreadId(), .main = GetCurrentThreadId() == mainThread, .code = a_info->ExceptionRecord->ExceptionCode,
					.recording = facts.recording, .frame = facts.frame, .rows = facts.rows, .dropped = facts.dropped };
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
				std::array<char, 320> line{};
				const auto            size = Text::FaultLine(line, fault);
				DWORD                 written = 0;
				WriteFile(file, line.data(), static_cast<DWORD>(size), &written, nullptr);
				busy.store(false, std::memory_order_release);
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

			// At load, once F4SE::Init has made the log: the log opened again to append to, and the handler put first in
			// line. Appends from the two handles don't overwrite each other (FILE_APPEND_DATA here, spdlog's "ab").
			std::string Install()
			{
				const auto folder = LogFolder();
				if (folder.empty()) {
					return "no log folder";
				}
				file = CreateFileW((folder / std::format("{}.log", F4SE::GetPluginName())).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
					OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file == INVALID_HANDLE_VALUE) {
					return std::format("the log could not be opened again (error {})", GetLastError());
				}
				std::tie(gameBase, gameEnd) = Span(GetModuleHandleW(nullptr));
				std::tie(ownBase, ownEnd) = Span(reinterpret_cast<HMODULE>(REX::W32::GetCurrentModule()));
				if (!AddVectoredExceptionHandler(1, OnException)) {
					return "AddVectoredExceptionHandler failed";
				}
				return {};
			}
		}

		void OnMessage(F4SE::MessagingInterface::Message* a_message)
		{
			if (!a_message) {
				return;
			}
			if (a_message->sender && std::string_view{ a_message->sender } == "F4SE") {
				if (a_message->type == F4SE::MessagingInterface::kGameDataReady) {
					dataReady = true;
				}
				return;
			}
			Trace::OnMessage(a_message->type, a_message->data, a_message->dataLen);
		}
	}
}

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	// One call stub of 14 bytes: the frame call (Plugin::Frame).
	F4SE::Init(a_f4se, { .trampoline = true, .trampolineSize = 64 });

	using namespace Plugin;
	if (F4SE::GetPluginName() != Trace::RECEIVER) {
		REX::WARN("EngineTrace: F4SE knows the plugin as {}, the trace as {}: marks sent to {} won't arrive (xmake.lua's NAME and Mark.h's RECEIVER differ)",
			F4SE::GetPluginName(), Trace::RECEIVER, Trace::RECEIVER);
	}
	mainThread = GetCurrentThreadId();  // F4SE loads plugins on the game's main thread
	Trace::Init(host, static_cast<std::uint32_t>(mainThread));
	// The players filter's list: the player character, the one player the game itself knows. F4Multiplayer's stand-ins
	// aren't known here (docs/ENGINE-TRACE.md, "The players filter"): `only <formid>` names one of them.
	const std::array players{ PLAYER };
	Trace::SetPlayers(players);

	if (const auto why = Frame::Install(); !why.empty()) {
		REX::WARN("EngineTrace: no frame call ({}): the ini's probes aren't put in and the 10-second lines don't come; the console command still works", why);
	}
	REX::INFO("EngineTrace: {}", Console::Install(static_cast<std::uint32_t>(mainThread)));
	if (const auto why = Faults::Install(); !why.empty()) {
		REX::WARN("EngineTrace: no line in the log when the game faults ({})", why);
	}

	pending = ReadProbes();
	if (!pending.empty()) {
		REX::INFO("EngineTrace: sProbes = {}: put in at the first frame after the game's data is loaded, recording from then", pending);
	}

	// Two listeners. F4SE's own messages (kGameDataReady, which lets the ini's probes in) go only to a listener registered
	// for the sender "F4SE": a null sender is F4SE's "all plugins", which leaves F4SE's own out (the first game test of
	// 0.1.0 rc1: the ini's probes never went in). The null one takes other plugins' marks (Dispatch to RECEIVER).
	if (const auto messaging = F4SE::GetMessagingInterface(); !messaging) {
		REX::WARN("EngineTrace: no F4SE messages: the ini's probes wait for a console command, and no marks arrive");
	} else {
		if (!messaging->RegisterListener(OnMessage, std::string_view{ "F4SE" })) {
			REX::WARN("EngineTrace: no F4SE messages: the ini's probes wait for a console command");
		}
		if (!messaging->RegisterListener(OnMessage, std::string_view{})) {
			REX::WARN("EngineTrace: no other plugins' messages: no marks arrive");
		}
	}
	return true;
}
