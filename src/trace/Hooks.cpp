#include "trace/Hooks.h"

#include "trace/Decode.h"
#include "trace/Host.h"
#include "trace/Mark.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <format>
#include <optional>
#include <utility>

namespace Trace::Hooks
{
	namespace
	{
		using Decode::Range;

		constexpr std::string_view NOBODY = "memory no module owns";
		constexpr std::size_t      LOG_LINES = 40;    // a longer list goes to a file
		constexpr std::size_t      REPLY_LINES = 8;   // the console holds little

		template <class T>
		T Get(const std::uint8_t* a_at)
		{
			T value{};
			std::memcpy(&value, a_at, sizeof(value));
			return value;
		}

		// Where a rel32 at a_at + a_length - 4 leads.
		std::uint64_t Relative(std::uint64_t a_at, std::size_t a_length, const std::uint8_t* a_disp)
		{
			return a_at + a_length + static_cast<std::uint64_t>(static_cast<std::int64_t>(Get<std::int32_t>(a_disp)));
		}

		// A call or a jump by its bytes alone: whether an instruction starts there is not known yet.
		struct Candidate
		{
			std::uint32_t at = 0;
			std::uint8_t  length = 0;
			std::uint64_t target = 0;
		};

		// One function's code, followed as the processor would (Decode.cpp's IntoMoved does the same for a probe): which
		// bytes start an instruction. What its start reaches is marked first, and nothing found later may start inside it,
		// so an operand or a table that happens to hold a call's bytes is not taken for one.
		class Walk
		{
		public:
			Walk(const GameMemory& a_memory, std::vector<Range> a_ranges) :
				memory(a_memory), ranges(std::move(a_ranges))
			{
				for (const auto& r : ranges) {
					marks.emplace_back(r.end - r.begin, kUnknown);
				}
			}

			// a_hook: how long a hook's jump at the function's start is, or 0. The walk alone can't tell `mov rax, imm64; jmp rax`
			// from the function's own indirect jump.
			void Follow(std::size_t a_hook)
			{
				std::vector<std::uint32_t> work;
				for (const auto& r : ranges) {
					work.push_back(r.begin);
				}
				std::ranges::reverse(work);  // the function's own start first
				Run(work);
				if (a_hook != 0) {
					left.push_back(ranges[0].begin + static_cast<std::uint32_t>(a_hook));
				}

				// A switch's targets: its table of RVAs is in the function's range, 4-aligned.
				for (const auto& r : ranges) {
					const auto bytes = memory.image.Bytes(r.begin, r.end - r.begin);
					for (std::size_t i = (4 - (r.begin & 3)) & 3; i + 4 <= bytes.size(); i += 4) {
						const auto value = Get<std::uint32_t>(bytes.data() + i);
						if (const auto mark = MarkAt(value); mark && *mark == kUnknown) {
							work.push_back(value);
						}
					}
				}
				Run(work);

				// What follows a hook's jump was reached through the instructions it covers.
				for (std::size_t i = 0; i < left.size(); ++i) {
					if (const auto from = After(left[i])) {
						work.push_back(*from);
						Run(work);
					}
				}
			}

			// Whether an instruction that ends where a_candidate does, and leads where it does, starts at it (or at a
			// prefix before it). Its start, if so.
			[[nodiscard]] std::optional<std::uint32_t> Holds(const Candidate& a_candidate, bool& a_call) const
			{
				for (std::uint32_t before = 0; before <= 2 && before <= a_candidate.at; ++before) {
					const auto at = a_candidate.at - before;
					const auto mark = MarkAt(at);
					if (!mark || *mark != kStart) {
						continue;
					}
					const auto ins = At(at);
					if (!ins || !ins->branch || at + ins->length != a_candidate.at + a_candidate.length) {
						return std::nullopt;
					}
					a_call = ins->call;
					return at;
				}
				return std::nullopt;
			}

		private:
			enum Mark : std::uint8_t
			{
				kUnknown,
				kStart,   // an instruction starts here
				kInside,  // and goes on here
			};

			const Range* RangeOf(std::uint32_t a_rva) const
			{
				for (const auto& r : ranges) {
					if (a_rva >= r.begin && a_rva < r.end) {
						return &r;
					}
				}
				return nullptr;
			}

