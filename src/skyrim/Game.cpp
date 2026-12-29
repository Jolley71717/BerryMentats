#include "trace/Game.h"

#include <RE/Skyrim.h>  // its single headers do not stand alone

#include "trace/Probes.h"

#include <REL/Offset2ID.h>

#include "game/FormText.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// What the trace core asks of Skyrim Special Edition (trace/Game.h), through CommonLibSSE-NG.
namespace Trace
{
	namespace
	{
		using Probes::Kind;
		using Probes::PROBES;

		// Every patched probe's Address Library ID, spelled out with its +RVA in 1.7.104, in the table's order (marks have
		// none). AddressesMatch holds the two lists together.
		constexpr std::array ADDRESSES{
			REL::ID{ 36564 },  // +658870 Main::Update
			REL::ID{ 40255 },  // +739A40 Actor::DoReset3D
			REL::ID{ 39395 },  // +6F6720 AIProcess::Update3DModel
			REL::ID{ 24731 },  // +3C3B70 NPC_LoadHead
			REL::ID{ 24727 },  // +3C2EC0 NPC_LoadHeadFile
			REL::ID{ 25366 },  // +3E7D10 Head_Build
			REL::ID{ 26837 },  // +433050 Head_PrepareParts
			REL::ID{ 26838 },  // +433120 BSFaceGenManager::PrepareHeadPartForShaders
			REL::ID{ 37348 },  // +67A7E0 Actor::Update
			REL::ID{ 37350 },  // +67BAC0 Actor_UpdateMovement
			REL::ID{ 37356 },  // +67C380 Actor_MoveStep
			REL::ID{ 19842 },  // +2F5930 Water_HeldByWater
			REL::ID{ 37348 },  // +67A7E0 Actor::Update, its call of SetSwimming at +0xB57 (into the swim)
			REL::ID{ 37348 },  // +67A7E0 Actor::Update, its call of SetSwimming at +0xDFB (out of it)
			REL::ID{ 37348 },  // +67A7E0 Actor::Update, its call of SetSwimming at +0xF33 (walking on water)
			REL::ID{ 40445 },  // +744600, its call of SetSwimming +6AE890 at +0x99
			REL::ID{ 40725 },  // +75DDC0, its call of SetSwimming +6AE890 at +0x68
			REL::ID{ 42423 },  // +7B3150 JumpHandler::ProcessButton
			REL::ID{ 37257 },  // +675110 Actor_Jump
			REL::ID{ 37257 },  // +675110 Actor_Jump, its call of the controller's jump +10645E0 at +0x1AA
			REL::ID{ 42892 },  // +7CF1E0 JumpAnimEventHandler::Handle
			REL::ID{ 42892 },  // +7CF1E0 JumpAnimEventHandler::Handle, its call of +10645E0 at +0x89
			REL::ID{ 80102 },  // +10C8030 bhkCharacterStateJumping's update
			REL::ID{ 80098 },  // +10C7CC0 bhkCharacterStateInAir's update, its call of +1065F00 at +0xB1 (landed)
			REL::ID{ 38273 },  // +6BD530 Actor_FallDamage
			REL::ID{ 38706 },  // +6D3720 Actor_CanMount
			REL::ID{ 37905 },  // +6ABE40 Actor_Mount
			REL::ID{ 37906 },  // +6AC260 Actor_Dismount
			REL::ID{ 17420 },  // +26F340 TESFurniture::Activate
			REL::ID{ 40486 },  // +749750 PlayerCharacter_UseFurniture
			REL::ID{ 37569 },  // +691370 Actor_GetUp
			REL::ID{ 40487 },  // +749990 PlayerCharacter_GetUp
			REL::ID{ 38395 },  // +6C2CC0 ActorState::SetSitSleepState
			REL::ID{ 40735 },  // +75E4A0 PlayerCharacter's SetSitSleepState
			REL::ID{ 55391 },  // +A1FA00 the native of Papyrus's Debug.Trace
		};

		consteval bool AddressesMatch()
		{
			std::size_t next = 0;
			for (const auto& probe : PROBES) {
				if (probe.kind == Kind::kMark) {
					continue;
				}
				if (next >= ADDRESSES.size() || ADDRESSES[next].id() != probe.id) {
					return false;
				}
				++next;
			}
			return next == ADDRESSES.size();
		}
		static_assert(AddressesMatch(), "EngineTrace: ADDRESSES and Probes::PROBES name different IDs");

		// What is copied from a form while its map is locked. Plain bytes: __try takes no C++ object that needs unwinding.
		struct FormCopy
		{
			char          kind[8]{};
			char          editorId[256]{};
			char          name[256]{};
			char          file[260]{};
			std::uint32_t base = 0;
		};

