#include "trace/Game.h"

#include <RE/Skyrim.h>  // its single headers do not stand alone

#include "trace/Probes.h"

#include <REL/Offset2ID.h>

#include <algorithm>
#include <array>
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

		// Not written for Skyrim yet: no form is known, so names stay empty and `enginetrace names <formid>` says so. What each
		// field is to hold is in trace/Game.h, and src/fallout4/Game.cpp has the other game's.
		std::optional<FormInfo> Describe(std::uint32_t) { return std::nullopt; }
	}
}
