#include "trace/Threads.h"

#include "trace/Host.h"

#include <Windows.h>

namespace Trace::Threads
{
	namespace
	{
		constexpr std::string_view USAGE = "error: usage: enginetrace threads [probe,...] | threads expect [<probe,...> main|other|one | clear]";

		Watch watch;

		std::uint64_t Now()
		{
			LARGE_INTEGER now{};
			QueryPerformanceCounter(&now);
			return static_cast<std::uint64_t>(now.QuadPart);
		}

		// Every probe's number, those a_want says yes to.
		template <class Want>
		std::vector<std::size_t> Those(Core& a_core, Want a_want)
		{
			std::vector<std::size_t> out;
			for (std::size_t i = 0; i < a_core.Probed(); ++i) {
				if (a_want(i)) {
					out.push_back(i);
				}
			}
			return out;
		}

		ProbeThreads Counted(Core& a_core, std::size_t a_probe)
		{
			ProbeThreads out{ .probe = a_probe, .name = std::string{ a_core.NameOf(a_probe) }, .state = a_core.StateOf(a_probe), .stacked = a_core.StackedOn(a_probe) };
			out.threads = watch.CallsOf(a_probe, a_core.MainThread(), out.more);
			out.judged = watch.Read(a_probe);
			return out;
		}

		// What the expectations of a_probes came to. The ring has no part in it, so it isn't read.
		std::string Expected(Core& a_core, std::span<const std::size_t> a_probes)
		{
			std::vector<ProbeThreads> probes;
			for (const auto i : a_probes) {
				probes.push_back(Counted(a_core, i));
			}
			const auto& modules = a_core.Modules();
			return DescribeExpected(probes, a_core.TicksPerMicrosecond(), [&](std::uint64_t a_address) { return modules.Describe(a_address); });
		}

		std::string ExpectCommand(Core& a_core, std::span<const Word> a_words)
		{
			if (a_words.size() == 2) {
				return Expected(a_core, Those(a_core, [](std::size_t a_i) { return watch.Expected(a_i) != Expect::kNone; }));
			}
			if (a_words.size() == 3 && a_words[2].text == "clear") {
				return std::format("threads expect; {} cleared; verdict=empty", watch.Forget());
			}
			const auto expect = ParseExpect(a_words.back().text);
			if (!expect || a_words.size() < 4) {
				return std::string{ USAGE };
			}
			// The list is what stands between `expect` and the last word (it may have spaces in it).
			const auto  rest = a_words[2].rest;
			std::string error;
			const auto  list = a_core.ProbeList(rest.substr(0, rest.size() - a_words.back().rest.size()), false, error);
			if (!list) {
				return error;
			}
			const auto now = Now();
			for (const auto i : *list) {
				watch.Set(i, *expect, now);
			}
			return Expected(a_core, *list);
		}
	}

	void Note(std::size_t a_probe, std::uint32_t a_frame, std::uint32_t a_thread, bool a_main, std::uint64_t a_caller, std::uint64_t a_time) noexcept
	{
		watch.Note(a_probe, a_frame, a_thread, a_main, a_caller, a_time);
	}

	void Clear(std::uint64_t a_now) { watch.Clear(a_now); }

	void Tick(Core& a_core)
	{
		for (const auto& [probe, broke] : watch.NewBreaks()) {
			a_core.GetHost().Warn(BreakLine(a_core.NameOf(probe), watch.Expected(probe), broke, a_core.Modules().Describe(broke.caller)));
		}
	}

	Summary Read(Core& a_core, const Snapshot& a_taken, std::span<const std::size_t> a_probes)
	{
		const auto                together = TogetherOf(a_taken.rows, a_core.Probed());
		std::vector<ProbeThreads> probes;
		for (const auto i : a_probes) {
			probes.push_back(Counted(a_core, i));
			probes.back().together = together[i];
		}
		return Summarize(std::move(probes), a_taken.evidence);
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		if (a_words.size() >= 2 && a_words[1].text == "expect") {
			return ExpectCommand(a_core, a_words);
		}
		std::vector<std::size_t> probes;
		if (a_words.size() >= 2) {
			std::string error;
			const auto  list = a_core.ProbeList(a_words[1].rest, false, error);
			if (!list) {
				return error;
			}
			probes = *list;
		} else {
			// With no list, the probes that were called.
			probes = Those(a_core, [&](std::size_t a_i) {
				std::uint64_t more = 0;
				return !watch.CallsOf(a_i, a_core.MainThread(), more).empty() || more != 0;
			});
		}
		return Describe(Read(a_core, a_core.GetRecorder().Take(), probes));
	}
}
