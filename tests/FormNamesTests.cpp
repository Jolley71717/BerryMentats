#include "Test.h"
#include "trace/FormNames.h"

#include <map>
#include <optional>
#include <string>

using Trace::Game::FormInfo;

namespace
{
	std::optional<FormInfo> Look(std::uint32_t a_formId)
	{
		static const std::map<std::uint32_t, FormInfo> forms{
			{ 0x7, { .kind = "NPC_", .name = "A Private Name", .file = "Base.esm" } },
			{ 0x14, { .kind = "ACHR", .name = "A Private Name", .file = "Base.esm", .base = 0x7 } },
			{ 0x100, { .kind = "NPC_", .name = "A Farmer", .file = "Base.esm" } },
			{ 0x101, { .kind = "ACHR", .file = "Base.esm", .base = 0x100 } },
			{ 0x102, { .kind = "QUST", .editorId = "MQ101", .name = "A Quest, a \"Test\"", .file = "Base.esm" } },
			{ 0xFF000801, { .kind = "ACHR", .base = 0x7 } },
			{ 0xFF000802, { .kind = "REFR", .editorId = "SomeKeyword", .base = 0x103 } },
			{ 0x103, { .kind = "KYWD", .editorId = "SomeKeyword", .file = "A.esp" } },
			{ 0xFF000803, { .kind = "REFR", .base = 0x999 } },
		};
		const auto at = forms.find(a_formId);
		return at == forms.end() ? std::nullopt : std::optional{ at->second };
	}
}

TEST("FormNames: a form in one line, a placed reference with its base")
{
	using Trace::FormNames::Text;
	CHECK(Text(0x100, Look) == "NPC_ A Farmer from Base.esm");
	CHECK(Text(0x101, Look) == "ACHR of NPC_ A Farmer from Base.esm");
	CHECK(Text(0x102, Look) == "QUST A Quest, a \"Test\" [MQ101] from Base.esm");
	CHECK(Text(0xFF000802, Look) == "REFR of KYWD [SomeKeyword], made in the game");
	CHECK(Text(0xFF000803, Look) == "REFR, made in the game");  // its base is gone
	CHECK(Text(0, Look).empty());
	CHECK(Text(0x55, Look).empty());
}

TEST("FormNames: the player's own name is never given")
{
	for (const std::uint32_t id : { 0x14u, 0x7u, 0xFF000801u }) {
		CHECK(Trace::FormNames::Text(id, Look) == "the player");
	}
}

TEST("FormNames: only a tag the table reads as a form has a name")
{
	for (std::size_t i = 0; i < Trace::Probes::COUNT; ++i) {
		const auto& tag = Trace::Probes::PROBES[i].tag;
		CHECK(Trace::FormNames::TagIsForm(i) == (tag.from != Trace::Probes::From::kNone && tag.as == Trace::Probes::As::kForm));
	}
	CHECK(!Trace::FormNames::TagIsForm(Trace::Probes::COUNT));  // a picked one's
}

TEST("FormNames: a name in the CSV is quoted when it would break the row")
{
	CHECK(Trace::CsvField("NPC_ A Farmer") == "NPC_ A Farmer");
	CHECK(Trace::CsvField("QUST A Quest, a \"Test\"") == "\"QUST A Quest, a \"\"Test\"\"\"");
	CHECK(Trace::CsvField("a\nb") == "\"a\nb\"");
	CHECK(Trace::CsvField("").empty());
}
