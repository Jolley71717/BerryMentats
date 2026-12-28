#pragma once

#include "trace/Piece.h"

// How long the probed functions take, and which of them filled a slow frame (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::Timing
{
	// `enginetrace time ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
