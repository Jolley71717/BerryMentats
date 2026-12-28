#pragma once

#include "trace/Piece.h"

// What of the game's code other DLLs have changed (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::Hooks
{
	// `enginetrace hooks ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
