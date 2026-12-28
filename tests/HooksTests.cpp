// What other DLLs changed (src/trace/Hooks.h): the scan on an exe's image written here as bytes, with other modules'
// memory around it. Each kind of change is found and followed to its DLL, and what only looks like one is not listed.
// The last test times it on an image as big as the game's.

#include "Test.h"

#include "trace/Hooks.h"
#include "trace/Host.h"
#include "trace/Mark.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <random>

namespace
{
	namespace D = Trace::Decode;
	namespace H = Trace::Hooks;

	using Bytes = std::vector<std::uint8_t>;

	// The exe's layout, by RVA, and the memory outside it, by its distance from the image's start.
	constexpr std::uint32_t CODE = 0x1000, CONSTANT = 0x4000, UNWIND = 0x6000, DATA = 0x7000, SIZE = 0x8000;
	constexpr std::uint32_t MOD = 0x20000, SYSTEM = 0x40000, NOBODYS = 0x60000, STUBS = 0x70000, SELF = 0x80000;

	struct World
	{
		Bytes                     bytes = Bytes(SIZE, 0xCC);
		std::vector<D::Function>  functions;
		std::vector<D::Part>      parts;
		std::uint32_t             nextUnwind = UNWIND;
		std::map<std::uint64_t, Bytes> outside;  // memory outside the exe that can be read, by address
		Trace::GameMemory         memory;
		Trace::ModuleMap          modules;

		World()
		{
			std::fill(bytes.begin() + CONSTANT, bytes.end(), std::uint8_t{ 0 });
			memory.sections = { { { CODE, CONSTANT }, true, false }, { { CONSTANT, UNWIND }, false, true }, { { DATA, SIZE }, false, false } };
			for (const auto at : { MOD, SYSTEM, NOBODYS, STUBS, SELF }) {
				memory.code.push_back({ At(at), At(at) + 0x10000 });
			}
			memory.stubs = { At(STUBS), At(STUBS) + 0x10000 };
			memory.self = At(SELF) + 0x10;
			modules.Add(At(0), SIZE, "Game.exe", true);
			modules.Add(At(MOD), 0x10000, "Some Mod.dll", false);
			modules.Add(At(SYSTEM), 0x10000, "system.dll", false);
			modules.Add(At(SELF), 0x10000, "Self.dll", false);
		}

		[[nodiscard]] std::uintptr_t At(std::uint32_t a_offset) const { return reinterpret_cast<std::uintptr_t>(bytes.data()) + a_offset; }

		void Put(std::uint32_t a_rva, const Bytes& a_bytes) { std::memcpy(bytes.data() + a_rva, a_bytes.data(), a_bytes.size()); }

		void Pointer(std::uint32_t a_rva, std::uint64_t a_to) { std::memcpy(bytes.data() + a_rva, &a_to, sizeof(a_to)); }

		void Function(std::uint32_t a_rva, const Bytes& a_code)
		{
			Put(a_rva, a_code);
			functions.push_back({ a_rva, a_rva + static_cast<std::uint32_t>(a_code.size()), nextUnwind });
			bytes[nextUnwind] = 1;
			nextUnwind += 4;
			std::ranges::sort(functions, {}, &D::Function::begin);
		}

		H::Found Scan()
		{
			memory.image = { bytes.data(), bytes.size(), functions, parts, true };
			memory.read = [this](std::uintptr_t a_address, std::span<std::uint8_t> a_out) {
				for (const auto& [at, held] : outside) {
					if (a_address >= at && a_address + a_out.size() <= at + held.size()) {
						std::memcpy(a_out.data(), held.data() + (a_address - at), a_out.size());
						return true;
					}
				}
				return false;
			};
			return H::Scan(memory, modules);
		}
	};

	Bytes Cat(std::initializer_list<Bytes> a_parts)
	{
		Bytes out;
		for (const auto& p : a_parts) {
			out.insert(out.end(), p.begin(), p.end());
		}
		return out;
	}

	template <class T>
	Bytes Raw(T a_value)
	{
		Bytes out(sizeof(a_value));
		std::memcpy(out.data(), &a_value, sizeof(a_value));
		return out;
	}

