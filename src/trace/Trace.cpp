#include "trace/Trace.h"

#include "game/CommonLibNames.h"
#include "trace/Callers.h"
#include "trace/Coverage.h"
#include "trace/Decode.h"
#include "trace/FormNames.h"
#include "trace/Game.h"
#include "trace/Hooks.h"
#include "trace/PapyrusMarks.h"
#include "trace/Picks.h"
#include "trace/Piece.h"
#include "trace/Probes.h"
#include "trace/Record.h"
#include "trace/Report.h"
#include "trace/Stub.h"
#include "trace/Threads.h"
#include "trace/Timeline.h"
#include "trace/Timing.h"

#include <Windows.h>
#include <Psapi.h>
#include <winternl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <format>
#include <map>
#include <span>
#include <string>
#include <vector>

namespace Trace
{
	namespace
	{
		using Probes::CAPACITY;
		using Probes::COUNT;
		using Probes::Kind;
		using Probes::PROBES;

		constexpr std::size_t MEMORY = 256 * 1024;  // the stubs' memory: four allocation granules, a stub and a timed one for every probe there can be
		// Its first bytes: the unwind data every stub's RUNTIME_FUNCTIONs point at (Stub::SAVE_UNWIND, WRAP_UNWIND, TIMED_UNWIND).
		constexpr std::size_t SAVE_UNWIND_AT = 0;
		constexpr std::size_t WRAP_UNWIND_AT = 32;
		constexpr std::size_t TIMED_UNWIND_AT = 40;
		constexpr std::size_t HEADER = 64;
		static_assert(HEADER + CAPACITY * (Stub::SIZE + Stub::TIMED_SIZE) <= MEMORY);
		static_assert(Stub::SAVE_UNWIND.size() <= WRAP_UNWIND_AT && WRAP_UNWIND_AT + Stub::WRAP_UNWIND.size() <= TIMED_UNWIND_AT);
		static_assert(TIMED_UNWIND_AT + Stub::TIMED_UNWIND.size() <= HEADER);
		constexpr auto        STATUS_EVERY = std::chrono::seconds(10);
		constexpr int         PATCH_TRIES = 50;   // a thread caught inside a prologue moves on within a millisecond or two

		Host*                                      host = nullptr;  // main thread
		Recorder                                   recorder;
		std::atomic<std::uint32_t>                 mainThread{ 0 };
		std::atomic<const volatile std::uint32_t*> frameCount{ nullptr };
		std::atomic<bool>                          dataReady{ false };

		// Where a probe goes in and what its stub runs: Prepare's first half, per kind.
		struct Site
		{
			std::uintptr_t                          at = 0;    // the place patched
			std::uintptr_t                          next = 0;  // where the stub goes on
			std::array<std::uint8_t, Stub::MAX_MOVED> moved{};
			std::size_t                             movedSize = 0;
			std::uint32_t                           ripDisps = 0;
			std::size_t                             guard = 0;
			std::string                             stacked;  // whose hook it goes in on top of
		};

		struct State
		{
			bool           in = false;  // patched (a mark: always)
			std::string    refused;     // why it can't be, once asked (one that is in: why it couldn't be switched)
			std::uintptr_t stub = 0;    // its stub, once written
			bool           unwound = false;  // its stub's RUNTIME_FUNCTIONs given to the system (RtlAddFunctionTable)
			std::string    stacked;          // in on top of another module's hook: whose (empty: on the game's own code)
			// Timing (Stub::BuildTimed): a second stub beside the first, and the place's jump goes to one or the other. A stub
			// that has been in use is never written again: a thread may be in it still, however long ago the jump moved on.
			Site           site;                 // where it is in: read once, for our own jump is there from then on
			std::uintptr_t timedStub = 0;
			bool           timed = false;        // the timed stub is the one in use
			bool           stubUsed = false, timedStubUsed = false;
			bool           orderedBefore = false;  // in the ring before it was timed
			std::uint64_t  timedFrom = 0, timedTo = 0;  // the clock when the timed stub last took over and when it was taken out (Timing::Window)
		};
		std::array<State, CAPACITY> states{};  // main thread; by probe number: the built-in table's, then the picked ones
		// Each stub's ranges with unwind data: its save, and a wrap's frame (RtlAddFunctionTable keeps a pointer: they stay).
		// After those, each timed stub's one.
		std::array<RUNTIME_FUNCTION, 3 * CAPACITY> functions{};

		Picks::Table      picks;  // added to on the main thread, read by Record on any
		Picks::LocalNames localNames;
		bool              localRead = false;

		// The local names file beside the DLL (Picks::LocalNames), named as the plugin is.
		std::string LocalNamesFile() { return std::format("{}-names.tsv", RECEIVER); }

		// What lists and rows call probe a_i.
		std::string_view NameOf(std::size_t a_i)
		{
			if (a_i < COUNT) {
				return PROBES[a_i].name;
			}
			if (a_i - COUNT < picks.Count()) {
				return picks.At(a_i - COUNT).name;
			}
			return {};
		}

		std::uintptr_t memory = 0;
		std::size_t    memoryUsed = 0;

		std::chrono::steady_clock::time_point nextStatus{};
		std::atomic<std::uint64_t>            ticksPerSecond{ 0 };  // set at Init, for Facts (a static's guard may lock)
		bool                                  ticked = false;       // main thread

		std::uint32_t Frame32()
		{
			const auto at = frameCount.load(std::memory_order_relaxed);
			return at ? *at : 0;
		}

		std::uint64_t Ticks()
		{
			LARGE_INTEGER now{};
			QueryPerformanceCounter(&now);
			return static_cast<std::uint64_t>(now.QuadPart);
		}

		// A TESForm*'s form ID, 0 for null. Under __try: a stale pointer in an argument register faults here and stops here.
		std::uint32_t FormIdAt(std::uint64_t a_form)
		{
			if (a_form < 0x10000) {
				return 0;
			}
			__try {
				return Game::FormId(a_form);
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return 0;
			}
		}

		std::uint32_t Pick(Probes::Arg a_arg, std::uint64_t a_rcx, std::uint64_t a_rdx, std::uint64_t a_r8, std::uint64_t a_r9)
		{
			std::uint64_t value = 0;
			switch (a_arg.from) {
			case Probes::From::kNone:
				return 0;
			case Probes::From::kRcx:
				value = a_rcx;
				break;
			case Probes::From::kRdx:
				value = a_rdx;
				break;
			case Probes::From::kR8:
				value = a_r8;
				break;
			case Probes::From::kR9:
				value = a_r9;
				break;
			}
			return a_arg.as == Probes::As::kForm ? FormIdAt(value) : Probes::Value(a_arg.as, value);
		}

		// The same call for the threads piece (Threads.h), which counts each once (not its return), in the ring or not. What
		// the recorder leaves out (off, not selected, another actor's), it leaves out.
		void NoteThread(std::size_t a_i, std::uint32_t a_thread, bool a_main, std::uint32_t a_tag, std::uint64_t a_caller, std::uint64_t a_time)
		{
			const bool byActor = a_i < COUNT && PROBES[a_i].actor && PROBES[a_i].kind != Kind::kMark;
			if (recorder.on.load(std::memory_order_relaxed) == 0 || !recorder.Selected(a_i) || (byActor && !recorder.filter.Passes(a_tag))) {
				return;
			}
			Threads::Note(a_i, Frame32(), a_thread, a_main, a_caller, a_time);
		}

