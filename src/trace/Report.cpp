#include "trace/Report.h"

namespace Trace::Report
{
	std::string Command(Core&, std::span<const Word>) { return "error: report is not in this build"; }
}
