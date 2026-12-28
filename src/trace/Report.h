#pragma once

#include "trace/Piece.h"

// A recording as a readable page and as JSON, alone or beside an earlier one (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::Report
{
	// `enginetrace report ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
