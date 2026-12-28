#pragma once

#include "trace/Decode.h"
#include "trace/Modules.h"
#include "trace/Piece.h"
#include "trace/Probes.h"
#include "trace/Record.h"
#include "trace/Threads.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Who called each probed function: the game or which DLL, from where, how often (docs/PIECES.md). From the ring's rows
// alone, whose caller is the return address the call came with: the instruction after the call. Marks and a wrap's
// returns have none and are left out. All but the functions at the end is free of the game, for the unit tests.
namespace Trace::Callers
{
	inline constexpr std::size_t SHOWN = 8;  // call sites listed for each module

	// The function an address is in: its start, and its name when it has a shipped one.
	struct Function
	{
		std::uint32_t rva = 0;
		std::string   name;
	};

	// The start of the function a_rva is in, by .pdata: of a chained part, the function it is a part of. Nothing for a leaf
	// function (no unwind data) or an address in no function.
	inline std::optional<std::uint32_t> Enclosing(const Decode::Image& a_image, std::uint32_t a_rva)
	{
		const auto after = std::ranges::upper_bound(a_image.functions, a_rva, {}, &Decode::Function::begin);
		if (after == a_image.functions.begin()) {
			return std::nullopt;
		}
		const auto& in = *std::prev(after);
		if (a_rva >= in.end) {
			return std::nullopt;
		}
		const auto part = std::ranges::find(a_image.parts, in.begin, [](const Decode::Part& a_part) { return a_part.range.begin; });
		return part != a_image.parts.end() ? part->root : in.begin;
	}

	// What an address is looked up in.
	struct Places
	{
		const ModuleMap*                                       modules = nullptr;
		std::function<std::optional<Function>(std::uint32_t)>  functionOf;  // the game's function an RVA is in
		std::uint64_t                                          stubs = 0;   // the trace's own stubs, in no module either
		std::size_t                                            stubsSize = 0;
	};

	// One place that called.
	struct Site
	{
		std::uint64_t           address = 0;
		std::string             where;     // Modules.h's Describe
		std::optional<Function> function;  // in the game: the function it is in
		std::uint64_t           calls = 0;
		std::uint64_t           main = 0;  // of them, on the main thread
	};

	enum class From : std::uint8_t
	{
		kGame,
		kModule,
		kTrampoline,  // code in no module
		kStub,        // the trace's own
	};

	struct Module
	{
		From              from = From::kGame;
		std::string       name;  // the DLL's file name, or what it is
		std::uint64_t     calls = 0;
		std::uint64_t     main = 0;
		std::vector<Site> sites;  // most first, all of them
	};

	struct ProbeCallers
	{
		std::size_t         probe = 0;
		std::string         name;
		bool                mark = false;     // it has no callers
		bool                oneCall = false;  // a call probe: always the same one
		std::uint64_t       calls = 0;        // its calls in the ring
		std::vector<Module> modules;          // most first
	};

	struct Summary
	{
		std::vector<ProbeCallers> probes;
		Evidence                  evidence;
	};