		// What every stub calls (Stub.h), on whatever thread the engine ran the probed code. No lock, no allocation. A wrap's
		// stub calls it again as the function returns, with Stub::EXIT in a_probe: that row's extra is 1 (0 as it entered). A
		// timed stub does too, and passes Stub::TIMED as the function is entered. What it is returned then (Stub::TAKEN and the
		// row's tag) it passes in a_rcx at the exit, so both rows have one tag and the filter treats them alike. The stub says
		// which row it is, not the probe's state: a switched probe's old stub may still be running.
		std::uint64_t Record(std::uint32_t a_probe, std::uint64_t a_rcx, std::uint64_t a_rdx, std::uint64_t a_r8, std::uint64_t a_r9, std::uint64_t a_caller)
		{
			const bool returned = (a_probe & Stub::EXIT) != 0;
			const auto i = a_probe & ~(Stub::EXIT | Stub::TIMED);
			if (i >= CAPACITY || !recorder.Selected(i)) {
				return 0;
			}
			// The clock is read last on the way in and first on the way out: as little of this as can be is in a call's time.
			auto       time = returned ? Ticks() : 0;
			const auto thread = static_cast<std::uint32_t>(GetCurrentThreadId());
			const bool main = thread == mainThread.load(std::memory_order_relaxed);
			if (PapyrusMarks::Is(i)) {
				// Every script's Debug.Trace comes by here; only a mark leaves a row (its string argument is in r9), and none as it returns.
				if (const auto mark = returned ? std::nullopt : PapyrusMarks::Take(a_r9)) {
					recorder.Record(i, Frame32(), thread, main, *mark, 0, Ticks(), a_caller);
				}
				return 0;
			}
			const auto builtin = i < COUNT ? &PROBES[i] : nullptr;
			// A picked probe is an entry probe whose tag is rcx's low 32 bits (Picks.h); so is a return's, as its stub passes it.
			const auto tag = returned || !builtin ? static_cast<std::uint32_t>(a_rcx) : Pick(builtin->tag, a_rcx, a_rdx, a_r8, a_r9);
			const bool pairs = returned || (a_probe & Stub::TIMED) != 0 || (builtin && builtin->kind == Kind::kWrap);
			const auto extra = pairs ? (returned ? 1u : 0u) : (builtin ? Pick(builtin->extra, a_rcx, a_rdx, a_r8, a_r9) : 0u);
			if (!returned) {
				NoteThread(i, thread, main, tag, a_caller, Ticks());  // before the clock is read for the row, so not in its time
				time = Ticks();
			}
			recorder.Record(i, Frame32(), thread, main, tag, extra, time, returned ? 0 : a_caller);
			return Stub::TAKEN | tag;
		}

		std::uintptr_t ImageBase()
		{
			return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
		}

		// The game's image as Decode reads it: its bytes as mapped, and its .pdata (the exception directory), whose
		// RUNTIME_FUNCTIONs are laid out as Decode::Function. The chained parts are found once, at the first pick.
		const Decode::Image& GameImage()
		{
			static const Decode::Image image = [] {
				const auto base = ImageBase();
				const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
				const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
				const auto& pdata = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
				static_assert(sizeof(RUNTIME_FUNCTION) == sizeof(Decode::Function));
				const auto entries = std::span{ reinterpret_cast<const Decode::Function*>(base + pdata.VirtualAddress), pdata.Size / sizeof(Decode::Function) };
				Decode::Image out{ reinterpret_cast<const std::uint8_t*>(base), nt->OptionalHeader.SizeOfImage, entries };
				static const auto parts = Decode::ChainedParts(out);
				out.parts = parts;
				out.partsKnown = true;
				return out;
			}();
			return image;
		}