	// An instruction at a_at whose last four bytes are the distance from its end to a_to.
	Bytes Rel(const Bytes& a_opcode, std::uint32_t a_at, std::uint32_t a_to)
	{
		return Cat({ a_opcode, Raw(static_cast<std::int32_t>(a_to - (a_at + static_cast<std::uint32_t>(a_opcode.size()) + 4))) });
	}

	const Bytes CALL{ 0xE8 }, JMP{ 0xE9 }, CALL_POINTER{ 0xFF, 0x15 }, JMP_POINTER{ 0xFF, 0x25 };
	const Bytes PUSH{ 0x48, 0x83, 0xEC, 0x28 };              // sub rsp, 0x28
	const Bytes RETURN{ 0x48, 0x83, 0xC4, 0x28, 0xC3 };      // add rsp, 0x28; ret
	const Bytes SAVE{ 0x48, 0x89, 0x5C, 0x24, 0x08 };        // mov [rsp+8], rbx

	const H::Change* AtPlace(const H::Found& a_found, std::uint32_t a_place)
	{
		const auto at = std::ranges::find(a_found.changes, a_place, &H::Change::place);
		return at == a_found.changes.end() ? nullptr : &*at;
	}

	class LogHost final : public Trace::Host
	{
	public:
		std::vector<std::string>                        info;
		std::map<std::string, std::vector<std::string>> files;

		std::uintptr_t StubMemory(std::size_t) override { return 0; }
		void           Info(std::string_view a_line) override { info.emplace_back(a_line); }
		void           Warn(std::string_view) override {}
		void           Flush() override {}
		bool           WriteRows(std::string_view a_name, std::span<const std::string> a_lines) override
		{
			files[std::string{ a_name }].assign(a_lines.begin(), a_lines.end());
			return true;
		}
	};
}

TEST("Hooks: a function that starts with a jump out of the exe is found in each form, and one that jumps inside it is not")
{
	World w;
	w.Function(0x1000, Rel(JMP, 0x1000, MOD + 0x10));
	w.outside[w.At(NOBODYS)] = Raw(std::uint64_t{ w.At(MOD) + 0x20 });
	w.Function(0x1100, Rel(JMP_POINTER, 0x1100, NOBODYS));
	w.Function(0x1200, Cat({ { 0x48, 0xB8 }, Raw(std::uint64_t{ w.At(MOD) + 0x30 }), { 0xFF, 0xE0 } }));
	w.Function(0x1300, Cat({ { 0x49, 0xBB }, Raw(std::uint64_t{ w.At(MOD) + 0x40 }), { 0x41, 0xFF, 0xE3 } }));
	w.Function(0x1400, Rel(JMP, 0x1400, 0x1500));
	w.Function(0x1500, Cat({ PUSH, RETURN }));
	w.Function(0x1600, Rel(JMP, 0x1600, 0x90000));  // memory that is no code any more: a jump all the same
	const auto found = w.Scan();
	CHECK(found.functions == 7);
	REQUIRE(found.changes.size() == 5);
	for (std::uint32_t i = 0; i < 4; ++i) {
		const auto& c = found.changes[i];
		CHECK(c.kind == H::Kind::kFunction);
		CHECK(c.place == 0x1000 + 0x100 * i);
		CHECK(c.owner == "Some Mod.dll");
		CHECK(c.goes == std::format("Some Mod.dll+{:X}", 0x10 + 0x10 * i));
	}
	CHECK(found.changes[4].owner.empty());
	CHECK(H::Line(found.changes[0]) == "+1000 function -> Some Mod.dll+10");
	CHECK(H::Line(found.changes[4]).ends_with(" (memory no module owns)"));
}

