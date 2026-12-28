#pragma once

#include <cstddef>
#include <span>
#include <string_view>

// The text of a Skyrim form as Game.cpp's Describe copies it. Free of the game and of allocation, so that it can run
// under __try and in the unit tests.
namespace Trace::Game
{
	// A form's name as people read it. The game marks a text with "<ID=", eight digits and '>' in front of it, and
	// +20D100 (ID 15452) steps over those 13 bytes. One cut short in the mark has no name (the game would read past it).
	inline const char* PastTextId(const char* a_text) noexcept
	{
		constexpr std::string_view MARK = "<ID=";
		constexpr std::size_t      SIZE = 13;
		if (!a_text) {
			return a_text;
		}
		for (std::size_t i = 0; i < MARK.size(); ++i) {
			if (a_text[i] != MARK[i]) {
				return a_text;
			}
		}
		for (std::size_t i = MARK.size(); i < SIZE; ++i) {
			if (a_text[i] == 0) {
				return a_text + i;
			}
		}
		return a_text + SIZE;
	}

	// a_text into a_out, always ended by a 0. A longer one is cut, never inside a UTF-8 character.
	inline void CopyText(const char* a_text, std::span<char> a_out) noexcept
	{
		if (a_out.empty()) {
			return;
		}
		std::size_t size = 0;
		while (a_text && size + 1 < a_out.size() && a_text[size] != 0) {
			a_out[size] = a_text[size];
			++size;
		}
		if (a_text && size + 1 == a_out.size()) {
			while (size > 0 && (static_cast<unsigned char>(a_text[size]) & 0xC0) == 0x80) {
				--size;
			}
		}
		a_out[size] = 0;
	}
}
