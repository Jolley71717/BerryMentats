#include "trace/Hooks.h"

namespace Trace::Hooks
{
	std::string Command(Core&, std::span<const Word>) { return "error: hooks is not in this build"; }
}