		// False when the form could not be read. Describe has the lock, and says where each of these is from.
		bool CopyForm(const RE::TESForm* a_form, FormCopy& a_out)
		{
			__try {
				const auto type = static_cast<std::size_t>(a_form->GetFormType());
				const auto kinds = RE::FORM_ENUM_STRING::GetFormEnumString();
				if (type < kinds.size()) {
					Game::CopyText(kinds[type].formString, a_out.kind);
				}
				if (const auto file = a_form->GetFile(0)) {
					Game::CopyText(file->fileName, a_out.file);
				}
				if (const auto reference = a_form->As<RE::TESObjectREFR>()) {
					const auto base = reference->data.objectReference;
					a_out.base = base ? base->GetFormID() : 0;
					return true;
				}
				if (a_form->GetFormType() != RE::FormType::Cell) {
					Game::CopyText(a_form->GetFormEditorID(), a_out.editorId);
				}
				if (const auto named = a_form->As<RE::TESFullName>()) {
					Game::CopyText(Game::PastTextId(named->fullName.data()), a_out.name);
				}
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}
	}

	namespace Game
	{
		// BSGraphics::State's frameCount, +33363F4 (the State at +33363A0, ID 411479, +0x54): raised by one after each
		// Present. The count beside it (+0x58) is raised by Main::Update, rendered frame or not.
		const volatile std::uint32_t* FrameCount()
		{
			const auto graphics = RE::BSGraphics::State::GetSingleton();
			return graphics ? &graphics->GetFrameCount() : nullptr;
		}

		std::uint32_t FormId(std::uint64_t a_form) { return reinterpret_cast<const RE::TESForm*>(a_form)->GetFormID(); }

		const char* ScriptText(std::uint64_t a_string) { return reinterpret_cast<const RE::BSFixedString*>(a_string)->c_str(); }

		// Offset2ID reads the library CommonLibSSE-NG has loaded already, sorted by offset; here by ID.
		std::optional<std::uint32_t> OffsetOf(std::uint32_t a_id)
		{
			static const auto byId = [] {
				const REL::Offset2ID                                 offsets;
				std::vector<std::pair<std::uint64_t, std::uint64_t>> out;
				out.reserve(offsets.size());
				for (const auto& m : offsets) {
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

		std::optional<std::uint32_t> BuiltInOffset(std::uint32_t a_id) { return OffsetOf(a_id); }

		// Offset2ID is sorted by offset.
		std::optional<std::uint32_t> IdAt(std::uint32_t a_offset)
		{
			static const REL::Offset2ID offsets;
			const auto end = offsets.end();
			const auto at = std::lower_bound(offsets.begin(), end, std::uint64_t{ a_offset }, [](const auto& a_entry, std::uint64_t a_wanted) { return a_entry.offset < a_wanted; });
			std::optional<std::uint32_t> lowest;
			for (auto same = at; same != end && same->offset == a_offset; ++same) {
				if (same->id <= UINT32_MAX && (!lowest || same->id < *lowest)) {
					lowest = static_cast<std::uint32_t>(same->id);
				}
			}
			return lowest;
		}

		// Where each is from (1.7.104), and why asking is safe on any thread, for a form that is going away too:
		// - the form: the map of all forms, as the game's own lookup +1E5860 (ID 14617) has it, under the same lock (+21A3C98,
		//   ID 400517), which is held here until everything is copied. TESForm's destructor (+1E7910, ID 14703) takes the form
		//   out of the map under that lock's write side (+1E5D60, ID 14627) before its memory is freed, so a form found here
		//   keeps its memory. Its own class may be destroyed by then and its strings with it: hence the __try. A fault there is
		//   answered as no form.
		// - the kind: the table of record types, +2078210 (ID 359120), 138 of them.
		// - the name: the string TESFullName keeps, less the mark +20D100 (ID 15452) steps over. The virtual that returns it
		//   (slot 5, +146720, ID 10880) isn't called, for a form half destroyed may have no such function left. So a topic
		//   without a name stays without one (+3EE420, ID 25529, gives its type's). Not GetDisplayFullName: it is a
		//   reference's display name, not the form's own.
		// - the editor ID: TESForm's slot 0x32. +146710 (ID 10879), an empty string, for most; every other one returns a string
		//   the form keeps, but two, which aren't asked: a reference's (+2F0670, ID 19778) writes a global with no lock,
		//   and a cell's (+2BB060, ID 18901) takes the lock of its extra data (+17E840), a second lock inside this one.
		// - the file: the first of the files that have the form.
		// No other lock of the game's is taken and nothing of it is written. Our strings are made after the lock is let go.
		std::optional<FormInfo> Describe(std::uint32_t a_formId)
		{
			FormCopy copy;
			{
				const auto& [map, lock] = RE::TESForm::GetAllForms();
				const RE::BSReadLockGuard guard{ lock };
				if (!map) {
					return std::nullopt;
				}
				const auto at = map->find(a_formId);
				if (at == map->end() || !at->second || !CopyForm(at->second, copy)) {
					return std::nullopt;
				}
			}
			return FormInfo{ .kind = copy.kind, .editorId = copy.editorId, .name = copy.name, .file = copy.file, .base = copy.base };
		}
	}
}