			std::optional<std::uint8_t> MarkAt(std::uint32_t a_rva) const
			{
				const auto r = RangeOf(a_rva);
				return r ? std::optional{ marks[static_cast<std::size_t>(r - ranges.data())][a_rva - r->begin] } : std::nullopt;
			}

			std::optional<Decode::Instruction> At(std::uint32_t a_rva) const
			{
				const auto r = RangeOf(a_rva);
				if (!r) {
					return std::nullopt;
				}
				return Decode::DecodeOne(memory.image.Bytes(a_rva, (std::min)(std::size_t{ 15 }, static_cast<std::size_t>(r->end - a_rva))), memory.image.Address(a_rva));
			}

			void Run(std::vector<std::uint32_t>& a_work)
			{
				const auto base = memory.image.Address(0);
				while (!a_work.empty()) {
					auto rva = a_work.back();
					a_work.pop_back();
					for (;;) {
						const auto r = RangeOf(rva);
						const auto ins = r ? At(rva) : std::nullopt;
						if (!ins) {
							break;
						}
						const auto own = std::span{ marks[static_cast<std::size_t>(r - ranges.data())] }.subspan(rva - r->begin, ins->length);
						if (std::ranges::any_of(own, [](std::uint8_t a_mark) { return a_mark != kUnknown; })) {
							break;
						}
						std::ranges::fill(own, std::uint8_t{ kInside });
						own[0] = kStart;
						const auto next = rva + ins->length;
						if (ins->ret || ins->interrupt) {
							break;
						}
						if (ins->branch && !ins->call) {
							const bool out = ins->target && (*ins->target < base || *ins->target - base >= memory.image.size);
							if (ins->target && !out && ins->ripDisp == 0) {
								a_work.push_back(static_cast<std::uint32_t>(*ins->target - base));
							}
							if (ins->jump && out) {
								left.push_back(next);
							}
							if (ins->jump || !ins->target) {
								break;
							}
						}
						rva = next;
					}
				}
			}

			// Where the function's instructions go on after a hook's jump that ends at a_rva. The jump may have covered part
			// of an instruction, whose rest is still there. x64 code read from a wrong byte falls into step with the right
			// reading within a few instructions, so the byte most readings pass through is a true start, and the first
			// reading to pass through it is the answer.
			std::optional<std::uint32_t> After(std::uint32_t a_rva) const
			{
				constexpr std::size_t         WINDOW = 96;
				constexpr std::size_t         READINGS = 15;  // the longest instruction
				std::array<unsigned, WINDOW>  passes{};
				std::array<std::array<bool, WINDOW>, READINGS> through{};
				if (!RangeOf(a_rva)) {
					return std::nullopt;
				}
				for (std::size_t k = 0; k < READINGS; ++k) {
					for (auto at = k; at < WINDOW;) {
						const auto ins = At(a_rva + static_cast<std::uint32_t>(at));
						if (!ins) {
							break;
						}
						++passes[at];
						through[k][at] = true;
						if (ins->ret || ins->jump) {
							break;
						}
						at += ins->length;
					}
				}
				const auto most = static_cast<std::size_t>(std::ranges::max_element(passes) - passes.begin());
				for (std::size_t k = 0; k < READINGS; ++k) {
					if (through[k][most]) {
						return a_rva + static_cast<std::uint32_t>(k);
					}
				}
				return std::nullopt;
			}

			const GameMemory&                      memory;
			std::vector<Range>                     ranges;  // the function's own first, then its chained parts
			std::vector<std::vector<std::uint8_t>> marks;   // by range, by byte
			std::vector<std::uint32_t>             left;    // where a jump out of the exe ends
		};

		class Scanner
		{
		public:
			Scanner(const GameMemory& a_memory, const ModuleMap& a_modules) :
				memory(a_memory), image(a_memory.image), modules(a_modules), base(a_memory.image.Address(0)), self(a_modules.Find(a_memory.self))
			{}

			Found Run()
			{
				if (!image.base) {
					return {};
				}
				found.functions = image.functions.size() - (std::min)(image.parts.size(), image.functions.size());
				Starts();
				Insides();
				Slots();
				std::ranges::sort(found.changes, {}, &Change::place);
				return std::move(found);
			}

		private:
			struct Start
			{
				std::uint32_t at = 0;
				std::size_t   length = 0;  // of the hook's jump
			};