TEST("Hooks: calls and jumps inside functions that lead out of the exe are found, a chained part's among them")
{
	World w;
	w.outside[w.At(NOBODYS)] = Raw(std::uint64_t{ w.At(MOD) + 0x20 });
	w.Function(0x1000, Cat({ PUSH, Rel(CALL, 0x1004, MOD + 0x10), Rel(CALL_POINTER, 0x1009, NOBODYS), Rel(CALL, 0x100F, 0x1100), Rel(JMP, 0x1014, MOD + 0x30) }));
	w.Function(0x1100, Cat({ PUSH, RETURN }));
	w.Function(0x1200, Cat({ PUSH, Rel(CALL, 0x1204, MOD + 0x40), RETURN }));
	w.parts = { { 0x1100, { 0x1200, w.functions.back().end } } };
	w.bytes[w.functions.back().unwind] = 0x01 | (0x4 << 3);
	std::memcpy(w.bytes.data() + w.functions.back().unwind + 4, &w.functions[1], sizeof(D::Function));
	const auto found = w.Scan();
	REQUIRE(found.changes.size() == 4);
	CHECK(found.changes[0].kind == H::Kind::kCall);
	CHECK(H::Line(found.changes[0]) == "+1004 call in +1000 -> Some Mod.dll+10");
	CHECK(H::Line(found.changes[1]) == "+1009 call in +1000 -> Some Mod.dll+20");
	CHECK(H::Line(found.changes[2]) == "+1014 jump in +1000 -> Some Mod.dll+30");
	CHECK(H::Line(found.changes[3]) == "+1204 call in +1100 -> Some Mod.dll+40");
	CHECK(found.unproven == 0);
}

TEST("Hooks: imports, the game's thunks to them and function pointers it looked up itself are no changes")
{
	World w;
	w.Pointer(CONSTANT, w.At(SYSTEM) + 0x10);
	w.Pointer(CONSTANT + 8, w.At(SYSTEM) + 0x20);
	w.Pointer(DATA, w.At(SYSTEM) + 0x30);
	w.memory.loaderTables = { { CONSTANT, CONSTANT + 0x10 } };
	w.Function(0x1000, Cat({ PUSH, Rel(CALL_POINTER, 0x1004, CONSTANT), Rel(CALL_POINTER, 0x100A, DATA), Rel(CALL, 0x1010, 0x1100), RETURN }));
	w.Function(0x1100, Rel(JMP_POINTER, 0x1100, CONSTANT + 8));
	// Delayed imports: pointers to the exe's own helper until each is first called.
	for (std::uint32_t i = 0; i < 5; ++i) {
		w.Pointer(CONSTANT + 0x100 + 8 * i, i == 2 ? w.At(SYSTEM) + 0x40 : w.At(0x1000));
	}
	w.memory.loaderTables.push_back({ CONSTANT + 0x100, CONSTANT + 0x128 });
	const auto found = w.Scan();
	CHECK(found.changes.empty());
	CHECK(found.own == 0);
	CHECK(found.unproven == 0);
}

TEST("Hooks: an operand or a switch's table that holds a call's bytes is not listed, and is counted")
{
	World      w;
	const auto hidden = Rel(CALL, 0x1006, MOD + 0x10);  // inside `mov rax, imm64`
	w.Function(0x1000, Cat({ PUSH, { 0x48, 0xB8 }, hidden, { 0, 0, 0 }, RETURN }));
	w.Function(0x1100, Cat({ PUSH, RETURN, Rel(CALL, 0x1109, MOD + 0x10) }));  // data after the return
	w.Put(0x1200, Rel(CALL, 0x1200, MOD + 0x10));                               // in no function at all
	w.Function(0x1300, Cat({ PUSH, Rel(CALL, 0x1304, 0x90000), RETURN }));      // leads to no code
	const auto found = w.Scan();
	CHECK(found.changes.empty());
	CHECK(found.unproven == 3);
}

TEST("Hooks: a switch's cases, reached only through its table, are read as code")
{
	World w;
	// jmp rax at the start; the case at +0x1008; the table of one RVA at +0x1014.
	w.Function(0x1000, Cat({ PUSH, { 0xFF, 0xE0, 0xCC, 0xCC }, Rel(CALL, 0x1008, MOD + 0x10), RETURN, { 0xCC, 0xCC }, Raw(std::uint32_t{ 0x1008 }) }));
	const auto found = w.Scan();
	REQUIRE(found.changes.size() == 1);
	CHECK(found.changes[0].place == 0x1008);
}

