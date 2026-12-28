#pragma once

#include "trace/Piece.h"

// The names behind the form IDs in rows and reports (docs/PIECES.md). Not written yet: the command says so.
namespace Trace::FormNames
{
	// `enginetrace names ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);
}
