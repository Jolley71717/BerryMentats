#pragma once

#include "trace/Piece.h"

// Which threads run each probed function, and the calls that break what is expected of them (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::Threads
{
	// `enginetrace threads ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
