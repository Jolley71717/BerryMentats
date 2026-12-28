#include "trace/Callers.h"

namespace Trace::Callers
{
	std::string Command(Core&, std::span<const Word>) { return "error: callers is not in this build"; }
}
