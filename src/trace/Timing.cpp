#include "trace/Timing.h"

namespace Trace::Timing
{
	std::string Command(Core&, std::span<const Word>) { return "error: time is not in this build"; }
}
