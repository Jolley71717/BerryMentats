#include "trace/Threads.h"

namespace Trace::Threads
{
	std::string Command(Core&, std::span<const Word>) { return "error: threads is not in this build"; }
}