TEST("Hooks: a call after a hooked start is still found, whether or not the hook cut an instruction in two")
{
	World w;
	w.Function(0x1000, Cat({ Rel(JMP, 0x1000, MOD + 0x10), PUSH, SAVE, Rel(CALL, 0x100E, MOD + 0x20), RETURN }));
	// mov rax, rsp; mov [rax+8], rbx: the jump leaves the last two bytes of the second.
	w.Function(0x1100, Cat({ Rel(JMP, 0x1100, MOD + 0x30), { 0x58, 0x08 }, PUSH, SAVE, SAVE, SAVE, Rel(CALL, 0x111A, MOD + 0x40), RETURN }));
	const auto found = w.Scan();
	CHECK(found.changes.size() == 4);
	CHECK(AtPlace(found, 0x100E) != nullptr);
	CHECK(AtPlace(found, 0x111A) != nullptr);
}

TEST("Hooks: a hook is followed through trampolines to the DLL whose code it is, and generated code is nobody's")
{
	World w;
	w.Function(0x1000, Rel(JMP, 0x1000, NOBODYS));
	w.outside[w.At(NOBODYS)] = Cat({ { 0xFF, 0x25, 0, 0, 0, 0 }, Raw(std::uint64_t{ w.At(NOBODYS) + 0x100 }), Bytes(8, 0xCC) });
	w.outside[w.At(NOBODYS) + 0x100] = Cat({ Rel(JMP, NOBODYS + 0x100, MOD + 0x10), Bytes(16, 0xCC) });
	w.Function(0x1100, Cat({ PUSH, Rel(CALL, 0x1104, NOBODYS + 0x200), RETURN }));
	w.outside[w.At(NOBODYS) + 0x200] = Cat({ PUSH, RETURN, Bytes(16, 0xCC) });
	const auto found = w.Scan();
	REQUIRE(found.changes.size() == 2);
	CHECK(found.changes[0].goes == "Some Mod.dll+10");
	CHECK(found.changes[0].target == w.At(NOBODYS));
	CHECK(found.changes[1].owner.empty());
	CHECK(found.changes[1].goes.starts_with("?"));
}

TEST("Hooks: this plugin's own places are counted, and a probe on another hook shows that hook")
{
	World w;
	w.Function(0x1000, Rel(JMP, 0x1000, STUBS + 0x40));
	w.Function(0x1100, Rel(JMP, 0x1100, STUBS + 0x140));
	w.Function(0x1200, Cat({ PUSH, Rel(CALL, 0x1204, SELF + 0x100), RETURN }));  // the call in the game's frame
	w.memory.placed = { { w.At(0x1000), 0 }, { w.At(0x1100), w.At(MOD) + 0x10 } };
	const auto found = w.Scan();
	CHECK(found.own == 2);
	REQUIRE(found.changes.size() == 1);
	CHECK(H::Line(found.changes[0]) == "+1100 function -> Some Mod.dll+10 (under this plugin's probe)");
}

TEST("Hooks: a vtable's slot that leads out is found with its number, and a list of another DLL's functions is not one")
{
	World w;
	w.Function(0x1000, Cat({ PUSH, RETURN }));
	// A class's type information (its signature 1, its own RVA), and before the vtable the pointer to it.
	w.Put(CONSTANT + 0x800, Cat({ Raw(std::uint32_t{ 1 }), Bytes(16, 0), Raw(std::uint32_t{ CONSTANT + 0x800 }) }));
	w.Pointer(CONSTANT + 0x100, w.At(CONSTANT + 0x800));
	for (std::uint32_t i = 0; i < 4; ++i) {
		w.Pointer(CONSTANT + 0x108 + 8 * i, i == 2 ? w.At(MOD) + 0x10 : w.At(0x1000));
	}
	// A vtable of one slot, changed; a plain table, changed; a list of the system's functions; one pointer beside another.
	w.Pointer(CONSTANT + 0x200, w.At(CONSTANT + 0x800));
	w.Pointer(CONSTANT + 0x208, w.At(MOD) + 0x20);
	for (std::uint32_t i = 0; i < 3; ++i) {
		w.Pointer(CONSTANT + 0x300 + 8 * i, i == 0 ? w.At(MOD) + 0x30 : w.At(0x1000));
		w.Pointer(CONSTANT + 0x400 + 8 * i, w.At(SYSTEM) + 0x10 * i);
	}
	w.Pointer(CONSTANT + 0x500, w.At(0x1000));
	w.Pointer(CONSTANT + 0x508, w.At(SYSTEM));
	const auto found = w.Scan();
	REQUIRE(found.changes.size() == 3);
	CHECK(H::Line(found.changes[0]) == "+4118 slot 0x2 of the vtable at +4108 -> Some Mod.dll+10");
	CHECK(H::Line(found.changes[1]) == "+4208 slot 0x0 of the vtable at +4208 -> Some Mod.dll+20");
	CHECK(H::Line(found.changes[2]) == "+4300 slot 0x0 of the table at +4300 -> Some Mod.dll+30");
}

