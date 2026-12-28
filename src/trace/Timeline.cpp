#include "trace/Timeline.h"

#include "game/Info.h"
#include "trace/Host.h"
#include "trace/Mark.h"
#include "trace/PapyrusMarks.h"

namespace Trace::Timeline
{
	namespace
	{
		Look LookOf(std::size_t a_probe)
		{
			if (a_probe >= Probes::COUNT) {
				return Look::kCall;
			}
			const auto& probe = Probes::PROBES[a_probe];
			if (probe.kind == Probes::Kind::kWrap) {
				return Look::kPaired;
			}
			if (probe.kind == Probes::Kind::kMark) {
				return probe.mark == MarkId::kFrame ? Look::kPairedMark : Look::kMark;
			}
			return PapyrusMarks::Is(a_probe) ? Look::kMark : Look::kCall;
		}
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		if (a_words.size() != 1) {
			return "error: usage: enginetrace timeline";
		}
		const auto taken = a_core.GetRecorder().Take();
		if (taken.rows.empty()) {
			return "error: the ring has no rows: nothing to draw";
		}
		const auto& modules = a_core.Modules();
		const auto  built = Build({ .rows = taken.rows,
			 .evidence = taken.evidence,
			 .ticksPerMicrosecond = a_core.TicksPerMicrosecond(),
			 .mainThread = a_core.MainThread(),
			 .game = Game::NAME,
			 .version = Game::VERSION,
			 .name = [&](const Row& a_row) { return PapyrusMarks::NameOf(a_row, a_core.NameOf(a_row.probe)); },
			 .look = LookOf,
			 .caller = [&](std::uint64_t a_caller) { return modules.Describe(a_caller); } });
		const auto file = std::format("{}-timeline.json", RECEIVER);  // beside the log, named as it is
		if (!a_core.GetHost().WriteRows(file, built.lines)) {
			return std::format("error: {} could not be written", file);
		}
		return std::format("timeline rows={} threads={} frames={} slices={} marks={} noEnd={} noBegin={} dropped={} lost={}{}; {:.1f} MB -> {} (open it at ui.perfetto.dev)", taken.rows.size(),
			built.threads, built.frames, built.slices, built.marks, built.noEnd, built.noBegin, taken.evidence.dropped, taken.evidence.lost,
			taken.evidence.Whole() ? "" : " (rows are missing: a call not drawn may still have run)", static_cast<double>(built.bytes) / 1e6, file);
	}
}
