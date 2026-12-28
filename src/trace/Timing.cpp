#include "trace/Timing.h"

namespace Trace::Timing
{
	Answer Read(Core& a_core, std::size_t a_frames)
	{
		const auto taken = a_core.GetRecorder().Take();
		return Compute(taken.rows, taken.evidence, Windows(), a_frames);
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		if (a_words.size() <= 1 || (a_words.size() == 2 && a_words[1].text == "status")) {
			return Describe(
				Read(a_core), [&](std::uint16_t a_probe) { return std::string{ a_core.NameOf(a_probe) }; }, a_core.TicksPerMicrosecond());
		}
		if (a_words.size() == 2 && a_words[1].text == "off") {
			return Stop();
		}
		std::string error;
		const auto  list = a_core.ProbeList(a_words[1].rest, true, error);
		return list ? Start(*list) : error;
	}
}