		// Memory read without faulting (ReadProcessMemory): another module's trampoline, a pointer a hook left.
		bool ReadMemory(std::uintptr_t a_address, std::span<std::uint8_t> a_out)
		{
			SIZE_T read = 0;
			return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a_address), a_out.data(), a_out.size(), &read) && read == a_out.size();
		}

		// The file name of the module that holds a_address (never its folder: the log names no path), or nothing.
		std::string ModuleName(std::uintptr_t a_address)
		{
			HMODULE module = nullptr;
			if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(a_address), &module) || !module) {
				return {};
			}
			std::array<wchar_t, 32768> buffer{};
			const auto                 length = GetModuleFileNameW(module, buffer.data(), static_cast<DWORD>(buffer.size()));
			if (length == 0 || length >= buffer.size()) {
				return {};
			}
			return std::filesystem::path{ std::wstring_view{ buffer.data(), length } }.filename().string();
		}

		// The modules loaded now. Two maps: the one readers have stays whole while the other is filled, and is reused only at
		// the refresh after. A crash on another thread can read one being refilled only if two refreshes ran meanwhile.
		std::array<ModuleMap, 2>      moduleMaps;
		std::atomic<const ModuleMap*> modules{ &moduleMaps[0] };
		std::size_t                   modulesSeen = 0;  // how many the process had when last listed

		void ListModules()
		{
			std::vector<HMODULE> loaded(1024);
			DWORD                needed = 0;
			if (!K32EnumProcessModules(GetCurrentProcess(), loaded.data(), static_cast<DWORD>(loaded.size() * sizeof(HMODULE)), &needed)) {
				return;
			}
			loaded.resize((std::min)(loaded.size(), needed / sizeof(HMODULE)));
			if (loaded.size() == modulesSeen) {
				return;
			}
			auto& next = modules.load(std::memory_order_relaxed) == &moduleMaps[0] ? moduleMaps[1] : moduleMaps[0];
			next.Clear();
			for (const auto module : loaded) {
				MODULEINFO info{};
				if (K32GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) {
					const auto base = reinterpret_cast<std::uintptr_t>(info.lpBaseOfDll);
					next.Add(base, info.SizeOfImage, ModuleName(base), module == GetModuleHandleW(nullptr));
				}
			}
			modulesSeen = loaded.size();
			modules.store(&next, std::memory_order_release);
		}

		// Whether a region's pages can be read, and whether they can be run.
		bool Readable(const MEMORY_BASIC_INFORMATION& a_region)
		{
			constexpr DWORD READS = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			return a_region.State == MEM_COMMIT && (a_region.Protect & READS) != 0 && (a_region.Protect & PAGE_GUARD) == 0;
		}

		bool Runnable(const MEMORY_BASIC_INFORMATION& a_region)
		{
			constexpr DWORD RUNS = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			return a_region.State == MEM_COMMIT && (a_region.Protect & RUNS) != 0 && (a_region.Protect & PAGE_GUARD) == 0;
		}

		// The exe's sections, as far as their pages can be read.
		std::vector<Section> ImageSections(const Decode::Image& a_image, const IMAGE_NT_HEADERS64* a_nt)
		{
			std::vector<Section> out;
			for (const auto& s : std::span<const IMAGE_SECTION_HEADER>{ IMAGE_FIRST_SECTION(a_nt), a_nt->FileHeader.NumberOfSections }) {
				const bool code = (s.Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
				const bool constant = !code && (s.Characteristics & IMAGE_SCN_CNT_INITIALIZED_DATA) != 0 && (s.Characteristics & IMAGE_SCN_MEM_WRITE) == 0;
				const std::size_t size = s.Misc.VirtualSize != 0 ? s.Misc.VirtualSize : s.SizeOfRawData;
				const auto        end = (std::min)(a_image.size, s.VirtualAddress + size);
				bool              joined = false;  // the stretch before is this section's too, and ends here
				for (std::size_t at = s.VirtualAddress; at < end;) {
					MEMORY_BASIC_INFORMATION region{};
					if (VirtualQuery(a_image.base + at, &region, sizeof(region)) != sizeof(region)) {
						break;
					}
					const auto next = (std::min)(end, static_cast<std::size_t>(reinterpret_cast<std::uintptr_t>(region.BaseAddress) + region.RegionSize - a_image.Address(0)));
					if (!Readable(region)) {
						joined = false;
					} else if (joined) {
						out.back().range.end = static_cast<std::uint32_t>(next);
					} else {
						out.push_back({ { static_cast<std::uint32_t>(at), static_cast<std::uint32_t>(next) }, code, constant });
						joined = true;
					}
					at = next;
				}
			}
			return out;
		}

		// The exe's pointers that the loader fills, or the delayed imports' helper: they lead into other modules by design.
		std::vector<Decode::Range> LoaderTables(const Decode::Image& a_image, const IMAGE_NT_HEADERS64* a_nt)
		{
			std::vector<Decode::Range> out;
			const auto read = [&]<class T>(std::uint32_t a_rva, T& a_out) {
				const auto bytes = a_image.Bytes(a_rva, sizeof(T));
				if (bytes.empty()) {
					return false;
				}
				std::memcpy(&a_out, bytes.data(), sizeof(T));
				return true;
			};
			const auto pointers = [&](std::uint32_t a_rva) {  // up to the null that ends them
				auto          end = a_rva;
				std::uint64_t value = 0;
				while (read(end, value) && value != 0) {
					end += 8;
				}
				if (end > a_rva) {
					out.push_back({ a_rva, end });
				}
			};
			const auto& directories = a_nt->OptionalHeader.DataDirectory;
			if (const auto& iat = directories[IMAGE_DIRECTORY_ENTRY_IAT]; iat.VirtualAddress != 0) {
				out.push_back({ iat.VirtualAddress, iat.VirtualAddress + iat.Size });
			}
			if (std::uint32_t at = directories[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress; at != 0) {
				for (IMAGE_IMPORT_DESCRIPTOR import{}; read(at, import) && import.FirstThunk != 0; at += sizeof(import)) {
					pointers(import.FirstThunk);
				}
			}
			if (std::uint32_t at = directories[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress; at != 0) {
				for (IMAGE_DELAYLOAD_DESCRIPTOR import{}; read(at, import) && import.ImportAddressTableRVA != 0; at += sizeof(import)) {
					pointers(import.ImportAddressTableRVA);
				}
			}
			if (const std::uint32_t config = directories[IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG].VirtualAddress; config != 0) {
				DWORD size = 0;  // the structure's own, which grew with the linkers
				read(config, size);
				for (const auto offset : { offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardCFCheckFunctionPointer), offsetof(IMAGE_LOAD_CONFIG_DIRECTORY64, GuardCFDispatchFunctionPointer) }) {
					std::uint64_t at = 0;
					if (offset + sizeof(at) <= size && read(config + static_cast<std::uint32_t>(offset), at) && at >= a_image.Address(0) && at - a_image.Address(0) < a_image.size) {
						const auto rva = static_cast<std::uint32_t>(at - a_image.Address(0));
						out.push_back({ rva, rva + 8 });
					}
				}
			}
			return out;
		}

		// The process's executable memory outside the exe: every DLL's code, trampolines, stubs.
		std::vector<CodeRange> CodeOutside(const Decode::Image& a_image)
		{
			std::vector<CodeRange>   out;
			MEMORY_BASIC_INFORMATION region{};
			for (std::uintptr_t at = 0; VirtualQuery(reinterpret_cast<const void*>(at), &region, sizeof(region)) == sizeof(region);) {
				const auto begin = reinterpret_cast<std::uintptr_t>(region.BaseAddress);
				const auto end = begin + region.RegionSize;
				if (Runnable(region) && (begin < a_image.Address(0) || begin - a_image.Address(0) >= a_image.size)) {
					if (!out.empty() && out.back().end == begin) {
						out.back().end = end;
					} else {
						out.push_back({ begin, end });
					}
				}
				if (end <= at) {
					break;
				}
				at = end;
			}
			return out;
		}

		// Whose hook a jump or a call or a slot of the game's goes to: the module its code is in, after a trampoline or two.
		std::string HookOwner(std::uintptr_t a_target)
		{
			const auto owned = [](std::uint64_t a_at) { return !ModuleName(static_cast<std::uintptr_t>(a_at)).empty(); };
			const auto at = Decode::Follow(a_target, ReadMemory, owned);
			const auto name = ModuleName(static_cast<std::uintptr_t>(at));
			return name.empty() ? std::string{ "a hook in memory no module owns" } : std::format("{}'s hook", name);
		}

		// Whether a_address is in a_module's image.
		bool InImage(HMODULE a_module, std::uintptr_t a_address)
		{
			if (!a_module) {
				return false;
			}
			const auto base = reinterpret_cast<std::uintptr_t>(a_module);
			const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
			const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
			return a_address >= base && a_address < base + nt->OptionalHeader.SizeOfImage;
		}

		// One place to write, what it held when it was checked, and how far past it no thread may be stopped (an entry's
		// moved instructions after the first, or the rest of another hook's jump).
		struct Patch
		{
			std::size_t                 probe = 0;
			std::uintptr_t              at = 0;
			std::array<std::uint8_t, 8> bytes{};
			std::size_t                 size = 0;
			std::size_t                 guard = 0;
			std::array<std::uint8_t, 8> was{};  // its first `size` bytes as Prepare checked them: still so with every thread stopped
		};

		enum class Applied
		{
			kDone,
			kBusy,     // a thread stood inside a moved prologue, or one could not be stopped: try again
			kChanged,  // a place's bytes changed since they were checked (another plugin patching it meanwhile): busyPatch
			kFailed,   // a page could not be made writable, or the game's threads could not be listed
		};

		struct Outcome
		{
			Applied     applied = Applied::kFailed;
			std::size_t busyPatch = SIZE_MAX;  // kBusy, kChanged: the patch (SIZE_MAX: a thread not stopped, or a new one)
			std::uint64_t at = 0;                // kDone: the clock with every thread stopped and the patches written
		};

		// The game's threads, listed by the kernel into memory of our own (NtQuerySystemInformation): no allocation, no
		// lock, so it may run while threads are stopped. a_ids must have its capacity already. False if it doesn't fit.
		using QuerySystem = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
		constexpr ULONG SYSTEM_PROCESS_INFORMATION_CLASS = 5;
		static_assert(sizeof(SYSTEM_PROCESS_INFORMATION) == 0x100 && sizeof(SYSTEM_THREAD_INFORMATION) == 0x50);

		bool ListThreads(QuerySystem a_query, std::span<std::byte> a_buffer, std::vector<DWORD>& a_ids)
		{
			a_ids.clear();
			ULONG needed = 0;
			if (!a_query || a_query(SYSTEM_PROCESS_INFORMATION_CLASS, a_buffer.data(), static_cast<ULONG>(a_buffer.size()), &needed) < 0) {
				return false;
			}
			const auto process = GetCurrentProcessId();
			std::size_t offset = 0;
			for (;;) {
				const auto p = reinterpret_cast<const SYSTEM_PROCESS_INFORMATION*>(a_buffer.data() + offset);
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

		// Every patch at once, with every other thread of the game stopped: a thread may be running the very code. One
		// stopped after the first of two moved instructions would come back to the middle of our jump, so a thread inside
		// a guard leaves everything as it was (kBusy, naming the patch). So does a thread that can't be stopped, and one
		// started after the list was made (the threads are listed again once all are stopped). Between SuspendThread and
		// ResumeThread there are only system calls and copies into memory made before: a stopped thread may hold the
		// heap's lock or the log's.
		Outcome Apply(std::span<const Patch> a_patches)
		{
			static const auto query = reinterpret_cast<QuerySystem>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQuerySystemInformation"));
			static std::vector<std::byte> buffer(std::size_t{ 4 } << 20);  // every process's threads: a few hundred KB
			std::vector<DWORD>  ids, again;
			std::vector<HANDLE> stopped;
			ids.reserve(4096);
			again.reserve(4096);
			stopped.reserve(4096);
			if (!ListThreads(query, buffer, ids)) {
				return { Applied::kFailed };
			}

			std::vector<DWORD> protections(a_patches.size(), 0);
			for (std::size_t i = 0; i < a_patches.size(); ++i) {
				if (!VirtualProtect(reinterpret_cast<void*>(a_patches[i].at), a_patches[i].size, PAGE_EXECUTE_READWRITE, &protections[i])) {
					for (std::size_t j = i; j-- > 0;) {
						DWORD was = 0;
						VirtualProtect(reinterpret_cast<void*>(a_patches[j].at), a_patches[j].size, protections[j], &was);
					}
					return { Applied::kFailed };
				}
			}

			const auto self = GetCurrentThreadId();
			Outcome    out{ Applied::kDone };
			std::vector<DWORD> held;  // the ids stopped, in step with `stopped`
			held.reserve(4096);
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
				if (!GetThreadContext(thread, &context)) {  // also waits until the thread has stopped
					out = { Applied::kBusy };
					break;
				}
				for (std::size_t p = 0; p < a_patches.size(); ++p) {
					const auto& patch = a_patches[p];
					if (patch.guard != 0 && context.Rip > patch.at && context.Rip < patch.at + patch.guard) {
						out = { Applied::kBusy, p };
					}
				}
				if (out.applied != Applied::kDone) {
					break;
				}
			}
			if (out.applied == Applied::kDone) {
				// A thread made since the first list, or one that couldn't be opened or stopped and is still there, runs on.
				if (!ListThreads(query, buffer, again)) {
					out = { Applied::kBusy };
				} else {
					for (const auto id : again) {
						if (id != self && std::ranges::find(held, id) == held.end()) {
							out = { Applied::kBusy };
							break;
						}
					}
				}
			}
			if (out.applied == Applied::kDone) {
				for (std::size_t p = 0; p < a_patches.size(); ++p) {
					if (std::memcmp(reinterpret_cast<const void*>(a_patches[p].at), a_patches[p].was.data(), a_patches[p].size) != 0) {
						out = { Applied::kChanged, p };
						break;
					}
				}
			}
			if (out.applied == Applied::kDone) {
				for (const auto& patch : a_patches) {
					std::memcpy(reinterpret_cast<void*>(patch.at), patch.bytes.data(), patch.size);
					FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(patch.at), patch.size);
				}
				out.at = Ticks();
			}
			for (const auto thread : stopped) {
				ResumeThread(thread);
				CloseHandle(thread);
			}
			for (std::size_t j = a_patches.size(); j-- > 0;) {
				DWORD was = 0;
				VirtualProtect(reinterpret_cast<void*>(a_patches[j].at), a_patches[j].size, protections[j], &was);
			}
			return out;
		}

		std::string Hex(std::span<const std::uint8_t> a_bytes)
		{
			std::string out;
			for (const auto b : a_bytes) {
				out += std::format("{}{:02X}", out.empty() ? "" : " ", b);
			}
			return out;
		}

		// The stub's stretches with frames, given to the system so stack walks step over it (Stub::SAVE_UNWIND).
		void Unwind(std::size_t a_i, std::uintptr_t a_stub, const Stub::Code& a_code)
		{
			auto& state = states[a_i];
			if (state.unwound) {
				return;
			}
			const auto rva = static_cast<DWORD>(a_stub - memory);
			auto*      entries = &functions[2 * a_i];
			entries[0] = { .BeginAddress = rva + a_code.saveBegin, .EndAddress = rva + a_code.saveEnd, .UnwindData = static_cast<DWORD>(SAVE_UNWIND_AT) };
			DWORD count = 1;
			if (a_code.wrapEnd > a_code.wrapBegin) {
				entries[1] = { .BeginAddress = rva + a_code.wrapBegin, .EndAddress = rva + a_code.wrapEnd, .UnwindData = static_cast<DWORD>(WRAP_UNWIND_AT) };
				count = 2;
			}
			state.unwound = RtlAddFunctionTable(entries, count, memory) != FALSE;
			if (!state.unwound) {
				host->Warn(std::format("EngineTrace: {}'s stub has no unwind data (RtlAddFunctionTable failed): stack walks stop at it", NameOf(a_i)));
			}
		}

		// Likewise a timed stub's one stretch.
		void UnwindTimed(std::size_t a_i, std::uintptr_t a_stub, const Stub::Code& a_code)
		{
			const auto rva = static_cast<DWORD>(a_stub - memory);
			auto&      entry = functions[2 * CAPACITY + a_i];
			if (entry.EndAddress != 0) {
				return;  // given already: a stub written again is as long as before
			}
			entry = { .BeginAddress = rva + a_code.wrapBegin, .EndAddress = rva + a_code.wrapEnd, .UnwindData = static_cast<DWORD>(TIMED_UNWIND_AT) };
			if (!RtlAddFunctionTable(&entry, 1, memory)) {
				entry = {};
				host->Warn(std::format("EngineTrace: {}'s timed stub has no unwind data (RtlAddFunctionTable failed): an exception through it ends the game", NameOf(a_i)));
			}
		}

		// An entry's or a wrap's start that isn't the game's bytes: another plugin's hook's jump, stacked on (the stub goes
		// on where it went: Decode::StackOn), or a refusal naming what is there.
		std::string StackOrRefuse(std::uintptr_t a_at, std::size_t a_show, Site& a_site)
		{
			std::array<std::uint8_t, 8> bytes{};
			std::memcpy(bytes.data(), reinterpret_cast<const void*>(a_at), bytes.size());
			const auto stacked = Decode::StackOn(bytes, a_at, ReadMemory);
			if (!stacked) {
				return std::format("it begins {}, not as {} has it, nor with another plugin's jump (E9 or FF 25)",
					Hex({ bytes.data(), (std::min)(a_show, bytes.size()) }), Game::VERSION);
			}
			if (!stacked->Ok()) {
				return stacked->refused;
			}
			a_site.next = static_cast<std::uintptr_t>(stacked->target);
			a_site.guard = stacked->replaced;
			a_site.stacked = HookOwner(a_site.next);
			return {};
		}

		// A built-in probe's place, checked against what the game's version the table was read in has there (or stacked on another plugin's hook found there).
		std::string BuiltInSite(const Probes::Probe& a_probe, Site& a_site)
		{
			const auto image = ImageBase();
			const auto    found = Game::BuiltInOffset(a_probe.id);
			if (!found) {
				return std::format("the Address Library has no ID {}", a_probe.id);
			}
			const bool    offset = a_probe.kind == Kind::kCall || a_probe.kind == Kind::kWrap;  // the place is at + past the ID's function
			if (*found != (offset ? a_probe.rva - a_probe.at : a_probe.rva)) {
				return std::format("the Address Library puts ID {} at +{:X}, not where {} has it", a_probe.id, *found, Game::VERSION);
			}
			const auto base = image + *found;
			switch (a_probe.kind) {
			case Kind::kEntry:
			case Kind::kWrap:
				{
					a_site.at = a_probe.kind == Kind::kWrap ? base + a_probe.at : base;
					if (std::memcmp(reinterpret_cast<const void*>(a_site.at), a_probe.moved.data(), a_probe.movedSize) != 0) {
						return StackOrRefuse(a_site.at, a_probe.movedSize, a_site);
					}
					std::memcpy(a_site.moved.data(), a_probe.moved.data(), a_probe.movedSize);
					a_site.movedSize = a_probe.movedSize;
					a_site.ripDisps = a_probe.ripDisp != 0 ? 1u << a_probe.ripDisp : 0u;
					a_site.next = a_site.at + a_probe.movedSize;
					a_site.guard = a_probe.movedSize;
					return {};
				}
			case Kind::kCall:
				{
					// A call of the game's function, or of another module's code (another plugin's hook of the call: it
					// called the game's function itself, so the stub calls it on). A call of another of the game's own
					// functions is not what the table was read against, and is refused.
					a_site.at = base + a_probe.at;
					std::array<std::uint8_t, 5> bytes{};
					std::memcpy(bytes.data(), reinterpret_cast<const void*>(a_site.at), bytes.size());
					const auto target = Stub::CallTarget(bytes, a_site.at);
					if (!target || (*target != image + a_probe.target && InImage(GetModuleHandleW(nullptr), *target))) {
						return std::format("+{:X} holds {}, not {}'s call of +{:X} nor a call of another module's hook", a_probe.rva, Hex(bytes), Game::VERSION, a_probe.target);
					}
					a_site.next = *target;
					if (*target != image + a_probe.target) {
						a_site.stacked = HookOwner(*target);
					}
					return {};
				}
			case Kind::kSlot:
				{
					// Likewise a slot: the game's function, or code outside the game's image (another plugin's hook,
					// F4Multiplayer's Actor_Update one among them). Either order chains: the stub goes on to what it
					// found, and a hook written after the stub goes on to the stub.
					a_site.at = base + sizeof(void*) * a_probe.at;
					const auto current = *reinterpret_cast<const std::uintptr_t*>(a_site.at);
					if (current == 0) {
						return std::format("slot 0x{:X} is null: no function to go on to", a_probe.at);
					}
					if (current != image + a_probe.target && InImage(GetModuleHandleW(nullptr), current)) {
						return std::format("slot 0x{:X} holds +{:X}, not {}'s +{:X} nor another module's hook", a_probe.at, current - image, Game::VERSION, a_probe.target);
					}
					a_site.next = current;
					if (current != image + a_probe.target) {
						a_site.stacked = HookOwner(current);
					}
					return {};
				}
			case Kind::kMark:
				return {};
			}
			return {};
		}

		// A picked probe's place: the function at its ID, planned by Decode (its first instructions, or another plugin's
		// hook there to stack on).
		std::string PickedSite(const Picks::Picked& a_picked, Site& a_site)
		{
			const auto plan = Decode::PlanEntry(GameImage(), a_picked.rva, ReadMemory);
			if (!plan.Ok()) {
				return plan.refused;
			}
			a_site.at = ImageBase() + a_picked.rva;
			if (plan.Stacked()) {
				a_site.next = static_cast<std::uintptr_t>(plan.target);
				a_site.guard = plan.replaced;
				a_site.stacked = HookOwner(a_site.next);
				return {};
			}
			std::memcpy(a_site.moved.data(), plan.moved.data(), plan.size);
			a_site.movedSize = plan.size;
			a_site.ripDisps = plan.ripDisps;
			a_site.next = a_site.at + plan.size;
			a_site.guard = plan.size;
			return {};
		}

		// What the probed place holds when it leads to a_stub: a slot's pointer, or a call or jump of five bytes. Its size, or 0
		// when that is out of a jump's reach.
		std::size_t Lead(Kind a_kind, std::uintptr_t a_at, std::uintptr_t a_stub, std::array<std::uint8_t, 8>& a_out)
		{
			if (a_kind == Kind::kSlot) {
				std::memcpy(a_out.data(), &a_stub, sizeof(a_stub));
				return sizeof(a_stub);
			}
			const auto branch = a_kind == Kind::kCall ? Stub::CallTo(a_at, a_stub) : Stub::Jump(a_at, a_stub);
			if (!branch) {
				return 0;
			}
			std::memcpy(a_out.data(), branch->data(), branch->size());
			return branch->size();
		}

		// Probe a_i's stub (a_timed: its timed one) written and its patch made ready; or why not (the game's bytes not there,
		// no room, out of reach). One already in is switched: what its stub runs is as it was read then, and the patch is
		// made only over our own jump to the stub in use, not over a hook another plugin has put there since.
		std::string Prepare(std::size_t a_i, bool a_timed, Patch& a_patch)
		{
			const auto kind = a_i < COUNT ? PROBES[a_i].kind : Kind::kEntry;
			if (kind == Kind::kMark) {
				return {};
			}
			auto& state = states[a_i];
			if (!state.in) {
				Site site;
				if (auto why = a_i < COUNT ? BuiltInSite(PROBES[a_i], site) : PickedSite(picks.At(a_i - COUNT), site); !why.empty()) {
					return why;
				}
				state.site = site;
				state.stacked = site.stacked;
			}
			const auto& site = state.site;

			auto&      stub = a_timed ? state.timedStub : state.stub;
			const auto size = a_timed ? Stub::TIMED_SIZE : Stub::SIZE;
			if (stub == 0) {
				if (memoryUsed + size > MEMORY) {
					return std::format("no room for its stub ({} of {} bytes used)", memoryUsed, MEMORY);
				}
				stub = memory + memoryUsed;
				memoryUsed += size;
			}
			if (!(a_timed ? state.timedStubUsed : state.stubUsed)) {
				const Stub::Place place{ .stub = stub, .movedFrom = site.at, .ripDisps = site.ripDisps };
				const auto        number = static_cast<std::uint32_t>(a_i);
				const auto        on = reinterpret_cast<std::uintptr_t>(&recorder.on);
				const auto        record = reinterpret_cast<std::uintptr_t>(&Record);
				const std::span   moved{ site.moved.data(), site.movedSize };
				const auto code = a_timed ? Stub::BuildTimed(number, on, record, moved, site.next, place) : Stub::Build(number, on, record, moved, site.next, place, kind == Kind::kWrap);
				if (!code) {
					return "its stub can't be built here (a moved read out of reach)";
				}
				std::memcpy(reinterpret_cast<void*>(stub), code->bytes.data(), code->size);
				FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(stub), code->size);
				if (a_timed) {
					UnwindTimed(a_i, stub, *code);
				} else {
					Unwind(a_i, stub, *code);
				}
			}

			a_patch.probe = a_i;
			a_patch.at = site.at;
			a_patch.guard = state.in ? 0 : site.guard;  // switched: one jump of ours for another, nothing of the game's moves
			a_patch.size = Lead(kind, site.at, stub, a_patch.bytes);
			if (a_patch.size == 0) {
				return "the stub is out of a jump's reach";
			}
			std::memcpy(a_patch.was.data(), reinterpret_cast<const void*>(a_patch.at), a_patch.size);
			if (state.in) {
				std::array<std::uint8_t, 8> ours{};
				Lead(kind, site.at, state.timed ? state.timedStub : state.stub, ours);
				if (ours != a_patch.was) {
					return "it is in, but another plugin has hooked the same place since, over its jump";
				}
			}
			return {};
		}

		void Refuse(std::size_t a_i, std::string a_why)
		{
			states[a_i].refused = std::move(a_why);
			host->Warn(std::format("EngineTrace: {} refused: {}", NameOf(a_i), states[a_i].refused));
		}

		// The probes there are now: the built-in table's and the picked ones.
		std::size_t Probed() { return COUNT + picks.Count(); }

		// Where probe a_i is, as the lists show it: `id=N +RVA` (a mark: neither).
		std::string WhereOf(std::size_t a_i)
		{
			if (a_i >= COUNT) {
				const auto& p = picks.At(a_i - COUNT);
				return std::format("id={} +{:X}", p.id, p.rva);
			}
			const auto& p = PROBES[a_i];
			return p.kind == Kind::kMark ? std::string{ "mark" } : std::format("id={} +{:X}", p.id, p.rva);
		}

		std::string_view KindOf(std::size_t a_i) { return Probes::KindName(a_i < COUNT ? PROBES[a_i].kind : Kind::kEntry); }

		// Which of its stubs a probe is to have: the one it has (a new one's plain), its timed one, or its plain one.
		enum class Want
		{
			kAsIs,
			kTimed,
			kPlain,
		};

		// The probes not in yet, put in, and with kTimed or kPlain those in with the other stub switched: each checked, then all
		// patched at once. A probe a thread keeps standing in through PATCH_TRIES tries is refused by itself and the rest tried
		// again (one that was in stays as it was). What was done, for the reply.
		std::string Put(std::span<const std::size_t> a_probes, Want a_want = Want::kAsIs)
		{
			if (frameCount.load() == nullptr) {
				frameCount = Game::FrameCount();
			}
			if (memory == 0) {
				memory = host->StubMemory(MEMORY);
				if (memory == 0) {
					host->Warn("EngineTrace: no memory near the game's code for the probes' stubs; nothing put in");
					return "no memory for stubs";
				}
				std::memcpy(reinterpret_cast<void*>(memory + SAVE_UNWIND_AT), Stub::SAVE_UNWIND.data(), Stub::SAVE_UNWIND.size());
				std::memcpy(reinterpret_cast<void*>(memory + WRAP_UNWIND_AT), Stub::WRAP_UNWIND.data(), Stub::WRAP_UNWIND.size());
				std::memcpy(reinterpret_cast<void*>(memory + TIMED_UNWIND_AT), Stub::TIMED_UNWIND.data(), Stub::TIMED_UNWIND.size());
				memoryUsed = HEADER;
			}
			recorder.MakeRing();

			std::vector<Patch> patches;
			std::size_t        refused = 0;
			for (const auto i : a_probes) {
				auto& state = states[i];
				const bool timed = a_want == Want::kTimed;
				if (state.in && (a_want == Want::kAsIs || state.timed == timed)) {
					continue;
				}
				if (i < COUNT && PROBES[i].kind == Kind::kMark) {
					state.in = true;
					continue;
				}
				Patch patch;
				if (auto why = Prepare(i, timed, patch); !why.empty()) {
					Refuse(i, std::move(why));
					++refused;
					continue;
				}
				patches.push_back(patch);
			}
			int     tries = 0;
			Outcome outcome{ Applied::kDone };
			while (!patches.empty()) {
				int round = 0;
				while (round++ < PATCH_TRIES && (outcome = Apply(patches)).applied == Applied::kBusy) {
					Sleep(1);
				}
				tries += round;
				if (outcome.applied == Applied::kChanged && outcome.busyPatch < patches.size()) {
					Refuse(patches[outcome.busyPatch].probe, "its bytes changed between the check and the patch (another plugin patching it meanwhile?)");
				} else if (outcome.applied == Applied::kBusy && outcome.busyPatch < patches.size()) {
					Refuse(patches[outcome.busyPatch].probe, std::format("a thread stayed inside its first instructions through {} tries", PATCH_TRIES));
				} else {
					break;
				}
				++refused;
				patches.erase(patches.begin() + static_cast<std::ptrdiff_t>(outcome.busyPatch));
				outcome = { Applied::kDone };
			}
			for (const auto& patch : patches) {
				auto& state = states[patch.probe];
				if (outcome.applied == Applied::kDone) {
					const bool wasIn = state.in;
					const bool timed = a_want == Want::kTimed;
					if (timed) {
						state.timedFrom = outcome.at;
					} else if (state.timed) {
						state.timedTo = outcome.at;
					}
					state.timed = timed;
					(timed ? state.timedStubUsed : state.stubUsed) = true;
					state.in = true;
					state.refused.clear();
					const auto i = patch.probe;
					if (wasIn) {
						host->Info(std::format("EngineTrace: {} {}", NameOf(i), timed ? "is timed from now on" : "is no longer timed"));
						continue;
					}
					std::string how;
					if (!state.stacked.empty()) {
						how = std::format(", stacked on {}", state.stacked);
					} else if (i >= COUNT || PROBES[i].kind == Kind::kEntry || PROBES[i].kind == Kind::kWrap) {
						how = std::format(", {} bytes moved", state.site.movedSize);
					} else if (PROBES[i].kind == Kind::kSlot) {
						how = std::format(", slot 0x{:X}", PROBES[i].at);
					}
					host->Info(std::format("EngineTrace: {} put in ({} {}{}{})", NameOf(i), KindOf(i), WhereOf(i), how, timed ? ", timed" : ""));
				} else {
					Refuse(patch.probe, outcome.applied == Applied::kBusy ? std::format("a thread of the game could not be stopped, or kept starting, through {} tries", PATCH_TRIES) :
					                                                        "its page could not be made writable, or the game's threads could not be listed");
					++refused;
				}
			}
			return std::format("patched={} refused={} tries={}", outcome.applied == Applied::kDone ? patches.size() : 0, refused, tries);
		}

		std::string StateOf(std::size_t a_i)
		{
			const auto& state = states[a_i];
			if (!state.refused.empty() && !state.in) {
				return "refused";
			}
			if (!state.in) {
				return "off";
			}
			return recorder.Selected(a_i) ? "on" : "idle";
		}

		std::string Status()
		{
			std::size_t in = 0, selected = 0, refused = 0, stacked = 0;
			for (std::size_t i = 0; i < Probed(); ++i) {
				in += states[i].in;
				selected += states[i].in && recorder.Selected(i);
				refused += !states[i].in && !states[i].refused.empty();
				stacked += states[i].in && !states[i].stacked.empty();
			}
			const auto ring = recorder.GetRing();
			return std::format("enginetrace={} selected={} in={} refused={} stacked={} of={} picked={} filter={} ring={}/{} dropped={} lost={} frame={}", recorder.on.load() ? "on" : "off",
				selected, in, refused, stacked, Probed(), picks.Count(), recorder.filter.Describe(), ring ? ring->Written() - ring->Dropped() : 0, ring ? ring->Capacity() : 0,
				ring ? ring->Dropped() : 0, ring ? ring->Lost() : 0, Frame32());
		}

		double TicksPerMicrosecond()
		{
			static const double ticks = [] {
				LARGE_INTEGER perSecond{};
				QueryPerformanceFrequency(&perSecond);
				return static_cast<double>(perSecond.QuadPart) / 1e6;
			}();
			return ticks;
		}

		std::string Dump()
		{
			const auto rows = recorder.Rows();
			const auto byProbe = RowsByProbe(rows);
			host->Info(std::format("EngineTrace: dump at frame {}: {}", Frame32(), Status()));
			for (std::size_t i = 0; i < Probed(); ++i) {
				host->Info(Line(NameOf(i), StateOf(i), recorder.Read(i), byProbe[i]));
			}
			for (const auto& line : PapyrusMarks::Lines(rows)) {
				host->Info(line);
			}
			std::vector<std::string> lines;
			lines.reserve(rows.size() + 1);
			const bool names = FormNames::On();
			lines.push_back(names ? std::format("{}{}", CSV_HEADER, CSV_NAME_COLUMN) : std::string{ CSV_HEADER });
			std::map<std::uint32_t, std::string> named;  // each form looked up once
			const auto nameOf = [&](const Row& a_row) -> std::string_view {
				if (a_row.tag == 0 || !FormNames::TagIsForm(a_row.probe)) {
					return {};
				}
				const auto [at, added] = named.try_emplace(a_row.tag);
				if (added) {
					at->second = CsvField(FormNames::Of(a_row.tag));
				}
				return at->second;
			};
			ListModules();
			const auto& map = *modules.load();
			std::uint64_t start = 0;  // the earliest time: rows are in the order they were claimed, not quite the clock's
			for (const auto& row : rows) {
				start = row.time != 0 && (start == 0 || row.time < start) ? row.time : start;
			}
			const auto perMicrosecond = TicksPerMicrosecond();
			for (const auto& row : rows) {
				const auto us = row.time == 0 ? 0 : static_cast<std::uint64_t>(static_cast<double>(row.time - start) / perMicrosecond);
				lines.push_back(CsvRow(row, PapyrusMarks::Csv(PapyrusMarks::NameOf(row, NameOf(row.probe))), us, map.Describe(row.caller)));
				if (names) {
					lines.back() += std::format(",{}", nameOf(row));
				}
			}
			const auto csvName = std::format("{}.csv", RECEIVER);  // beside the log, named as it is
			const bool written = host->WriteRows(csvName, lines);
			host->Info(written ? std::format("EngineTrace: {} ring rows written to {}", rows.size(), csvName) : std::format("EngineTrace: {} could not be written", csvName));
			host->Flush();
			return written ? std::format("dumped {} probes, {} ring rows -> {}", Probed(), rows.size(), csvName)
			               : std::format("dumped {} probes; the ring's {} rows not written ({} could not be opened)", Probed(), rows.size(), csvName);
		}

		std::vector<Word> Words(std::string_view a_args)
		{
			std::vector<Word> out;
			while (!a_args.empty()) {
				const auto start = a_args.find_first_not_of(' ');
				if (start == std::string_view::npos) {
					break;
				}
				a_args.remove_prefix(start);
				const auto end = a_args.find(' ');
				out.push_back({ a_args.substr(0, end), a_args });
				a_args.remove_prefix(end == std::string_view::npos ? a_args.size() : end);
			}
			return out;
		}

		// The local names file, read the first time a word isn't a probe's or the shipped table's name (Picks::LocalNames).
		void ReadLocalNames()
		{
			if (localRead) {
				return;
			}
			localRead = true;
			if (const auto text = host->ReadBeside(LocalNamesFile())) {
				localNames.Load(*text);
				host->Info(std::format("EngineTrace: {} names from {}", localNames.Size(), LocalNamesFile()));
			}
		}

		// A probe a word names: a built-in one, a picked one (by its name or ID), or, with a_pick, a function newly picked
		// by Address Library ID or name (Picks::Resolve). Nothing, and a_why says why, else.
		std::optional<std::size_t> FindProbe(std::string_view a_word, bool a_pick, std::string& a_why)
		{
			if (const auto i = Probes::Find(a_word); i < COUNT) {
				return i;
			}
			if (const auto k = picks.FindName(a_word)) {
				return COUNT + *k;
			}
			if (const auto id = Names::ParseId(a_word.starts_with("ID_") ? a_word.substr(3) : a_word)) {
				if (const auto k = picks.FindId(*id)) {
					return COUNT + *k;
				}
			}
			if (!a_pick) {
				a_why = std::format("no probe {} (enginetrace list)", a_word);
				return std::nullopt;
			}
			ReadLocalNames();
			const auto resolved = Picks::Resolve(a_word, Names::COMMONLIB, localNames, LocalNamesFile());
			if (!resolved.error.empty()) {
				a_why = resolved.error;
				return std::nullopt;
			}
			if (resolved.builtin < COUNT) {
				return resolved.builtin;
			}
			const auto id = *resolved.id;
			if (const auto k = picks.FindId(id)) {
				return COUNT + *k;
			}
			const auto rva = Game::OffsetOf(id);
			if (!rva) {
				a_why = std::format("ID {} is not in the Address Library", id);
				return std::nullopt;
			}
			// The function a built-in entry probe already covers: that probe (one patch per place).
			for (std::size_t i = 0; i < COUNT; ++i) {
				if (PROBES[i].kind == Kind::kEntry && PROBES[i].rva == *rva) {
					return i;
				}
			}
			for (std::size_t k = 0; k < picks.Count(); ++k) {
				if (picks.At(k).rva == *rva) {
					return COUNT + k;
				}
			}
			const auto k = picks.Add({ .id = id, .rva = *rva, .name = resolved.name, .source = resolved.source });
			if (!k) {
				a_why = std::format("no room for another picked probe ({} at most)", Probes::MAX_PICKED);
				return std::nullopt;
			}
			host->Info(std::format("EngineTrace: {} picked: id={} +{:X}{}", resolved.name, id, *rva, resolved.source.empty() ? std::string{} : std::format(" (name from {})", resolved.source)));
			return COUNT + *k;
		}

		std::optional<std::vector<std::size_t>> ProbeList(std::string_view a_text, bool a_pick, std::string& a_error)
		{
			std::string bad;
			auto        list = ParseProbes(
                a_text, Probed(), [&](std::string_view a_word, std::string& a_why) { return FindProbe(a_word, a_pick, a_why); }, &bad);
			if (!list) {
				a_error = bad.empty() ? "error: no probe named" : std::format("error: {}", bad);
			}
			return list;
		}

		std::uint16_t Index(std::string_view a_name, std::string& a_error)
		{
			std::string why;
			const auto  i = FindProbe(a_name, false, why);
			if (!i && a_error.empty()) {
				a_error = std::format("error: {}", why);
			}
			return static_cast<std::uint16_t>(i.value_or(CAPACITY));
		}

		std::string On(std::string_view a_list)
		{
			std::string error;
			const auto  list = ProbeList(a_list.empty() ? std::string_view{ "all" } : a_list, true, error);
			if (!list) {
				return error;
			}
			const auto put = Put(*list);
			for (const auto i : *list) {
				recorder.Select(i, states[i].in);
			}
			ListModules();  // a crash names whose code by the list there is
			recorder.on.store(1);
			nextStatus = std::chrono::steady_clock::now() + STATUS_EVERY;
			host->Info(std::format("EngineTrace: recording ({}; {})", put, Status()));
			return std::format("{} {}", put, Status());
		}

		// `list`: each probe's name, kind, ID and place, and state; why a refused one was, and whose hook a stacked one is on.
		std::string List()
		{
			std::string out;
			for (std::size_t i = 0; i < Probed(); ++i) {
				const auto& state = states[i];
				std::string note;
				if (!state.in && !state.refused.empty()) {
					note = std::format(" ({})", state.refused);
				} else if (state.in && !state.stacked.empty()) {
					note = std::format(" (stacked on {})", state.stacked);
				}
				out += std::format("{}{} {} {} {}{}{}{}", out.empty() ? "" : "; ", NameOf(i), KindOf(i), WhereOf(i), StateOf(i), note, recorder.Ordered(i) ? " ordered" : "",
					state.timed ? " timed" : "");
			}
			return out;
		}

		// What the pieces see of all this (Piece.h).
		class CoreForPieces final : public Core
		{
		public:
			Host&            GetHost() override { return *host; }
			Recorder&        GetRecorder() override { return recorder; }
			const ModuleMap& Modules() override
			{
				ListModules();
				return *modules.load();
			}
			std::uint32_t    Frame() override { return Frame32(); }
			std::uint32_t    MainThread() override { return mainThread.load(); }
			double           TicksPerMicrosecond() override { return Trace::TicksPerMicrosecond(); }
			std::size_t      Probed() override { return Trace::Probed(); }
			std::string_view NameOf(std::size_t a_probe) override { return Trace::NameOf(a_probe); }
			std::string      StateOf(std::size_t a_probe) override { return Trace::StateOf(a_probe); }
			std::string      WhereOf(std::size_t a_probe) override { return Trace::WhereOf(a_probe); }
			std::string      StackedOn(std::size_t a_probe) override { return states[a_probe].in ? states[a_probe].stacked : std::string{}; }

			const Decode::Image& GameImage() override { return Trace::GameImage(); }

			std::string_view NameOfId(std::uint32_t a_id) override
			{
				ReadLocalNames();
				const auto shipped = Names::NameIn(Names::COMMONLIB, a_id);
				return shipped.empty() ? localNames.NameOf(a_id) : shipped;
			}
			std::string FunctionAt(std::uint32_t a_rva) override
			{
				const auto id = Game::IdAt(a_rva);
				if (!id) {
					return {};
				}
				const auto name = NameOfId(*id);
				return name.empty() ? std::format("ID {}", *id) : std::format("ID {} {}", *id, name);
			}
			bool DataReady() override { return dataReady.load(); }

			std::optional<std::vector<std::size_t>> ProbeList(std::string_view a_text, bool a_pick, std::string& a_error) override
			{
				return Trace::ProbeList(a_text, a_pick, a_error);
			}

			GameMemory GetGameMemory() override
			{
				const auto& image = GameImage();
				const auto  nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(image.base + reinterpret_cast<const IMAGE_DOS_HEADER*>(image.base)->e_lfanew);
				GameMemory  out;
				out.image = image;
				out.sections = ImageSections(image, nt);
				out.loaderTables = LoaderTables(image, nt);
				out.code = CodeOutside(image);
				out.read = ReadMemory;
				out.stubs = { memory, memory != 0 ? memory + MEMORY : 0 };
				out.self = reinterpret_cast<std::uintptr_t>(&Record);
				for (const auto& state : states) {
					if (state.in && state.site.at != 0) {
						out.placed.push_back({ state.site.at, state.site.stacked.empty() ? 0 : state.site.next });
					}
				}
				return out;
			}
		};
		CoreForPieces core;

		// The pieces' command words, each a file of its own (docs/PIECES.md).
		struct Piece
		{
			std::string_view verb;
			std::string (*run)(Core&, std::span<const Word>);
		};
		constexpr std::array PIECES{
			Piece{ "time", Timing::Command },
			Piece{ "threads", Threads::Command },
			Piece{ "callers", Callers::Command },
			Piece{ "names", FormNames::Command },
			Piece{ "hooks", Hooks::Command },
			Piece{ "report", [](Core& a_core, std::span<const Word> a_words) { return Report::Command(a_core, a_words, Report::Fill); } },
			Piece{ "timeline", Timeline::Command },
			Piece{ "ran", Coverage::Command },
		};

		constexpr std::string_view USAGE =
			"error: usage: enginetrace [status] | on [probe, ID or name,...|all] | off | dump | clear | list | only <formid>|players|all | ring <probe,...|all|default|none> | "
			"order <a> <b> [same] | between <span> <probe,...> | time [probe,...|off] | threads | callers | names | hooks | report | timeline | ran";
	}

	void Init(Host& a_host, std::uint32_t a_mainThread)
	{
		host = &a_host;
		mainThread = a_mainThread;
		LARGE_INTEGER perSecond{};
		QueryPerformanceFrequency(&perSecond);
		ticksPerSecond = static_cast<std::uint64_t>(perSecond.QuadPart);
		ListModules();
	}

	void SetDataReady() { dataReady = true; }

	void Tick()
	{
		if (host) {
			Threads::Tick(core);  // recording or not: a break may be from just before `off`
		}
		// For a crash with nothing recorded: the plugins loaded after this one are in by the first frame.
		if (!ticked && host) {
			ticked = true;
			ListModules();
		}
		if (recorder.on.load(std::memory_order_relaxed) == 0 || !host) {
			return;
		}
		const auto now = std::chrono::steady_clock::now();
		if (now < nextStatus) {
			return;
		}
		nextStatus = now + STATUS_EVERY;
		ListModules();
		std::string calls;
		for (std::size_t i = 0; i < Probed(); ++i) {
			if (states[i].in && recorder.Selected(i)) {
				calls += std::format(" {}={}", NameOf(i), recorder.Read(i).calls);
			}
		}
		// The ring's losses too, so a long scene's log shows them climbing (a busy probe in the ring writes rows over in
		// seconds, and every `order` and `between` over them is then unproven).
		const auto ring = recorder.GetRing();
		host->Info(std::format("EngineTrace: on at frame {}, filter {}, dropped={} lost={}, calls:{}", Frame32(), recorder.filter.Describe(), ring ? ring->Dropped() : 0,
			ring ? ring->Lost() : 0, calls));
	}

	CrashFacts Facts() noexcept
	{
		const auto ring = recorder.GetRing();
		return { .recording = recorder.on.load(std::memory_order_relaxed) != 0,
			.frame = Frame32(),
			.rows = ring ? ring->Written() : 0,
			.dropped = ring ? ring->Dropped() : 0,
			.stubs = memory,
			.stubsSize = memory != 0 ? MEMORY : 0,
			.ring = ring,
			.modules = modules.load(std::memory_order_acquire),
			.ticksPerSecond = ticksPerSecond.load(std::memory_order_relaxed) };
	}

	std::string_view CrashNameOf(std::size_t a_probe) noexcept { return NameOf(a_probe); }

	bool WantsPlayers()
	{
		return recorder.on.load(std::memory_order_relaxed) != 0 && recorder.filter.PlayersOn();
	}

	void SetPlayers(std::span<const std::uint32_t> a_formIds)
	{
		recorder.filter.SetPlayers(a_formIds);
	}

	void Mark(MarkId a_mark, std::uint32_t a_tag, std::uint32_t a_extra)
	{
		if (recorder.on.load(std::memory_order_relaxed) == 0) {
			return;
		}
		const auto probe = Probes::FindMark(static_cast<std::uint32_t>(a_mark));
		if (probe >= COUNT) {
			return;  // a mark this game's table hasn't: COUNT is the first picked probe's number, not this one's
		}
		const auto thread = static_cast<std::uint32_t>(GetCurrentThreadId());
		const bool main = thread == mainThread.load(std::memory_order_relaxed);
		const auto time = Ticks();
		NoteThread(probe, thread, main, a_tag, 0, time);
		recorder.Record(probe, Frame32(), thread, main, a_tag, a_extra, time);
	}

	void OnMessage(std::uint32_t a_type, const void* a_data, std::uint32_t a_length)
	{
		if (const auto message = ReadMark(a_type, a_data, a_length)) {
			Mark(static_cast<MarkId>(message->mark), message->tag, message->extra);
		}
	}

	std::string Command(std::string_view a_args)
	{
		if (!host) {
			return "error: the trace has no host (Trace::Init)";
		}
		const auto words = Words(a_args);
		const auto verb = words.empty() ? std::string_view{ "status" } : words[0].text;
		const auto rest = [&](std::size_t a_from) { return words.size() > a_from ? words[a_from].rest : std::string_view{}; };
		// While the coverage marks are in, a function's first byte is an int3: a probe would keep it as the function's own,
		// and a look for changed code would find every function changed.
		if (Coverage::MarksIn() && (verb == "on" || verb == "time" || verb == "hooks" || verb == "report")) {
			return "error: not while ran has its marks in the game's code (enginetrace ran stop)";
		}
		for (const auto& piece : PIECES) {
			if (verb == piece.verb) {
				return piece.run(core, words);
			}
		}
		if (verb == "status" && words.size() <= 1) {
			return Status();
		}
		if (verb == "on") {
			return On(rest(1));
		}
		if (verb == "off" && words.size() == 1) {
			recorder.on.store(0);
			if (host) {
				host->Info(std::format("EngineTrace: recording off ({})", Status()));
			}
			return Status();
		}
		if (verb == "dump" && words.size() == 1) {
			return Dump();
		}
		if (verb == "clear" && words.size() == 1) {
			recorder.Clear();
			Threads::Clear(Ticks());
			return Status();
		}
		if (verb == "list" && words.size() == 1) {
			return List();
		}
		if (verb == "only" && words.size() == 2) {
			if (words[1].text == "all") {
				recorder.filter.All();
			} else if (words[1].text == "players") {
				recorder.filter.Players();
			} else if (const auto id = ParseFormId(words[1].text)) {
				recorder.filter.Only(*id);
			} else {
				return "error: usage: enginetrace only <formid>|players|all";
			}
			return Status();
		}
		if (verb == "ring" && words.size() >= 2) {
			if (words.size() == 2 && (words[1].text == "default" || words[1].text == "none")) {
				for (std::size_t i = 0; i < Probed(); ++i) {
					recorder.Order(i, words[1].text == "default" && i < COUNT && PROBES[i].ordered);
				}
			} else {
				std::string error;
				const auto  list = ProbeList(rest(1), false, error);
				if (!list) {
					return error;
				}
				for (const auto i : *list) {
					recorder.Order(i, true);
				}
			}
			return Status();
		}
		if (verb == "order" && (words.size() == 3 || (words.size() == 4 && words[3].text == "same"))) {
			std::string error;
			const auto  a = Index(words[1].text, error);
			const auto  b = Index(words[2].text, error);
			if (!error.empty()) {
				return error;
			}
			const auto taken = recorder.Take();
			const bool same = words.size() == 4;
			return Trace::Describe(Order(taken.rows, a, b, same), words[1].text, words[2].text, same, taken.evidence);
		}
		if (verb == "between" && words.size() >= 3) {
			std::string error;
			const auto  span = Index(words[1].text, error);
			const auto  inside = ProbeList(rest(2), false, error);
			if (!error.empty() || !inside) {
				return error;
			}
			const bool timed = span < CAPACITY && states[span].timed;
			if (!timed && (span >= COUNT || (PROBES[span].kind != Kind::kWrap && !(PROBES[span].kind == Kind::kMark && PROBES[span].mark == MarkId::kFrame)))) {
				constexpr bool frameMark = Probes::MarkIn(PROBES, MarkId::kFrame) < COUNT;
				return std::format("error: {} has no begin and end rows ({}, or one timed with enginetrace time)", words[1].text, frameMark ? "a wrap probe, f4mp_frame" : "a wrap probe");
			}
			auto taken = recorder.Take();
			if (timed) {  // its rows from before it was timed are no pairs
				std::erase_if(taken.rows, [&](const Row& a_row) { return a_row.probe == span && a_row.time < states[span].timedFrom; });
			}
			const auto between = Inside(taken.rows, span, *inside);
			return Trace::Describe(between, words[1].text, between.firstProbe ? NameOf(*between.firstProbe) : std::string_view{}, taken.evidence);
		}
		return std::string{ USAGE };
	}

	std::vector<Timing::Window> Timing::Windows()
	{
		std::vector<Window> out;
		for (std::size_t i = 0; i < Probed(); ++i) {
			const auto& state = states[i];
			const auto  probe = static_cast<std::uint16_t>(i);
			if (state.timedFrom != 0) {
				Window window{ .probe = probe, .from = state.timedFrom };
				if (!state.timed) {
					window.to = state.timedTo;
				}
				out.push_back(window);
			} else if (state.in && i < COUNT && PROBES[i].kind == Kind::kWrap) {
				out.push_back({ .probe = probe });
			} else if (state.in && i < COUNT && PROBES[i].kind == Kind::kMark && PROBES[i].mark == MarkId::kFrame) {
				out.push_back({ .probe = probe, .sameTag = false });
			}
		}
		return out;
	}

	bool Timing::Timed(std::size_t a_probe)
	{
		return a_probe < CAPACITY && states[a_probe].in && (states[a_probe].timed || (a_probe < COUNT && PROBES[a_probe].kind == Kind::kWrap));
	}

	std::string Timing::Start(std::span<const std::size_t> a_probes)
	{
		// A wrap and the frame mark have both rows already: put in as `on` does. Another mark is a point in time.
		std::vector<std::size_t> stubs, asTheyAre;
		std::string              refused;
		std::size_t              refusals = 0, works = 0;
		const auto               refuse = [&](std::size_t a_i, std::string_view a_why) {
            ++refusals;
            refused += std::format("; {} refused: {}", NameOf(a_i), a_why);
		};
		for (const auto i : a_probes) {
			if (i < COUNT && PROBES[i].kind == Kind::kMark && PROBES[i].mark != MarkId::kFrame) {
				refuse(i, "a mark is one point, with no return to time");
			} else if (i < COUNT && (PROBES[i].kind == Kind::kMark || PROBES[i].kind == Kind::kWrap)) {
				asTheyAre.push_back(i);
			} else {
				stubs.push_back(i);
			}
		}
		std::string failed;  // a whole failure's words (no memory for stubs)
		if (!asTheyAre.empty()) {
			failed = Put(asTheyAre);
		}
		if (!stubs.empty()) {
			for (const auto i : stubs) {
				if (!states[i].timed) {
					states[i].orderedBefore = recorder.Ordered(i);
				}
			}
			failed = Put(stubs, Want::kTimed);
		}
		const auto use = [&](std::size_t a_i, bool a_ok) {
			if (!a_ok) {
				refuse(a_i, states[a_i].refused.empty() ? std::string_view{ failed } : std::string_view{ states[a_i].refused });
				return;
			}
			++works;
			recorder.Select(a_i, true);
			recorder.Order(a_i, true);
		};
		for (const auto i : asTheyAre) {
			use(i, states[i].in);
		}
		for (const auto i : stubs) {
			use(i, states[i].timed);
		}
		if (works == 0) {
			return std::format("error: nothing timed{}", refused);
		}
		recorder.on.store(1);
		nextStatus = std::chrono::steady_clock::now() + STATUS_EVERY;
		host->Info(std::format("EngineTrace: timing {} probes ({})", works, Status()));
		return std::format("timed={} refused={} {}{}", works, refusals, Status(), refused);
	}

	std::string Timing::Stop()
	{
		std::vector<std::size_t> list;
		for (std::size_t i = 0; i < Probed(); ++i) {
			if (states[i].timed) {
				list.push_back(i);
			}
		}
		if (!list.empty()) {
			Put(list, Want::kPlain);
		}
		std::string still;
		std::size_t left = 0;
		for (const auto i : list) {
			if (states[i].timed) {
				++left;
				still += std::format("; {} is still timed: {}", NameOf(i), states[i].refused);
			} else {
				recorder.Order(i, states[i].orderedBefore);
			}
		}
		return std::format("untimed={} left={} {}{}", list.size() - left, left, Status(), still);
	}
}
