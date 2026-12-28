#pragma once

#include "trace/Game.h"
#include "trace/Piece.h"
#include "trace/Probes.h"
#include "trace/Record.h"

#include <cstddef>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>

// The names behind the form IDs in rows and reports (docs/ENGINE-TRACE.md, "Form names"). Looked up when a command or the
// dump asks, never as a call is recorded: Record keeps the ID only.
namespace Trace::FormNames
{
	// `enginetrace names ...`: a_words[0] is the word itself. Main thread.
	std::string Command(Core& a_core, std::span<const Word> a_words);

	// Whether `names on` asked for the dump's name column (a report's too). Main thread.
	bool On();

	// What a_formId is, in one line, or nothing for 0 and a form that isn't there. Whether names are on or not. Main thread.
	std::string Of(std::uint32_t a_formId);

	// Whether a probe's tag is a form ID (a picked probe's is its first argument's low bits, whatever that is).
	constexpr bool TagIsForm(std::size_t a_probe)
	{
		return a_probe < Probes::COUNT && Probes::PROBES[a_probe].tag.from != Probes::From::kNone && Probes::PROBES[a_probe].tag.as == Probes::As::kForm;
	}

	// The player character and the NPC record behind it. That record's name is the one the player typed, so neither is ever
	// looked up: it is private, and logs and reports are shared.
	inline constexpr std::uint32_t PLAYER_REFERENCE = 0x14;
	inline constexpr std::uint32_t PLAYER_BASE = 0x7;

	// "NPC_ Preston Garvey [PrestonGarvey] from Fallout4.esm"; a placed reference "ACHR of NPC_ Preston Garvey ...". a_look
	// is Game::Describe, or a test's.
	template <class Look>
	std::string Text(std::uint32_t a_formId, Look&& a_look)
	{
		if (a_formId == PLAYER_REFERENCE || a_formId == PLAYER_BASE) {
			return "the player";
		}
		const std::optional<Game::FormInfo> form = a_formId == 0 ? std::nullopt : a_look(a_formId);
		if (!form) {
			return {};
		}
		if (form->base == PLAYER_BASE) {
			return "the player";
		}
		std::string out = form->kind.empty() ? std::string{ "?" } : form->kind;
		if (!form->name.empty()) {
			out += " " + form->name;
		}
		const std::optional<Game::FormInfo> base = form->base == 0 ? std::nullopt : a_look(form->base);
		// The game answers a reference's editor ID with its base's
		if (!form->editorId.empty() && !(base && base->editorId == form->editorId)) {
			out += std::format(" [{}]", form->editorId);
		}
		if (base) {
			out += std::format(" of {}", base->kind.empty() ? std::string{ "?" } : base->kind);
			if (!base->name.empty()) {
				out += " " + base->name;
			}
			if (!base->editorId.empty()) {
				out += std::format(" [{}]", base->editorId);
			}
		}
		out += form->file.empty() ? std::string{ ", made in the game" } : std::format(" from {}", form->file);
		return out;
	}
}
