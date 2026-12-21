#include "plugin/Game.h"
#include "trace/Mark.h"
#include "trace/Trace.h"

#include <Windows.h>

#include <array>
#include <format>
#include <system_error>

// wingdi.h defines ERROR and GetObject, which collide with the library's names.
#undef ERROR
#undef GetObject

// The plugin's Skyrim Special Edition part: its SKSE entry point and messages, and what plugin/Game.h asks.
namespace Plugin
{
	namespace Game
	{
		void Info(std::string_view a_line) { SKSE::log::info("{}", a_line); }
		void Warn(std::string_view a_line) { SKSE::log::warn("{}", a_line); }

		// Where SKSE::Init puts the plugin's log: Documents\My Games\Skyrim Special Edition\SKSE.
		std::filesystem::path LogFolder() { return SKSE::log::log_directory().value_or(std::filesystem::path{}); }

		std::string PluginName() { return std::string{ SKSE::GetPluginName() }; }

		// Main::Update +658870 (ID 36564) runs once a frame on the main thread, from either main loop (+651300, +654480). At
		// +659311 (+0xAA1) it calls +90A2D0 (ID 442673), which runs the console's queued lines: a void function of no
		// arguments with that one caller. So the frame's work here comes right after the console's.
		const FrameCall FRAME_CALL{ .function = 36564, .offset = 0xAA1, .rva = 0x659311, .target = 442673, .targetRva = 0x90A2D0 };

		std::uintptr_t WriteCall(std::uintptr_t a_site, void (*a_hook)()) { return SKSE::GetTrampoline().write_call<5>(a_site, a_hook); }
	}

	namespace
	{
		void OnMessage(SKSE::MessagingInterface::Message* a_message)
		{
			if (!a_message) {
				return;
			}
			if (a_message->sender && std::string_view{ a_message->sender } == "SKSE") {
				if (a_message->type == SKSE::MessagingInterface::kDataLoaded) {
					DataReady();
				}
				return;
			}
			Trace::OnMessage(a_message->type, a_message->data, a_message->dataLen);
		}

		// Whether the Address Library's file for the game's version is there. CommonLibSSE-NG's own answer to a missing one
		// is a message box and the end of the game, so it is looked for first. Beside the exe, whatever the working folder.
		bool AddressLibraryThere(const REL::Version& a_version)
		{
			std::array<wchar_t, 32768> exe{};
			const auto                 length = GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size()));
			if (length == 0 || length >= exe.size()) {
				return false;
			}
			const auto      name = std::format("versionlib-{}-{}-{}-{}.bin", a_version.major(), a_version.minor(), a_version.patch(), a_version.build());
			std::error_code error;
			return std::filesystem::exists(std::filesystem::path{ exe.data() }.parent_path() / "Data" / "SKSE" / "Plugins" / name, error);
		}
	}
}

SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* a_skse)
{
	// One call stub of 14 bytes: the frame call (Plugin::Game::FRAME_CALL).
	SKSE::Init(a_skse, { .logLevel = spdlog::level::info, .trampoline = true, .trampolineSize = 64 });

	// Every place patched was read in one version of the game: in another, nothing is done at all.
	const auto version = a_skse->RuntimeVersion();
	if (a_skse->IsEditor() || version != REL::Version{ 1, 7, 104, 0 }) {
		SKSE::log::warn("EngineTrace: this is game version {}; the trace was made for {}. Not loaded.", version.string("."), Trace::Game::VERSION);
		return false;
	}
	if (!Plugin::AddressLibraryThere(version)) {
		SKSE::log::warn("EngineTrace: no Address Library file for {} in Data\\SKSE\\Plugins (Address Library for SKSE Plugins). Not loaded.", version.string("."));
		return false;
	}
	Plugin::Start();

	// Two listeners, as in the Fallout 4 build: SKSE's own messages (kDataLoaded, which lets the ini's probes in), and any
	// plugin's (a null sender) for marks sent to RECEIVER.
	if (const auto messaging = SKSE::GetMessagingInterface(); !messaging) {
		SKSE::log::warn("EngineTrace: no SKSE messages: the ini's probes wait for a console command, and no marks arrive");
	} else {
		if (!messaging->RegisterListener("SKSE", Plugin::OnMessage)) {
			SKSE::log::warn("EngineTrace: no SKSE messages: the ini's probes wait for a console command");
		}
		if (!messaging->RegisterListener(nullptr, Plugin::OnMessage)) {
			SKSE::log::warn("EngineTrace: no other plugins' messages: no marks arrive");
		}
	}
	return true;
}
