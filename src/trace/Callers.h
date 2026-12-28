#pragma once

#include "trace/Piece.h"

// Who called each probed function: the game or which DLL, and from where (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::Callers
{
	// `enginetrace callers ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
