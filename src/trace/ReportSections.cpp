#include "trace/FormNames.h"
#include "trace/Hooks.h"
#include "trace/Report.h"
#include "trace/Threads.h"
#include "trace/Timing.h"

namespace Trace::Report
{
	namespace
	{
		std::optional<std::uint32_t> FrameOf(std::uint32_t a_frame) { return a_frame == NO_FRAME ? std::nullopt : std::optional{ a_frame }; }

		std::vector<Time> TimesOf(Core& a_core)
		{
			std::vector<Time> out;
			const auto        ticks = a_core.TicksPerMicrosecond();
			const auto        us = [&](std::uint64_t a_ticks) { return static_cast<double>(a_ticks) / ticks; };
			for (const auto& f : Timing::Read(a_core).probes) {
				if (f.calls == 0 && f.unfinished == 0) {
					continue;
				}
				out.push_back({ .probe = std::string{ a_core.NameOf(f.probe) }, .calls = f.calls, .totalUs = us(f.total), .ownUs = us(f.own),
					.averageUs = f.calls == 0 ? 0 : us(f.total) / static_cast<double>(f.calls), .worstUs = us(f.worst), .worstFrame = FrameOf(f.worstFrame),
					.neverReturned = f.unfinished });
			}
			return out;
		}

		// The calls a flag is about, and the frame of the first where it is known.
		Flag FlagOf(const Threads::Flag& a_flag, const Threads::ProbeThreads& a_probe)
		{
			Flag out{ .probe = a_flag.name, .what = a_flag.text };
			switch (a_flag.kind) {
			case Threads::FlagKind::kBroke:
				out.count = a_probe.judged ? a_probe.judged->broke : 0;
				break;
			case Threads::FlagKind::kHook:
			case Threads::FlagKind::kOffMain:
				out.count = a_probe.Other();
				break;
			case Threads::FlagKind::kAtOnce:
				out.count = a_probe.together.atOnce;
				out.frame = a_probe.together.first;
				break;
			case Threads::FlagKind::kSometimes:
				out.count = a_probe.Calls() - a_probe.threads[0].calls;
				break;
			case Threads::FlagKind::kSameFrame:
				out.count = a_probe.together.shared;
				out.frame = a_probe.together.first;
				break;
			}
			return out;
		}

		std::vector<Flag> FlagsOf(Core& a_core)
		{
			std::vector<std::size_t> called;
			for (std::size_t i = 0; i < a_core.Probed(); ++i) {
				if (a_core.GetRecorder().Read(i).calls != 0) {
					called.push_back(i);
				}
			}
			const auto        summary = Threads::Read(a_core, a_core.GetRecorder().Take(), called);
			std::vector<Flag> out;
			for (const auto& flag : summary.flags) {
				if (const auto probe = std::ranges::find(summary.probes, flag.probe, &Threads::ProbeThreads::probe); probe != summary.probes.end()) {
					out.push_back(FlagOf(flag, *probe));
				}
			}
			return out;
		}

		std::vector<Hook> HooksOf(Core& a_core)
		{
			std::vector<Hook> out;
			for (const auto& change : Hooks::Read(a_core).changes) {
				out.push_back({ .where = std::format("+{:X}", change.place), .name = change.name, .how = Hooks::How(change),
					.by = change.owner.empty() ? "memory of no DLL" : change.owner });
			}
			std::ranges::stable_sort(out, {}, &Hook::by);
			return out;
		}

		// The forms in the rows the report shows, each once. FormNames leaves out the player's own name.
		std::vector<FormName> NamesOf(Core& a_core, const Data& a_data)
		{
			std::vector<FormName> out;
			for (const auto& row : a_data.last) {
				std::size_t probe = 0;
				while (probe < a_core.Probed() && a_core.NameOf(probe) != row.probe) {
					++probe;
				}
				if (!FormNames::TagIsForm(probe) || std::ranges::contains(out, row.tag, &FormName::id)) {
					continue;
				}
				auto text = FormNames::Of(row.tag.value);
				if (text.empty()) {
					continue;
				}
				// "NPC_ Preston Garvey from Fallout4.esm": the record type comes first, four letters
				std::string kind;
				if (text.size() > 5 && text[4] == ' ' && text != "the player") {
					kind = text.substr(0, 4);
					text.erase(0, 5);
				}
				out.push_back({ .id = row.tag, .name = std::move(text), .kind = std::move(kind) });
			}
			return out;
		}
	}

	void Fill(Core& a_core, Data& a_data)
	{
		if (auto times = TimesOf(a_core); !times.empty()) {
			a_data.times = std::move(times);
		}
		a_data.flags = FlagsOf(a_core);
		a_data.hooks = HooksOf(a_core);
		if (FormNames::On()) {
			a_data.names = NamesOf(a_core, a_data);
		}
	}
}
