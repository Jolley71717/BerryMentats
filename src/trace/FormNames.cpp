#include "trace/FormNames.h"

namespace Trace::FormNames
{
	namespace
	{
		bool on = false;  // main thread

		constexpr std::string_view USAGE = "error: usage: enginetrace names [on|off|<formid>]";
	}

	bool On() { return on; }

	std::string Of(std::uint32_t a_formId) { return Text(a_formId, Game::Describe); }

	std::string Command(Core&, std::span<const Word> a_words)
	{
		if (a_words.size() > 2) {
			return std::string{ USAGE };
		}
		if (a_words.size() == 2) {
			const auto word = a_words[1].text;
			if (word == "on" || word == "off") {
				on = word == "on";
			} else if (const auto id = ParseFormId(word)) {
				const auto text = Of(*id);
				return text.empty() ? std::format("{:08X}: nothing known of it (no such form is loaded, or this build has no names for {})", *id, Game::NAME) :
				                      std::format("{:08X}: {}", *id, text);
			} else {
				return std::string{ USAGE };
			}
		}
		return on ? "names=on (the dump's rows get a last column, name)" : "names=off";
	}
}