	// The callers of a_probes, each in a_probes' order.
	inline std::vector<ProbeCallers> Group(std::span<const Row> a_rows, std::span<const std::size_t> a_probes, const Places& a_places)
	{
		struct Count
		{
			std::uint64_t calls = 0;
			std::uint64_t main = 0;
		};
		std::map<std::pair<std::size_t, std::uint64_t>, Count> counts;  // by probe and caller
		for (const auto& row : a_rows) {
			if (row.caller != 0) {
				auto& c = counts[{ row.probe, row.caller }];
				++c.calls;
				c.main += row.main ? 1 : 0;
			}
		}
		const auto most = [](auto& a_list) { std::ranges::stable_sort(a_list, std::ranges::greater{}, [](const auto& a_item) { return a_item.calls; }); };

		std::vector<ProbeCallers> out;
		for (const auto i : a_probes) {
			ProbeCallers p{ .probe = i };
			if (i < Probes::COUNT) {
				p.mark = Probes::PROBES[i].kind == Probes::Kind::kMark;
				p.oneCall = Probes::PROBES[i].kind == Probes::Kind::kCall;
			}
			for (auto at = counts.lower_bound({ i, 0 }); at != counts.end() && at->first.first == i; ++at) {
				const auto address = at->first.second;
				Site       site{ .address = address, .where = a_places.modules->Describe(address), .calls = at->second.calls, .main = at->second.main };
				const auto module = a_places.modules->Find(address);
				auto       from = From::kModule;
				auto       name = module ? std::string{ module->Name() } : std::string{};
				if (module && module->game) {
					from = From::kGame;
					name = "the game";
					// The call itself, not what follows it: a call that never returns can be its function's last instruction.
					const auto rva = static_cast<std::uint32_t>(address - module->base);
					if (rva != 0 && a_places.functionOf) {
						site.function = a_places.functionOf(rva - 1);
					}
				} else if (!module) {
					const bool own = address >= a_places.stubs && address - a_places.stubs < a_places.stubsSize;
					from = own ? From::kStub : From::kTrampoline;
					name = own ? "the trace's own stub" : "a trampoline (code in no module)";
				}
				auto group = std::ranges::find_if(p.modules, [&](const Module& a_m) { return a_m.from == from && a_m.name == name; });
				if (group == p.modules.end()) {
					group = p.modules.insert(p.modules.end(), Module{ .from = from, .name = name });
				}
				group->calls += site.calls;
				group->main += site.main;
				p.calls += site.calls;
				group->sites.push_back(std::move(site));
			}
			for (auto& m : p.modules) {
				most(m.sites);
			}
			most(p.modules);
			out.push_back(std::move(p));
		}
		return out;
	}

	// "+C74369 in Actor::Reset3D (+C742F0)", "+C74369 in +C742F0", "SomeMod.dll+1A2B".
	inline std::string Describe(const Site& a_site)
	{
		if (!a_site.function) {
			return a_site.where;
		}
		return a_site.function->name.empty() ? std::format("{} in +{:X}", a_site.where, a_site.function->rva) :
		                                       std::format("{} in {} (+{:X})", a_site.where, a_site.function->name, a_site.function->rva);
	}

	// The reply to `callers`.
	inline std::string Describe(const Summary& a_summary)
	{
		const auto& e = a_summary.evidence;
		auto        out = std::format("callers probes={} dropped={} lost={}", a_summary.probes.size(), e.dropped, e.lost);
		if (!e.Whole()) {
			out += "; the ring is missing rows: these are the calls still in it, not all there were";
		}
		for (const auto& p : a_summary.probes) {
			if (p.mark) {
				out += std::format("; {} is a mark: it has no caller", p.name);
				continue;
			}
			if (p.calls == 0) {
				out += std::format("; {} has no calls in the ring", p.name);
				continue;
			}
			std::size_t   sites = 0;
			std::uint64_t main = 0;
			for (const auto& m : p.modules) {
				sites += m.sites.size();
				main += m.main;
			}
			if (p.oneCall && sites == 1) {
				out += std::format("; {} is a probe of one call, so its caller is always {}: calls={} main={} other={}", p.name, Describe(p.modules[0].sites[0]), p.calls, main, p.calls - main);
				continue;
			}
			out += std::format("; {} calls={} callers={}", p.name, p.calls, sites);
			for (const auto& m : p.modules) {
				out += std::format("; {} from {}: {} ({}) main={} other={}", p.name, m.name, m.calls, Threads::Share(m.calls, p.calls), m.main, m.calls - m.main);
				for (std::size_t s = 0; s < (std::min)(m.sites.size(), SHOWN); ++s) {
					const auto& site = m.sites[s];
					out += std::format("; - {}: {} ({}) main={} other={}", Describe(site), site.calls, Threads::Share(site.calls, p.calls), site.main, site.calls - site.main);
				}
				if (m.sites.size() > SHOWN) {
					out += std::format("; - and {} more", m.sites.size() - SHOWN);
				}
			}
		}
		return out;
	}

	// --- in the plugin (Callers.cpp) ---

	// The callers of a_probes, for the command and the report; a_taken is the recorder's (Recorder::Take). Main thread.
	Summary Read(Core& a_core, const Snapshot& a_taken, std::span<const std::size_t> a_probes);

	// `enginetrace callers ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