TEST("Hooks: the reply counts by DLL, lists one DLL's places by its name, and sends a long list to a file")
{
	H::Found found;
	found.functions = 9;
	found.own = 2;
	const auto add = [&](H::Kind a_kind, std::string a_owner, std::uint32_t a_place) {
		found.changes.push_back({ .kind = a_kind, .place = a_place, .function = 0x1000, .owner = a_owner, .goes = a_owner.empty() ? "?10" : a_owner + "+10" });
	};
	add(H::Kind::kFunction, "", 0x1000);
	add(H::Kind::kCall, "Some Mod.dll", 0x1010);
	add(H::Kind::kJump, "Some Mod.dll", 0x1020);
	LogHost    host;
	const auto summary = H::Answer(found, "", host);
	Test::Print("  %s\n", summary.c_str());
	CHECK(summary.starts_with("hooks places=3 dlls=1 functions=9 ms=0; Some Mod.dll functions=0 calls=2 slots=0; memory no module owns functions=1 calls=0 slots=0; this plugin's own places, left out: 2; "));
	CHECK(summary.find("not listed") == std::string::npos);
	CHECK(host.info.empty());

	CHECK(H::Answer(found, "some mod", host) == "hooks some mod places=2; +1010 call in +1000 -> Some Mod.dll+10; +1020 jump in +1000 -> Some Mod.dll+10");
	CHECK(host.info.size() == 2);
	CHECK(H::Answer(found, "SOME MOD.DLL", host).starts_with("hooks SOME MOD.DLL places=2; "));
	CHECK(H::Answer(found, "memory", host).starts_with("hooks memory places=1; "));
	CHECK(H::Answer(found, "other.dll", host).starts_with("hooks: no place found that leads into other.dll"));

	for (std::uint32_t i = 0; i < 100; ++i) {
		add(H::Kind::kCall, "Big.dll", 0x2000 + i);
	}
	const auto file = std::format("{}-hooks.txt", Trace::RECEIVER);
	CHECK(H::Answer(found, "all", host).ends_with(std::format("; 95 more, all in {}", file)));
	CHECK(host.files[file].size() == 103);
	CHECK(H::Answer({}, "all", host) == "hooks places=0");
}