			bool InImage(std::uint64_t a_address) const { return a_address >= base && a_address - base < image.size; }

			// Whether an RVA is in one of the exe's code sections.
			bool InCode(std::uint64_t a_rva) const
			{
				return std::ranges::any_of(memory.sections, [&](const Section& a_section) { return a_section.code && a_rva >= a_section.range.begin && a_rva < a_section.range.end; });
			}

			// Whether an address is executable memory outside the exe: the one thing every hook leads to, and a stray four
			// bytes hardly ever do, so it is asked before anything is decoded.
			bool CodeOutside(std::uint64_t a_address) const
			{
				if (memory.code.empty() || a_address < memory.code.front().begin || a_address >= memory.code.back().end) {
					return false;
				}
				const auto after = std::ranges::upper_bound(memory.code, a_address, {}, &CodeRange::begin);
				return after != memory.code.begin() && a_address < std::prev(after)->end;
			}

			// Where the pointer at a_slot leads, when a hook put it there: one outside the exe, or in its code (the padding
			// between functions). The compiler's own calls through a pointer read the exe's data: the imports, and the
			// function pointers the game looked up itself.
			std::optional<std::uint64_t> HookPointer(std::uint64_t a_slot) const
			{
				if (InImage(a_slot) && !InCode(a_slot - base)) {
					return std::nullopt;
				}
				std::array<std::uint8_t, 8> pointer{};
				if (!memory.read || !memory.read(static_cast<std::uintptr_t>(a_slot), pointer)) {
					return std::nullopt;
				}
				return Get<std::uint64_t>(pointer.data());
			}

			void Add(Change a_change)
			{
				if (a_change.target >= memory.stubs.begin && a_change.target < memory.stubs.end) {
					const auto at = std::ranges::find(memory.placed, static_cast<std::uintptr_t>(base + a_change.place), &Placed::at);
					if (at == memory.placed.end() || at->under == 0) {
						++found.own;
						return;
					}
					a_change.target = at->under;
					a_change.under = true;
				}
				a_change.code = Decode::Follow(a_change.target, memory.read, [&](std::uint64_t a_at) { return modules.Find(a_at) != nullptr; });
				const auto module = modules.Find(a_change.code);
				if (module && module == self) {
					++found.own;  // the plugin's call in the game's frame
					return;
				}
				if (module && !module->game) {
					a_change.owner = module->Name();
				}
				a_change.goes = modules.Describe(a_change.code);
				found.changes.push_back(std::move(a_change));
			}

			// The functions' first instructions. A jump there is an instruction for sure, so it needs no code at its end:
			// one that leads to memory since freed is listed too.
			void Starts()
			{
				for (const auto& f : image.functions) {
					const auto bytes = image.Bytes(f.begin, 13);
					if (bytes.empty() || !InCode(f.begin)) {
						continue;
					}
					std::uint64_t target = 0;
					std::size_t   length = 0;
					if (bytes[0] == 0xE9) {
						target = Relative(base + f.begin, 5, bytes.data() + 1);
						length = 5;
					} else if (bytes[0] == 0xFF && bytes[1] == 0x25) {
						target = HookPointer(Relative(base + f.begin, 6, bytes.data() + 2)).value_or(0);
						length = 6;
					} else if ((bytes[0] == 0x48 && bytes[1] == 0xB8) || (bytes[0] == 0x49 && bytes[1] == 0xBB)) {
						target = Decode::JumpTarget(bytes, base + f.begin, memory.read).value_or(0);
						length = bytes[0] == 0x48 ? 12 : 13;
					}
					if (target == 0 || InImage(target) || !Decode::FunctionAt(image, f.begin)) {
						continue;
					}
					starts.push_back({ f.begin, length });
					Add({ .kind = Kind::kFunction, .place = f.begin, .function = f.begin, .target = target });
				}
			}

