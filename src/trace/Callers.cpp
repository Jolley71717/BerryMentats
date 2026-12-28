#include "trace/Callers.h"

#include "game/CommonLibNames.h"
#include "trace/Game.h"
#include "trace/Trace.h"

namespace Trace::Callers
{
	namespace
	{
		// The game's function a_rva is in, named when its ID has a name in the shipped table.
		std::optional<Function> FunctionOf(const Decode::Image& a_image, std::uint32_t a_rva)
		{
			const auto start = Enclosing(a_image, a_rva);
			if (!start) {
				return std::nullopt;
			}
			Function out{ .rva = *start };
			if (const auto id = Game::IdAt(*start)) {
				out.name = Names::NameIn(Names::COMMONLIB, *id);
			}
			return out;
		}
	}

	Summary Read(Core& a_core, const Snapshot& a_taken, std::span<const std::size_t> a_probes)
	{
		const auto facts = Facts();
		Places     places{ .modules = &a_core.Modules(), .stubs = facts.stubs, .stubsSize = facts.stubsSize };
		places.functionOf = [&](std::uint32_t a_rva) { return FunctionOf(a_core.GameImage(), a_rva); };
		Summary out{ .probes = Group(a_taken.rows, a_probes, places), .evidence = a_taken.evidence };
		for (auto& p : out.probes) {
			p.name = a_core.NameOf(p.probe);
		}
		return out;
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		const auto               taken = a_core.GetRecorder().Take();
		std::vector<std::size_t> probes;
		if (a_words.size() >= 2) {
			std::string error;
			const auto  list = a_core.ProbeList(a_words[1].rest, false, error);
			if (!list) {
				return error;
			}
			probes = *list;
		} else {
			// With no list, the probes with a caller in the ring.
			std::vector<bool> called(a_core.Probed());
			for (const auto& row : taken.rows) {
				if (row.caller != 0 && row.probe < called.size()) {
					called[row.probe] = true;
				}
			}
			for (std::size_t i = 0; i < called.size(); ++i) {
				if (called[i]) {
					probes.push_back(i);
				}
			}
		}
		return Describe(Read(a_core, taken, probes));
	}
}