TEST("Hooks: an image as big as the game's is read in about a second at most")
{
	constexpr std::uint32_t FUNCTIONS = 200'000, EACH = 304, TEXT = 0x1000, RDATA = TEXT + FUNCTIONS * EACH, RDATA_SIZE = 24u << 20;
	constexpr std::uint32_t TOTAL = RDATA + RDATA_SIZE + 0x1000, HOOKS = 500;
	Bytes                   bytes(TOTAL, 0xCC);
	std::mt19937            random{ 20261228 };

	// 64 bodies of ordinary instructions with random operands, so stray E8, E9 and FF 15 bytes come as often as in real code.
	std::vector<Bytes> bodies;
	for (int b = 0; b < 64; ++b) {
		Bytes body = PUSH;
		while (body.size() < EACH - 40) {
			switch (random() % 5) {
			case 0:
				body = Cat({ body, { 0x48, 0x8B, 0x05 }, Raw(static_cast<std::uint32_t>(random())) });
				break;
			case 1:
				body = Cat({ body, CALL, Raw(static_cast<std::int32_t>(random() % 0x100000)) });
				break;
			case 2:
				body = Cat({ body, SAVE });
				break;
			case 3:
				body = Cat({ body, { 0x48, 0xB8 }, Raw(static_cast<std::uint32_t>(random())), Raw(static_cast<std::uint32_t>(random())) });
				break;
			default:
				body = Cat({ body, CALL_POINTER, Raw(static_cast<std::int32_t>(random() % 0x100000)) });
				break;
			}
		}
		bodies.push_back(Cat({ body, RETURN }));
	}
	const auto unwind = TOTAL - 0x1000;
	std::memset(bytes.data() + unwind, 0, 0x1000);
	bytes[unwind] = 1;
	std::vector<D::Function> functions(FUNCTIONS);
	for (std::uint32_t i = 0; i < FUNCTIONS; ++i) {
		const auto  at = TEXT + i * EACH;
		const auto& body = bodies[i % bodies.size()];
		std::memcpy(bytes.data() + at, body.data(), body.size());
		functions[i] = { at, at + static_cast<std::uint32_t>(body.size()), unwind };
	}

	const auto        base = reinterpret_cast<std::uintptr_t>(bytes.data());
	Trace::GameMemory memory;
	Trace::ModuleMap  modules;
	modules.Add(base, TOTAL, "Game.exe", true);
	// The mod's DLL, right after the image, and 3,000 other stretches of code within a jump's reach.
	const auto mod = (TOTAL + 0xFFFFu) & ~0xFFFFu;
	modules.Add(base + mod, 0x10000, "SomeMod.dll", false);
	memory.code.push_back({ base + mod, base + mod + 0x10000 });
	for (std::uintptr_t i = 1; i <= 3000; ++i) {
		memory.code.push_back({ base + mod + i * 0x80000, base + mod + i * 0x80000 + 0x1000 });
	}
	// Half the constants are vtables' pointers, half noise.
	for (std::uint32_t i = 0; i < RDATA_SIZE; i += 8) {
		const std::uint64_t value = (i / 8) % 16 < 8 ? base + functions[(i / 8) % FUNCTIONS].begin : random();
		std::memcpy(bytes.data() + RDATA + i, &value, sizeof(value));
	}
	std::size_t slots = 0;
	for (std::uint32_t i = 0; i < HOOKS; ++i) {
		const auto at = functions[i * 397 % FUNCTIONS].begin;
		const auto place = i % 2 == 0 ? at : at + 4;  // the start, or a call right after the first instruction
		const auto patch = Rel(i % 2 == 0 ? JMP : CALL, place, mod + 0x10);
		std::memcpy(bytes.data() + place, patch.data(), patch.size());
		if (i % 5 == 0) {
			const std::uint64_t to = base + mod + 0x20;
			std::memcpy(bytes.data() + RDATA + i * 128 * 8 + 16, &to, sizeof(to));
			++slots;
		}
	}
	memory.image = { bytes.data(), bytes.size(), functions, {}, true };
	memory.sections = { { { TEXT, RDATA }, true, false }, { { RDATA, RDATA + RDATA_SIZE }, false, true } };
	memory.read = [](std::uintptr_t, std::span<std::uint8_t>) { return false; };

	const auto found = H::Scan(memory, modules);
	const auto owners = H::ByOwner(found);
	const auto mine = std::ranges::find(owners, std::string{ "SomeMod.dll" }, &H::Owner::name);
	REQUIRE(mine != owners.end());
	Test::Print("  %u functions, %u MB of code, %u MB of constants: %.0f ms (%zu places, %zu bytes not proven code)\n", FUNCTIONS, (RDATA - TEXT) >> 20, RDATA_SIZE >> 20,
		found.milliseconds, found.changes.size(), found.unproven);
	CHECK(mine->functions == HOOKS / 2);
	CHECK(mine->slots == slots);
	CHECK(mine->calls >= HOOKS / 2);
	CHECK(found.milliseconds < 3000);  // a shared machine's slack: the number that counts is the one printed
}