			// Every place in the exe's code whose bytes read as a call or a jump to code outside it.
			std::vector<Candidate> Candidates() const
			{
				std::vector<Candidate> out;
				for (const auto& section : memory.sections) {
					const auto bytes = section.code ? image.Bytes(section.range.begin, section.range.end - section.range.begin) : std::span<const std::uint8_t>{};
					if (bytes.size() < 6) {
						continue;
					}
					const auto* const p = bytes.data();
					const auto        begin = base + section.range.begin;
					for (std::size_t i = 0; i + 5 <= bytes.size(); ++i) {
						const auto b = p[i];
						if ((b & 0xFE) == 0xE8) {
							const auto target = Relative(begin + i, 5, p + i + 1);
							if (!InImage(target) && CodeOutside(target)) {
								out.push_back({ section.range.begin + static_cast<std::uint32_t>(i), 5, target });
							}
						} else if (b == 0xFF && (p[i + 1] == 0x15 || p[i + 1] == 0x25) && i + 6 <= bytes.size()) {
							const auto target = HookPointer(Relative(begin + i, 6, p + i + 2));
							if (target && !InImage(*target) && CodeOutside(*target)) {
								out.push_back({ section.range.begin + static_cast<std::uint32_t>(i), 6, *target });
							}
						}
					}
				}
				return out;
			}

			// The function an address is in, its own range first and then its chained parts.
			std::vector<Range> FunctionOf(std::uint32_t a_rva) const
			{
				const auto after = std::ranges::upper_bound(image.functions, a_rva, {}, &Decode::Function::begin);
				if (after == image.functions.begin() || a_rva >= std::prev(after)->end) {
					return {};
				}
				const auto& entry = *std::prev(after);
				auto        whole = Decode::FunctionAt(image, entry.begin);
				if (!whole) {
					const auto part = std::ranges::find(image.parts, entry.begin, [](const Decode::Part& a_part) { return a_part.range.begin; });
					if (part != image.parts.end()) {
						whole = Decode::FunctionAt(image, part->root);
					}
				}
				if (!whole) {
					return { Range{ entry.begin, entry.end } };
				}
				std::vector<Range> out{ *whole };
				for (const auto& part : Decode::PartsOf(image, whole->begin)) {
					if (part.end > part.begin) {
						out.push_back(part);
					}
				}
				std::erase_if(out, [&](const Range& a_range) { return image.Bytes(a_range.begin, a_range.end - a_range.begin).empty(); });
				return out;
			}

			void Insides()
			{
				std::vector<std::pair<std::vector<Range>, std::vector<Candidate>>> functions;
				for (const auto& candidate : Candidates()) {
					if (std::ranges::binary_search(starts, candidate.at, {}, &Start::at)) {
						continue;  // the function's start, listed as that
					}
					// Candidates come in order, so a function's follow each other, but for its chained parts': those are
					// walked with the whole function again.
					if (!functions.empty() && std::ranges::any_of(functions.back().first, [&](const Range& a_range) { return candidate.at >= a_range.begin && candidate.at < a_range.end; })) {
						functions.back().second.push_back(candidate);
						continue;
					}
					auto ranges = FunctionOf(candidate.at);
					if (ranges.empty()) {
						++found.unproven;
						continue;
					}
					functions.push_back({ std::move(ranges), { candidate } });
				}
				for (const auto& [ranges, candidates] : functions) {
					const auto function = ranges[0].begin;
					const auto start = std::ranges::lower_bound(starts, function, {}, &Start::at);
					Walk       walk{ memory, ranges };
					walk.Follow(start != starts.end() && start->at == function ? start->length : 0);
					for (const auto& candidate : candidates) {
						bool       call = false;
						const auto at = walk.Holds(candidate, call);
						if (!at) {
							++found.unproven;
							continue;
						}
						Add({ .kind = call ? Kind::kCall : Kind::kJump, .place = *at, .function = function, .target = candidate.target });
					}
				}
			}

			// Whether the pointer before a table is a vtable's: to the class's RTTICompleteObjectLocator, which has 1 as its
			// signature and holds its own RVA.
			bool IsVtable(std::uint32_t a_table) const
			{
				const auto before = a_table >= 8 ? image.Bytes(a_table - 8, 8) : std::span<const std::uint8_t>{};
				if (before.empty()) {
					return false;
				}
				const auto locator = Get<std::uint64_t>(before.data());
				if (!InImage(locator)) {
					return false;
				}
				const auto rva = static_cast<std::uint32_t>(locator - base);
				const auto bytes = image.Bytes(rva, 24);
				return !bytes.empty() && Get<std::uint32_t>(bytes.data()) == 1 && Get<std::uint32_t>(bytes.data() + 20) == rva;
			}

