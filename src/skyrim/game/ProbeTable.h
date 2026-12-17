#pragma once

#include "trace/Probe.h"

// Skyrim Special Edition's built-in probes (docs/ENGINE-TRACE.md), each read by hand in the game's own code (1.7.104,
// decompiled and disassembled) before it went in: its prologue, that no jump lands inside the bytes moved, and what its
// arguments are. Every place is checked against what 1.7.104 has there before it is patched, so a game or a library file
// that differs gets a refusal in the log, not a patch; another plugin's hook found there is stacked on (Trace.cpp,
// Prepare). src/skyrim/Game.cpp spells each Address Library ID out again as a REL::ID with its +RVA and checks the two
// lists agree at compile time; tests/EngineTraceTests.cpp checks the table, and against the exe when there is one.
//
// None of the moved instructions reads memory relative to the instruction pointer or branches, so they run the same from
// the probe's stub.
namespace Trace::Probes
{
	// The table. Each line's evidence, by +RVA in 1.7.104:
	// - Main_Update +658870 (ID 36564): (Main*): the frame's update, called once round each main loop (+651300 at +651460,
	//   +654480 at +65459F) on the main thread, while the window is active. The plugin's own frame call is inside it
	//   (src/skyrim/Plugin.cpp). Counted, not ordered. mov rax,rsp; push rbp; push r12.
	// - Actor_DoReset3D +739A40 (40255): (actor, bool): an actor's 3D reset. With the bool set it first drops what the
	//   actor's body is told of its weight; then it calls AIProcess_Update3DModel (+739BD7) at once, or hands the actor to
	//   a queue (+668B50) when +6E49E0 says so. push rbp; push rsi; push rdi; sub rsp,30h.
	// - AIProcess_Update3DModel +6F6720 (39395): (AIProcess*, actor): does what the process has marked to be done again
	//   (the flags +724600 sets), the head among them: it calls NPC_LoadHead with the actor's base (actor +0x40) at +6F692B.
	//   17 callers. push rbp; push rsi; push rdi; push r12.
	// - NPC_LoadHead +3C3B70 (24731): (npc, the head node to fill, where its parts go): the npc's head for an actor. Only
	//   for a race with a FaceGen head (its flags at +0x108, bit 1). With bUseFaceGenPreprocessedHeads on and no head part
	//   changed at run time (+3C8D90 gives 0) it asks NPC_LoadHeadFile first and is done when that finds one; else it
	//   calls Head_Build with the paint step on. push rsi; push rdi; push r14.
	// - NPC_LoadHeadFile +3C2EC0 (24727): (npc, the node, the parts): the head from the ready-made file in the game's
	//   FaceGen data, if the npc has one. A head that comes from here never reaches the paint step: a row of this probe
	//   with no Head_Build after it is that case. mov rax,rsp; mov [rax+18h],r8.
	// - Head_Build +3E7D10 (25366): (race, the node to fill, npc or null, bool, bool): a head put together from the npc's
	//   head parts (+432B90), then, with the first bool set (r9's low byte, the row's extra), Head_PrepareParts. Called by
	//   NPC_LoadHead and by +3C4DC0, both with the bool set. mov rax,rsp; mov [rax+20h],r9b.
	// - Head_PrepareParts +433050 (26837): (manager, the parts' array, node, npc): Head_PreparePart for each part there is;
	//   called by Head_Build only (+3E806F). push rsi; push rdi; push r12.
	// - Head_PreparePart +433120 (26838, CommonLibSSE-NG's BSFaceGenManager::PrepareHeadPartForShaders): (manager, node,
	//   head part, npc): the step that gives a head part its textures and colours, the face's paint among them. Called by
	//   Head_PrepareParts (+4330CD), and by +43D490 (+43D58E), which changes one head part of an actor. mov [rsp+8],rcx.
	// The head probes' tag is the npc's form ID (the actor's base, not the reference), which no actor filter can match, so
	// `enginetrace only` leaves them alone. The player's npc is 7.
	inline constexpr std::array PROBES{
		Entry("Main_Update", 36564, 0x658870, { 0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54 }, NONE, NONE, false, false, "the frame's update on the main thread"),
		Entry("Actor_DoReset3D", 40255, 0x739A40, { 0x40, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x30 }, RCX_FORM, RDX_BYTE, true, true, "an actor's 3D reset (extra: with its weight)"),
		Entry("AIProcess_Update3DModel", 39395, 0x6F6720, { 0x40, 0x55, 0x56, 0x57, 0x41, 0x54 }, RDX_FORM, NONE, true, true, "an actor's 3D model updated by its AI process"),
		Entry("NPC_LoadHead", 24731, 0x3C3B70, { 0x40, 0x56, 0x57, 0x41, 0x56 }, RCX_FORM, NONE, false, true, "an npc's head asked for (tag: the npc)"),
		Entry("NPC_LoadHeadFile", 24727, 0x3C2EC0, { 0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x40, 0x18 }, RCX_FORM, NONE, false, true, "an npc's ready-made head file looked for (tag: the npc)"),
		Entry("Head_Build", 25366, 0x3E7D10, { 0x48, 0x8B, 0xC4, 0x44, 0x88, 0x48, 0x20 }, R8_FORM, R9_BYTE, false, true, "a head built from its parts (tag: the npc; extra: 1 with the paint step)"),
		Entry("Head_PrepareParts", 26837, 0x433050, { 0x40, 0x56, 0x57, 0x41, 0x54 }, R9_FORM, NONE, false, true, "a built head's parts painted (tag: the npc)"),
		Entry("Head_PreparePart", 26838, 0x433120, { 0x48, 0x89, 0x4C, 0x24, 0x08 }, R9_FORM, R8_FORM, false, true, "the face paint step for one head part (tag: the npc; extra: the part)"),
	};
}
