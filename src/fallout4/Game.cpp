#include "trace/Game.h"

#include <F4SE/Impl/PCH.h>
#include <RE/B/BSFixedString.h>
#include <RE/B/BSGraphics.h>
#include <RE/T/TESForm.h>
#include <RE/T/TESFormUtil.h>
#include <RE/T/TESFullName.h>
#include <RE/T/TESObjectREFR.h>

#include "trace/Probes.h"

#include <REL/Offset2ID.h>

#include <algorithm>
#include <array>
#include <bit>
#include <utility>
#include <vector>

// What the trace core asks of Fallout 4 (trace/Game.h), through CommonLibF4.
namespace Trace
{
	namespace
	{
		using Probes::Kind;
		using Probes::PROBES;

		// Every patched probe's Address Library ID, spelled out for the engine audit, in the table's
		// order (marks have none). AddressesMatch holds the two lists together.
		constexpr std::array ADDRESSES{
			REL::ID{ 2229913 },  // +C742F0 Actor_Reset3D
			REL::ID{ 2230341 },  // +CA2550 Actor_Reset3DRun
			REL::ID{ 2231882 },  // +D02600 AIProcess::Update3dModel
			REL::ID{ 2200153 },  // +4C18D0 ReleaseList_4C18D0
			REL::ID{ 2229181 },  // +C45150 TaskQueue_Drain
			REL::ID{ 2227616 },  // +BD6CE0, 0x60 past it the thunk +BD6D40, +BD7240's one way in: JobList_MainStep (wrapped)
			REL::ID{ 2268879 },  // +16884A0 JobList_Wait
			REL::ID{ 1455516 },  // +25683B0 Actor's vtable (slot 0xCF: Actor::Update)
			REL::ID{ 2229759 },  // +C66910 Actor_MoveStep
			REL::ID{ 2230460 },  // +CAB070 Actor::ApplyMovementDelta
			REL::ID{ 2229706 },  // +C60B50 Actor::SetPosition
			REL::ID{ 2230399 },  // +CA5F90 Actor_Swim
			REL::ID{ 2230557 },  // +CB3560 Actor_Subgraph_CB3560
			REL::ID{ 2230558 },  // +CB37A0 Actor_WeaponSubgraph_CB37A0
			REL::ID{ 2207743 },  // +66B550 TESQuest::SetStage
			REL::ID{ 2207732 },  // +66ACE0 TESQuest::SetCompleted
			REL::ID{ 2207701 },  // +668260 QuestEvent_668260
			REL::ID{ 2195107 },  // +3903E0 Workshop::Budget::AddObject
			REL::ID{ 2195108 },  // +3905A0 Workshop::Budget::RemoveObject
			REL::ID{ 2193273 },  // +319310, its call of Actor_GetLevel at offset 0x8B
			REL::ID{ 2193259 },  // +317630 TESLeveledList::CalculateCurrentFormList, its call of Actor_GetLevel at offset 0x330
			REL::ID{ 2228915 },  // +C336B0 Pump_C336B0
			REL::ID{ 2228916 },  // +C33950 Pump_C33950
			REL::ID{ 2228984 },  // +C3A010 Pump_C3A010
			REL::ID{ 2228998 },  // +C3B030 Pump_C3B030
			REL::ID{ 2229119 },  // +C42470 Pump_C42470
			REL::ID{ 2252351 },  // +111CFB0 Papyrus's Debug.Trace: papyrus_mark
		};

		// The number an ID has in 1.11, the last of the ones it holds (one a game version). Its own id() asks which version is
		// running, so it can't say at compile time.
		consteval std::uint64_t Latest(const REL::ID& a_id) { return std::bit_cast<std::array<std::uint64_t, COMMONLIB_RUNTIMECOUNT>>(a_id).back(); }

		consteval bool AddressesMatch()
		{
			std::size_t next = 0;
			for (const auto& probe : PROBES) {
				if (probe.kind == Kind::kMark) {
					continue;
				}
				if (next >= ADDRESSES.size() || Latest(ADDRESSES[next]) != probe.id) {
					return false;
				}
				++next;
			}
			return next == ADDRESSES.size();
		}
		static_assert(AddressesMatch(), "EngineTrace: ADDRESSES and Probes::PROBES name different IDs");
	}

	namespace Game
	{
		const volatile std::uint32_t* FrameCount()
		{
			const auto graphics = RE::BSGraphics::State::GetSingleton();
			return graphics ? &graphics->frameCount : nullptr;
		}