			// Runs of pointers to code in the exe's constant data. The compiler writes only pointers into the exe there,
			// so one that leads out was put in since. The loader's tables end a run: theirs do lead out.
			void Slots()
			{
				struct Out
				{
					std::uint32_t at = 0;
					std::uint64_t target = 0;
				};
				std::vector<Out> out;
				auto             tables = memory.loaderTables;
				std::ranges::sort(tables, {}, &Range::begin);
				for (const auto& section : memory.sections) {
					if (!section.constant || section.code) {
						continue;
					}
					std::uint32_t start = 0;
					std::size_t   game = 0;
					std::uint32_t loader = 0;  // the end of the loader's tables that begin before here
					auto          table = tables.begin();
					const auto    end = [&] {
						if (!out.empty()) {
							// Without a vtable's mark, most of the table must still be the game's: a list of another
							// DLL's functions is not a change.
							const bool vtable = IsVtable(start);
							if (vtable || (game >= 2 && game > out.size())) {
								for (const auto& o : out) {
									Add({ .kind = Kind::kSlot, .place = o.at, .function = start, .index = (o.at - start) / 8, .vtable = vtable, .target = o.target });
								}
							}
							out.clear();
						}
						game = 0;
					};
					const auto  first = (section.range.begin + 7) & ~std::uint32_t{ 7 };
					const auto  bytes = first < section.range.end ? image.Bytes(first, section.range.end - first) : std::span<const std::uint8_t>{};
					for (std::size_t i = 0; i + 8 <= bytes.size(); i += 8) {
						const auto value = Get<std::uint64_t>(bytes.data() + i);
						const bool ours = InImage(value) && InCode(value - base);
						if (!ours && !CodeOutside(value)) {
							end();
							continue;
						}
						const auto rva = first + static_cast<std::uint32_t>(i);
						for (; table != tables.end() && table->begin <= rva; ++table) {
							loader = (std::max)(loader, table->end);
						}
						if (rva < loader) {
							end();
							continue;
						}
						if (game == 0 && out.empty()) {
							start = rva;
						}
						if (ours) {
							++game;
						} else {
							out.push_back({ rva, value });
						}
					}
					end();
				}
			}

			const GameMemory&    memory;
			const Decode::Image& image;
			const ModuleMap&     modules;
			std::uint64_t        base;
			const Module*        self;    // this plugin's DLL
			std::vector<Start>   starts;  // by RVA, as .pdata is
			Found                found;
		};

		// What the lists call a place, a function or a table of the game's.
		std::string NameAt(std::uint32_t a_rva, std::string_view a_name)
		{
			return a_name.empty() ? std::format("+{:X}", a_rva) : std::format("+{:X} ({})", a_rva, a_name);
		}

		std::string Lower(std::string_view a_text)
		{
			std::string out{ a_text };
			std::ranges::transform(out, out.begin(), [](unsigned char a_char) { return static_cast<char>(std::tolower(a_char)); });
			return out;
		}

		bool Named(const Change& a_change, std::string_view a_which)
		{
			if (a_which == "all") {
				return true;
			}
			if (a_change.owner.empty()) {
				return a_which == "memory";
			}
			const auto owner = Lower(a_change.owner);
			return owner == a_which || (owner.ends_with(".dll") && owner.substr(0, owner.size() - 4) == a_which);
		}

		std::string Counts(const Owner& a_owner)
		{
			return std::format("{} functions={} calls={} slots={}", a_owner.name.empty() ? NOBODY : std::string_view{ a_owner.name }, a_owner.functions, a_owner.calls, a_owner.slots);
		}
	}

	Found Scan(const GameMemory& a_memory, const ModuleMap& a_modules)
	{
		const auto begun = std::chrono::steady_clock::now();
		auto       found = Scanner{ a_memory, a_modules }.Run();
		found.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count();
		return found;
	}

	Found Read(Core& a_core)
	{
		const auto  begun = std::chrono::steady_clock::now();
		const auto& modules = a_core.Modules();
		auto        found = Scan(a_core.GetGameMemory(), modules);
		for (auto& change : found.changes) {
			change.name = change.kind == Kind::kSlot ? std::string{} : a_core.FunctionAt(change.kind == Kind::kFunction ? change.place : change.function);
		}
		found.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count();  // listing the memory too
		return found;
	}

