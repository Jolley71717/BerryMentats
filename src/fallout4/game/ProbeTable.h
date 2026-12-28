#pragma once

#include "trace/Probe.h"

// Fallout 4's built-in probes (docs/ENGINE-TRACE.md): the engine functions a rig run can count and order, each read by
// hand. Every place the table patches is checked against what 1.11.240 has there first (its bytes, its call's target, its
// vtable slot's function), so a game or a library file that differs gets a refusal in the log, not a patch; another
// plugin's hook found there is stacked on (Trace.cpp, Prepare). src/fallout4/Game.cpp spells each Address Library ID out
// again as a REL::ID with its +RVA (for the engine audit) and checks the two lists agree at compile time;
// tests/EngineTraceTests.cpp checks the table.
//
// Each probe was read in the game's own code (1.11.240, decompiled) before it went in: its prologue, that no jump lands
// inside the bytes moved, and what its arguments are. None of the moved instructions reads memory relative to the
// instruction pointer or branches, so they run the same from the probe's stub.
namespace Trace::Probes
{
	// The table. Each line's evidence, by +RVA in 1.11.240:
	// - Actor_Reset3D +C742F0 (ID 2229913): (actor, char, uint, char queue, int); runs +CA2550 at once, or hands it to
	//   the task queue (+C48730) when asked to queue and the actor's process allows. Prologue mov [rsp+8],rbx.
	// - Actor_Reset3DRun +CA2550 (2230341): (actor, char, uint, uint): the reset itself; called by Actor_Reset3D
	//   (+C74369) and by the task queue's unpack (+C4E1A4), so its thread says which path ran. mov [rsp+18h],rbx.
	// - AIProcess_Update3dModel +D02600 (2231882): (AIProcess*, actor, bool) (Equipment.cpp names it too). mov [rsp+18h],rbp.
	//   Not only on an equip or a 3D change. PlayerCharacter::Update (+D58F50, ID 2232920, slot 0xCF of PlayerCharacter's
	//   vtable +256C938) calls it for the player each time it runs (+D5903F, after mov r8b,1, so only r8's low byte is
	//   the bool). See Actor_MoveStep for why the two count alike.
	// - The player's frame job +C34FA0 (2228929), run from the job lists (+BD6690, +BD694C) on a job thread, calls
	//   +C66160 (2229753) for the player, which calls Actor_MoveStep when the time step is over 0, and then calls the
	//   player's slot 0xCF (call [rax+678h]) unless the camera is the free one. So with only the player about, both
	//   probes count once a frame on that one thread and their counts match. That is the game, not two probes sharing a
	//   counter (tests/EngineTraceTests.cpp checks that each probe's place, stub number and counter are its own).
	// - ReleaseList_4C18D0 +4C18D0 (2200153): (bool): drops a reference on each entry of a global list (stride 0x18) and
	//   empties it; called first by +BD7240 and by +BD4F15, +BD525E. mov [rsp+18h],rbx.
	// - TaskQueue_Drain +C45150 (2229181): (queue, float, uint): runs the task queue's messages under its spin lock; called
	//   from +C3488B (Main::OnIdle, on the main thread), +C356BA (+C35690, which JobList_MainStep calls, so on the
	//   JobListManager thread), +C3660E, +C452AE. mov rax,rsp; mov [rax+8],rbx (7 bytes, two instructions). F4SE hooks this function itself (its task interface, a 6-byte
	//   FF 25 jump written over the start before any plugin loads), so in a game with F4SE the probe always goes in
	//   stacked on that hook (docs/ENGINE-TRACE.md, "TaskQueue_Drain and F4SE's hook").
	// - JobList_MainStep: +BD7240 (2227626), entered and returned from: +4C18D0(0), +DB30D0, +4DF9B0, +C35690, then four
	//   job lists each waited on by +16884A0, then a tail jump to +C34DD0. Its one way in is the 10-byte thunk +BD6D40
	//   (mov rdx,rcx; xor ecx,ecx; jmp +BD7240), reached only through DynamicJobList's handler table (an initialized
	//   .data pointer at +2F31048, handed to the list in +BD44A0); nothing else calls or jumps to +BD7240, and nothing
	//   lands inside the thunk. So the thunk is wrapped: its first two instructions (5 bytes) moved, and the stub calls
	//   +BD6D45 (the jmp) with a frame of its own. +BD7240 takes no stack arguments (sub rsp,28h, then globals only).
	//   The thunk has no ID: BD6CE0's (2227616) + 0x60.
	//   It is not the main thread's. +BD44A0 (2227533) starts one thread named "JobListManager", whose loop is
	//   JobListManager::ServingThread's +BD7430 (2227631, slot 1 of its vtable +255E3B8): woken, it starts each of the
	//   frame's job lists in turn, waits for it, and calls the list's handler (the pointer at +0x10), DynamicJobList's
	//   being the thunk. Main::OnIdle (+C339D0, 2228917) wakes it at +C34035 through +BD5190 (2227537) and waits for it at
	//   +C346BB through +BD51C0 (2227538), culling and updating in between. So +BD7240 runs on that one thread, once a
	//   frame, while the main thread works alongside: `between` takes its spans there (Record.h, Inside). The same list's
	//   other work, +4C18D0, +DB30D0 and +4DF9B0, runs on the main thread through +BD5200 (2227539) when OnIdle takes its
	//   other branch (+C33D58), without the thunk: not seen here.
	// - JobList_Wait +16884A0 (2268879): (job list slot*): spins, then waits on the list's event; 39 callers, many a frame.
	//   Counted, not ordered (its rows would fill the ring in seconds). mov rcx,[rcx]; test rcx,rcx (6 bytes; the jne at +6 is where the stub goes back to).
	// - Actor_Update: Actor's vtable (+25683B0, ID 1455516) slot 0xCF, +C648A0 (2229751): NPCs' and stand-ins' update
	//   (PlayerCharacter's vtable has its own, +D58F50). F4Multiplayer's Puppets hooks the same slot when its first
	//   stand-in is made: either order chains (Trace.cpp, OursAt).
	// - Actor_MoveStep +C66910 (2229759): (actor, float): the movement step, called only from +C66280 in +C66160, whose
	//   callers are +C34FA0 (the player's frame job, above), +DA9FEF and +DB9C42. mov rax,rsp; push rbp; push rdi.
	// - Actor_ApplyMovementDelta +CAB070 (2230460): slot 0xAD of Actor's and PlayerCharacter's vtables (+2568918, +256CEA0),
	//   so an entry probe sees both. mov rax,rsp; mov [rax+10h],rbx.
	// - Actor_SetPosition +C60B50 (2229706): slot 0xCA of both vtables. push rbx; push rsi; sub rsp,28h.
	// - Actor_Swim +CA5F90 (2230399): (actor, bool): sets or clears the swimming flag (0x400 of +0x128). mov [rsp+8],rbx.
	// - Actor_Subgraph_CB3560 +CB3560 (2230557), Actor_WeaponSubgraph_CB37A0 +CB37A0 (2230558): (actor, bool): the actor's
	//   graph and weapon subgraph steps (AIProcess_IsWeaponSubgraphFinishedLoading in the second). push rbp; push rbx;
	//   push rdi; lea rbp,[rsp-47h].
	// - TESQuest_SetStage +66B550 (2207743): (quest, uint16 stage). mov [rsp+10h],rbx.
	// - TESQuest_SetCompleted +66ACE0 (2207732): (quest, bool): sets or clears the completed flag (2 of +0xF4). push rbx;
	//   sub rsp,30h.
	// - QuestEvent_668260 +668260 (2207701): (uint kind, pointer): fills an event and sends it through +6807B0's source.
	//   No direct caller in the decompile (a function-pointer table's). sub rsp,38h; mov [rsp+20h],ecx.
	// - Budget_AddObject +3903E0 (2195107), Budget_RemoveObject +3905A0 (2195108): (budget's ref&) (WorkshopSync.cpp
	//   names both). mov [rsp+20h],rbx.
	// - Actor_GetLevel +C633E0 (2229734) is 16 bytes (two movs and a jmp): not patched at its entry. Its two calls of the
	//   leveled-list code are probed instead: +31939B (2193273 +0x8B) and +317960 (TESLeveledList::CalculateCurrentFormList,
	//   2193259 +0x330), each with the player in rcx (read from +32DD370).
	// - The engine's window-message pumps, counted only (a pump nested in a load, a menu or a video shows there):
	//   +C336B0 (2228915) push rbp; push rbx; push rdi; lea rbp,[rsp-47h]. +C33950 (2228916) mov r11,rsp; sub rsp,68h.
	//   +C3A010 (2228984) push rbx; sub rsp,60h. +C3B030 (2228998) sub rsp,68h; xor r9d,r9d. +C42470 (2229119) sub rsp,68h;
	//   mov rax,[rip+disp32] (the global at +32DD150): the one moved instruction that reads rip-relative, its disp32 (at 7 of
	//   the moved bytes) set again for the stub's place.
	// - F4Multiplayer's marks (mark messages, nothing patched): f4mp_frame, its frame work on the main thread (extra 0
	//   as it begins and 1 as it ends); f4mp_disable, a stand-in or a copy it disables; f4mp_reset3d_queued, a 3D rebuild
	//   it queues. So a plan can check, with `enginetrace between JobList_MainStep`, whether its main-thread work runs
	//   while the job lists do (`concurrent`): never nested in the step, which runs on the JobListManager thread.
	// - papyrus_mark +111CFB0 (2252351): Papyrus's native Debug.Trace: (VM, stack id, no self, the text's BSFixedString const&
	//   in r9, severity on the stack). +111D3F0 (2252355) gives it to the VM under "Debug" and "Trace" (+111E896), and
	//   makes it callable from tasklets (+111E90E: slot 0x1D with true), so the interpreter (+2124780, 2315231) calls it at
	//   once on whichever thread runs the script, main or not. The function itself tests bEnableTrace:Papyrus (+2F3BE18,
	//   off by default) at +111CFBD, after the moved bytes, and nothing on the way to it does (the native call +21012A0,
	//   2314780): the probe sees the text with the game's Papyrus log off. mov [rsp+8],rsi; no jump lands inside it.
	//   Only a text that begins "BM:" leaves a row (PapyrusMarks.h); its tag is the text's number.
	inline constexpr std::array PROBES{
		Entry("Actor_Reset3D", 2229913, 0xC742F0, { 0x48, 0x89, 0x5C, 0x24, 0x08 }, RCX_FORM, RDX_BYTE, true, true, "an actor's 3D reset asked for (runs it or queues it)"),
		Entry("Actor_Reset3DRun", 2230341, 0xCA2550, { 0x48, 0x89, 0x5C, 0x24, 0x18 }, RCX_FORM, RDX_BYTE, true, true, "an actor's 3D reset run (at once or from the task queue)"),
		Entry("AIProcess_Update3dModel", 2231882, 0xD02600, { 0x48, 0x89, 0x6C, 0x24, 0x18 }, RDX_FORM, R8_BYTE, true, true, "an actor's 3D model updated by its AI process"),
		Entry("ReleaseList_4C18D0", 2200153, 0x4C18D0, { 0x48, 0x89, 0x5C, 0x24, 0x18 }, NONE, RCX_BYTE, false, true, "a global list of references released and emptied"),
		Entry("TaskQueue_Drain", 2229181, 0xC45150, { 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08 }, RCX_PTR, NONE, false, true, "the task queue's messages run"),
		Wrap("JobList_MainStep", 2227616, 0x60, 0xBD6D40, { 0x48, 0x8B, 0xD1, 0x33, 0xC9 }, true, "+BD7240, the frame's job lists run and waited on, on the JobListManager thread (extra 0: entered, 1: returned)"),
		Entry("JobList_Wait", 2268879, 0x16884A0, { 0x48, 0x8B, 0x09, 0x48, 0x85, 0xC9 }, RCX_PTR, NONE, false, false, "a job list waited on"),
		Slot("Actor_Update", 1455516, 0x25683B0, 0xCF, 0xC648A0, RCX_FORM, true, false, "an NPC's or a stand-in's update (Actor's vtable)"),
		Entry("Actor_MoveStep", 2229759, 0xC66910, { 0x48, 0x8B, 0xC4, 0x55, 0x57 }, RCX_FORM, NONE, true, false, "an actor's movement step"),
		Entry("Actor_ApplyMovementDelta", 2230460, 0xCAB070, { 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10 }, RCX_FORM, NONE, true, false, "an actor's movement applied"),
		Entry("Actor_SetPosition", 2229706, 0xC60B50, { 0x40, 0x53, 0x56, 0x48, 0x83, 0xEC, 0x28 }, RCX_FORM, NONE, true, false, "an actor placed"),
		Entry("Actor_Swim", 2230399, 0xCA5F90, { 0x48, 0x89, 0x5C, 0x24, 0x08 }, RCX_FORM, RDX_BYTE, true, true, "an actor's swimming set or cleared"),
		Entry("Actor_Subgraph_CB3560", 2230557, 0xCB3560, { 0x40, 0x55, 0x53, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9 }, RCX_FORM, RDX_BYTE, true, true, "an actor's graph step"),
		Entry("Actor_WeaponSubgraph_CB37A0", 2230558, 0xCB37A0, { 0x40, 0x55, 0x53, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9 }, RCX_FORM, RDX_BYTE, true, true, "an actor's weapon subgraph step"),
		Entry("TESQuest_SetStage", 2207743, 0x66B550, { 0x48, 0x89, 0x5C, 0x24, 0x10 }, RCX_FORM, RDX_WORD, false, true, "a quest's stage set (extra: the stage)"),
		Entry("TESQuest_SetCompleted", 2207732, 0x66ACE0, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x30 }, RCX_FORM, RDX_BYTE, false, true, "a quest's completed flag set or cleared"),
		Entry("QuestEvent_668260", 2207701, 0x668260, { 0x48, 0x83, 0xEC, 0x38, 0x89, 0x4C, 0x24, 0x20 }, RDX_PTR, RCX_INT, false, true, "a quest event sent (extra: its kind)"),
		Entry("Budget_AddObject", 2195107, 0x3903E0, { 0x48, 0x89, 0x5C, 0x24, 0x20 }, RCX_FORM, NONE, false, true, "a workshop budget's object added"),
		Entry("Budget_RemoveObject", 2195108, 0x3905A0, { 0x48, 0x89, 0x5C, 0x24, 0x20 }, RCX_FORM, NONE, false, true, "a workshop budget's object removed"),
		Call("Actor_GetLevel_31939B", 2193273, 0x8B, 0x31939B, 0xC633E0, RCX_FORM, true, "the player's level read by the leveled-list code at +31939B"),
		Call("Actor_GetLevel_317960", 2193259, 0x330, 0x317960, 0xC633E0, RCX_FORM, true, "the player's level read by CalculateCurrentFormList at +317960"),
		Entry("Pump_C336B0", 2228915, 0xC336B0, { 0x40, 0x55, 0x53, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xB9 }, NONE, NONE, false, false, "the engine pumps window messages (+C336B0)"),
		Entry("Pump_C33950", 2228916, 0xC33950, { 0x4C, 0x8B, 0xDC, 0x48, 0x83, 0xEC, 0x68 }, NONE, NONE, false, false, "the engine pumps window messages (+C33950)"),
		Entry("Pump_C3A010", 2228984, 0xC3A010, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x60 }, NONE, NONE, false, false, "the engine pumps window messages (+C3A010)"),
		Entry("Pump_C3B030", 2228998, 0xC3B030, { 0x48, 0x83, 0xEC, 0x68, 0x45, 0x33, 0xC9 }, NONE, NONE, false, false, "the engine pumps window messages (+C3B030)"),
		Entry("Pump_C42470", 2229119, 0xC42470, { 0x48, 0x83, 0xEC, 0x68, 0x48, 0x8B, 0x05, 0xD5, 0xAC, 0x69, 0x02 }, NONE, NONE, false, false, "the engine pumps window messages (+C42470)", 7),
		Entry("papyrus_mark", 2252351, 0x111CFB0, { 0x48, 0x89, 0x74, 0x24, 0x08 }, NONE, NONE, false, true, "a script's Debug.Trace(\"BM: name\") (tag: the name's number)"),
		Mark("f4mp_frame", MarkId::kFrame, false, "F4Multiplayer's frame work on the main thread (extra 0: begins, 1: ends)"),
		Mark("f4mp_disable", MarkId::kDisable, true, "a stand-in or a copy disabled by F4Multiplayer"),
		Mark("f4mp_reset3d_queued", MarkId::kReset3DQueued, true, "a 3D rebuild queued by F4Multiplayer"),
		Mark("f4mp_drop3d_hold", MarkId::kDrop3DHold, true, "a 3D drop held by F4Multiplayer (reserved)"),
		Mark("f4mp_drop3d_release", MarkId::kDrop3DRelease, true, "a held 3D drop let go (reserved)"),
	};

	static_assert(MarkIn(PROBES, MarkId::kFrame) < PROBES.size() && MarkIn(PROBES, MarkId::kDrop3DRelease) < PROBES.size());
}