		std::uint32_t FormId(std::uint64_t a_form) { return reinterpret_cast<const RE::TESForm*>(a_form)->GetFormID(); }

		const char* ScriptText(std::uint64_t a_string) { return reinterpret_cast<const RE::BSFixedString*>(a_string)->c_str(); }

		// REL::ID's own lookup gives a neighbour's offset for an ID it lacks with a version-0 file, so this one is sorted
		// from Offset2ID.
		std::optional<std::uint32_t> OffsetOf(std::uint32_t a_id)
		{
			static const auto byId = [] {
				auto* const offsets = REL::Offset2ID::GetSingleton();
				if (offsets->size() == 0) {
					offsets->load_v2();  // a version-0 or version-2 file (the F4SE Address Library for 1.11.240)
				}
				if (offsets->size() == 0) {
					offsets->load_v5();
				}
				std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
				out.reserve(offsets->size());
				for (const auto& m : *offsets) {
					out.emplace_back(m.id, m.offset);
				}
				std::ranges::sort(out);
				return out;
			}();
			const auto at = std::ranges::lower_bound(byId, std::pair<std::uint64_t, std::uint64_t>{ a_id, 0 });
			if (at == byId.end() || at->first != a_id || at->second > UINT32_MAX) {
				return std::nullopt;
			}
			return static_cast<std::uint32_t>(at->second);
		}

		std::optional<std::uint32_t> BuiltInOffset(std::uint32_t a_id) { return static_cast<std::uint32_t>(REL::ID{ a_id }.offset()); }

		// Offset2ID is sorted by offset. Its get_id gives a neighbour's ID for an offset it lacks, so it is searched here.
		std::optional<std::uint32_t> IdAt(std::uint32_t a_offset)
		{
			auto* const offsets = REL::Offset2ID::GetSingleton();
			if (offsets->size() == 0) {
				offsets->load_v2();  // as in OffsetOf
			}
			if (offsets->size() == 0) {
				offsets->load_v5();
			}
			const auto end = offsets->end();
			const auto at = std::lower_bound(offsets->begin(), end, std::uint64_t{ a_offset }, [](const auto& a_entry, std::uint64_t a_wanted) { return a_entry.offset < a_wanted; });
			std::optional<std::uint32_t> lowest;
			for (auto same = at; same != end && same->offset == a_offset; ++same) {
				if (same->id <= UINT32_MAX && (!lowest || same->id < *lowest)) {
					lowest = static_cast<std::uint32_t>(same->id);
				}
			}
			return lowest;
		}

		// The game's own ways to each, all of which only read (1.11.240):
		// - the form: TESForm::GetFormByNumericID, +311B80 (ID 2193092), its map under its lock.
		// - the kind: the table of record types, +2EDBB60 (ID 1309967), 0x9F of them.
		// - the editor ID: TESForm's slot 0x3A. Most kinds share +262490 (ID 2189509), an empty string; quests, keywords,
		//   races, worlds, cells, globals and idles return the one they keep; a reference (+5133E0, ID 2201123) asks its base.
		// - the name: TESFullName's slot 8, +255980 (ID 2189256), or the map of names of the kinds without one, which the
		//   game reads with no lock too (+3160F0, ID 2193217). Not a reference's GetDisplayFullName (+513630, ID 2201126):
		//   that one adds extra data to a damaged item, so asking would change the game.
		// - the file: TESForm::GetFile(0), +3123D0 (ID 2193103), the first of the files that have the form.
		std::optional<FormInfo> Describe(std::uint32_t a_formId)
		{
			const auto form = RE::TESForm::GetFormByNumericID(a_formId);
			if (!form) {
				return std::nullopt;
			}
			const auto text = [](const char* a_text) { return std::string{ a_text ? a_text : "" }; };
			FormInfo   out;
			if (static_cast<std::size_t>(form->GetFormType()) < RE::TESForm::GetFormEnumString().size()) {
				out.kind = text(form->GetFormTypeString());
			}
			out.editorId = text(form->GetFormEditorID());
			if (const auto reference = form->As<RE::TESObjectREFR>()) {
				const auto base = reference->GetObjectReference();
				out.base = base ? base->GetFormID() : 0;
			} else {
				out.name = RE::TESFullName::GetFullName(*form);
			}
			if (const auto file = form->GetFile(0)) {
				out.file = text(file->filename);
			}
			return out;
		}
	}
}