	std::vector<Owner> ByOwner(const Found& a_found)
	{
		std::vector<Owner> out;
		for (const auto& change : a_found.changes) {
			auto at = std::ranges::find(out, change.owner, &Owner::name);
			if (at == out.end()) {
				at = out.insert(out.end(), Owner{ .name = change.owner });
			}
			++(change.kind == Kind::kFunction ? at->functions : change.kind == Kind::kSlot ? at->slots : at->calls);
		}
		std::ranges::sort(out, [](const Owner& a_left, const Owner& a_right) {
			return a_left.Places() != a_right.Places() ? a_left.Places() > a_right.Places() : a_left.name < a_right.name;
		});
		return out;
	}

	std::string How(const Change& a_change)
	{
		switch (a_change.kind) {
		case Kind::kFunction:
			return "function";
		case Kind::kCall:
			return std::format("call in {}", NameAt(a_change.function, a_change.name));
		case Kind::kJump:
			return std::format("jump in {}", NameAt(a_change.function, a_change.name));
		case Kind::kSlot:
			return std::format("slot 0x{:X} of the {} at +{:X}", a_change.index, a_change.vtable ? "vtable" : "table", a_change.function);
		}
		return {};
	}

	std::string Line(const Change& a_change)
	{
		return std::format("{} {} -> {}{}{}", a_change.kind == Kind::kFunction ? NameAt(a_change.place, a_change.name) : std::format("+{:X}", a_change.place), How(a_change), a_change.goes,
			a_change.owner.empty() ? std::format(" ({})", NOBODY) : std::string{}, a_change.under ? " (under this plugin's probe)" : "");
	}

	std::string Answer(const Found& a_found, std::string_view a_which, Host& a_host)
	{
		const auto owners = ByOwner(a_found);
		if (a_which.empty()) {
			const auto dlls = std::ranges::count_if(owners, [](const Owner& a_owner) { return !a_owner.name.empty(); });
			auto       out = std::format("hooks places={} dlls={} functions={} ms={:.0f}", a_found.changes.size(), dlls, a_found.functions, a_found.milliseconds);
			for (const auto& owner : owners) {
				out += std::format("; {}", Counts(owner));
			}
			if (a_found.own != 0) {
				out += std::format("; this plugin's own places, left out: {}", a_found.own);
			}
			if (a_found.unproven != 0) {
				out += std::format("; not listed, may be data: {}", a_found.unproven);
			}
			if (!a_found.changes.empty()) {
				out += "; these are changes, not faults (several DLLs on one place is common and often fine); enginetrace hooks <dll|memory|all> lists the places";
			}
			return out;
		}

		const auto               which = Lower(a_which);
		std::vector<std::string> lines;
		for (const auto& change : a_found.changes) {
			if (Named(change, which)) {
				lines.push_back(Line(change));
			}
		}
		if (lines.empty()) {
			return which == "all" ? std::string{ "hooks places=0" } : std::format("hooks: no place found that leads into {} (enginetrace hooks names the DLLs)", which == "memory" ? NOBODY : a_which);
		}
		auto out = std::format("hooks {} places={}", a_which, lines.size());
		for (std::size_t i = 0; i < (std::min)(lines.size(), REPLY_LINES); ++i) {
			out += std::format("; {}", lines[i]);
		}
		if (lines.size() <= LOG_LINES) {
			for (const auto& line : lines) {
				a_host.Info(std::format("EngineTrace: hooks: {}", line));
			}
			if (lines.size() > REPLY_LINES) {
				out += std::format("; {} more in the log", lines.size() - REPLY_LINES);
			}
		} else {
			const auto file = std::format("{}-hooks.txt", RECEIVER);
			out += a_host.WriteRows(file, lines) ? std::format("; {} more, all in {}", lines.size() - REPLY_LINES, file) :
			                                       std::format("; {} more, not written ({} could not be opened)", lines.size() - REPLY_LINES, file);
		}
		return out;
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		// The rest of the line, not one word: a DLL's name may have spaces.
		auto which = a_words.size() > 1 ? a_words[1].rest : std::string_view{};
		while (which.ends_with(' ')) {
			which.remove_suffix(1);
		}
		return Answer(Read(a_core), which, a_core.GetHost());
	}
}
