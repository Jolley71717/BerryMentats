// What Describe (src/skyrim/Game.cpp) does with a form's text once it has it.

#include "Test.h"

#include "game/FormText.h"

#include <array>
#include <string>
#include <string_view>

namespace
{
	// a_text as a buffer of N bytes keeps it. The byte after the buffer must stay as it was.
	template <std::size_t N>
	std::string Copied(const char* a_text)
	{
		std::array<char, N + 1> out;
		out.fill('#');
		Trace::Game::CopyText(a_text, std::span{ out }.template first<N>());
		CHECK(out[N] == '#');
		const std::string_view all{ out.data(), N };
		const auto             end = all.find('\0');
		return end == std::string_view::npos ? std::string{ "(no end)" } : std::string{ all.substr(0, end) };
	}
}

TEST("Skyrim: a form's text is copied whole or cut to fit, always ended")
{
	CHECK(Copied<8>("Nazeem") == "Nazeem");
	CHECK(Copied<8>("Nazeems") == "Nazeems");  // just fits
	CHECK(Copied<8>("Nazeem of Whiterun") == "Nazeem ");
	CHECK(Copied<8>("") == "");
	CHECK(Copied<8>(nullptr) == "");
	CHECK(Copied<1>("x") == "");
}

TEST("Skyrim: a form's text is never cut inside a character")
{
	CHECK(Copied<5>("caf\xC3\xA9") == "caf");               // the two bytes don't both fit
	CHECK(Copied<6>("caf\xC3\xA9") == "caf\xC3\xA9");       // they do
	CHECK(Copied<6>("caf\xC3\xA9s") == "caf\xC3\xA9");      // cut right after it
	CHECK(Copied<4>("a\xE2\x82\xAC" "b") == "a");           // three bytes, two of them fit
	CHECK(Copied<3>("\x80\x80\x80\x80") == "");             // no character at all
}

TEST("Skyrim: the mark in front of a name is stepped over as the game does, and never past the text's end")
{
	const auto past = [](const char* a_text) { return std::string{ Trace::Game::PastTextId(a_text) }; };
	CHECK(past("<ID=0001A2B3>Iron Sword") == "Iron Sword");
	CHECK(past("<ID=0001A2B3>") == "");
	CHECK(past("<ID=0001") == "");
	CHECK(past("<ID=") == "");
	CHECK(past("<ID") == "<ID");
	CHECK(past("<Unnamed>") == "<Unnamed>");
	CHECK(past("Iron Sword") == "Iron Sword");
	CHECK(past("") == "");
	CHECK(Trace::Game::PastTextId(nullptr) == nullptr);
}
