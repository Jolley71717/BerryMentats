#include "plugin/Game.h"
#include "trace/Mark.h"
#include "trace/Trace.h"

#include <Windows.h>
#include <ShlObj.h>

// wingdi.h defines ERROR, which collides with REX::ERROR.
#undef ERROR

// The plugin's Fallout 4 part: its F4SE entry point and messages, and what plugin/Game.h asks.
namespace Plugin
{
	namespace Game
	{
		void Info(std::string_view a_line) { REX::INFO("{}", a_line); }
		void Warn(std::string_view a_line) { REX::WARN("{}", a_line); }

		// The folder F4SE writes the plugin's log to: Documents\My Games\<the game's save folder>\F4SE (F4SE::Init).
		std::filesystem::path LogFolder()
		{
			wchar_t* documents = nullptr;
			if (SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_DEFAULT, nullptr, &documents) != 0 || !documents) {
				if (documents) {
					CoTaskMemFree(documents);
				}
				return {};
			}
			std::filesystem::path folder{ documents };
			CoTaskMemFree(documents);
			return folder / "My Games" / F4SE::GetSaveFolderName() / "F4SE";
		}

		std::string PluginName() { return std::string{ F4SE::GetPluginName() }; }

		// Main::OnIdle +C339D0 (ID 2228917) runs once a frame on the main thread. At +C34799 (+0xDC9), right after its call
		// of Console_RunQueuedCommands (+C34794, which F4Multiplayer hooks: not that one), it calls +BB91E0 (ID 4483602), a
		// void function of no arguments with that one caller.
		const FrameCall FRAME_CALL{ .function = 2228917, .offset = 0xDC9, .rva = 0xC34799, .target = 4483602, .targetRva = 0xBB91E0 };

		std::uintptr_t WriteCall(std::uintptr_t a_site, void (*a_hook)()) { return REL::GetTrampoline().write_call<5>(a_site, a_hook); }
	}

	namespace
	{
		void OnMessage(F4SE::MessagingInterface::Message* a_message)
		{
			if (!a_message) {
				return;
			}
			if (a_message->sender && std::string_view{ a_message->sender } == "F4SE") {
				if (a_message->type == F4SE::MessagingInterface::kGameDataReady) {
					DataReady();
				}
				return;
			}
			Trace::OnMessage(a_message->type, a_message->data, a_message->dataLen);
		}
	}
}

F4SE_PLUGIN_LOAD(const F4SE::LoadInterface* a_f4se)
{
	// One call stub of 14 bytes: the frame call (Plugin::Game::FRAME_CALL).
	F4SE::Init(a_f4se, { .trampoline = true, .trampolineSize = 64 });
	Plugin::Start();

	// Two listeners. F4SE's own messages (kGameDataReady, which lets the ini's probes in) go only to a listener registered
	// for the sender "F4SE": a null sender is F4SE's "all plugins", which leaves F4SE's own out (the first game test of
	// 0.1.0 rc1: the ini's probes never went in). The null one takes other plugins' marks (Dispatch to RECEIVER).
	if (const auto messaging = F4SE::GetMessagingInterface(); !messaging) {
		REX::WARN("EngineTrace: no F4SE messages: the ini's probes wait for a console command, and no marks arrive");
	} else {
		if (!messaging->RegisterListener(Plugin::OnMessage, std::string_view{ "F4SE" })) {
			REX::WARN("EngineTrace: no F4SE messages: the ini's probes wait for a console command");
		}
		if (!messaging->RegisterListener(Plugin::OnMessage, std::string_view{})) {
			REX::WARN("EngineTrace: no other plugins' messages: no marks arrive");
		}
	}
	return true;
}
