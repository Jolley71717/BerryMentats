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
	//
	// Swim, jump and land, mount, sit: the paths a real player takes, for a co-op mod's copies to go through the same.
	// - Actor_Update +67A7E0 (37348, Actor's and Character's vtable slot 0xAD; PlayerCharacter's own update +745200 calls
	//   it): with a controller, it reads how deep the actor is in water (+685C30) and, deep enough, sets the controller's
	//   kShouldersUnderWater flag (0x800000 at +0x218). Then it calls Actor_SetSwimming three ways: at +67B337 (Swim_In) with
	//   1 and wanted state 5 (swimming, +0x21C), at +67B5DB (Swim_Out) with 0 once the controller is on ground or
	//   asked out (wanted state 0), and at +67B713 (Swim_WaterWalk) when the actor walks on water. mov rax,rsp; push rbp; push rsi.
	// - Actor_UpdateMovement +67BAC0 (37350): (actor, seconds): calls Actor_MoveStep +67C380 (37356) at +67BBBB, which
	//   moves the actor by its controller. Both mov rax,rsp; push rbp; push rsi.
	// - Water_HeldByWater +2F5930 (19842): whether the object's water data (+0x68) holds it up (+0x2A above 0). mov rdx,[rcx+68h]; xor eax,eax.
	// - Actor_SetSwimming +6AE890 (37946): (actor, bool): the actor state's swim bit (0x400); when it changes, the player
	//   is told through +7AE440 and any other actor through an action. Its five callers each have a call probe
	//   (the three above, and +744699 and +75DE28 in two of the player's functions), so it has no entry probe of its own.
	// - JumpHandler_Button +7B3150 (42423, JumpHandler's vtable slot 6): the jump key: on foot, Actor_Jump for the player.
	// - Actor_Jump +675110 (37257): (actor): asks the animation graph to jump (the player through +7AE440, others through
	//   an action), and if it took, starts the controller's jump +10645E0 (78262: wanted state 1, the height) at +6752BA.
	// - JumpAnim_Event +7CF1E0 (42892, JumpAnimEventHandler's slot 1): (handler, actor): the graph's jump event also
	//   starts the controller's jump, at +7CF269.
	// - CharState_Jumping +10C8030 (80102, bhkCharacterStateJumping's slot 8): (state, controller): the jump's push up,
	//   with kJumping (0x2000), then wanted state 2 (in the air).
	// - Controller_Land +10C7D71, in bhkCharacterStateInAir's update +10C7CC0 (80098): with the support flag (0x100) set,
	//   the in-air state asks for on-ground (0), sets kHitDamage (0x80), and that call takes it.
	//   The call is to +1065F00 (78280), which keeps the state left (+0x200) and sets the wanted state to 11 (none).
	// - Actor_FallDamage +6BD530 (38273): (actor, ...): fall damage from the fall's height; called as the actor sees
	//   kHitDamage after a move (+6B21B0, Actor's move-finished sink), and by +679990. push rbx; sub rsp,40h.
	// - Actor_CanMount +6D3720 (38706): (rider, mount). Actor_Mount +6ABE40 (37905): (rider, mount): gives the rider a
	//   package (type 0x29) on the mount. Actor_Dismount +6AC260 (37906): (rider).
	// - Furniture_Activate +26F340 (17420, TESFurniture's vtable slot 0x37): (furniture, its reference, who): it is also
	//   entered for NPCs, but acts only for the player. Not seated: Player_UseFurniture +749750 (40486), which gives the
	//   player a package (type 6) on it; seated: the player's vtable slot 0xDE, Player_GetUp +749990 (40487), which
	//   calls Actor_GetUp +691370 (37569): off a mount by Actor_Dismount, out of furniture by a package (type 0x1A).
	// - Actor_SetSitState +6C2CC0 (38395) and Player_SetSitState +75E4A0 (40735): ActorState's vtable slot 20 (the
	//   player's own): the sit and sleep state (bits 14 to 17 of +0xC8). Their tag is the ActorState (actor + 0xC0).
	inline constexpr std::array PROBES{
		Entry("Main_Update", 36564, 0x658870, { 0x48, 0x8B, 0xC4, 0x55, 0x41, 0x54 }, NONE, NONE, false, false, "the frame's update on the main thread"),
		Entry("Actor_DoReset3D", 40255, 0x739A40, { 0x40, 0x55, 0x56, 0x57, 0x48, 0x83, 0xEC, 0x30 }, RCX_FORM, RDX_BYTE, true, true, "an actor's 3D reset (extra: with its weight)"),
		Entry("AIProcess_Update3DModel", 39395, 0x6F6720, { 0x40, 0x55, 0x56, 0x57, 0x41, 0x54 }, RDX_FORM, NONE, true, true, "an actor's 3D model updated by its AI process"),
		Entry("NPC_LoadHead", 24731, 0x3C3B70, { 0x40, 0x56, 0x57, 0x41, 0x56 }, RCX_FORM, NONE, false, true, "an npc's head asked for (tag: the npc)"),
		Entry("NPC_LoadHeadFile", 24727, 0x3C2EC0, { 0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x40, 0x18 }, RCX_FORM, NONE, false, true, "an npc's ready-made head file looked for (tag: the npc)"),
		Entry("Head_Build", 25366, 0x3E7D10, { 0x48, 0x8B, 0xC4, 0x44, 0x88, 0x48, 0x20 }, R8_FORM, R9_BYTE, false, true, "a head built from its parts (tag: the npc; extra: 1 with the paint step)"),
		Entry("Head_PrepareParts", 26837, 0x433050, { 0x40, 0x56, 0x57, 0x41, 0x54 }, R9_FORM, NONE, false, true, "a built head's parts painted (tag: the npc)"),
		Entry("Head_PreparePart", 26838, 0x433120, { 0x48, 0x89, 0x4C, 0x24, 0x08 }, R9_FORM, R8_FORM, false, true, "the face paint step for one head part (tag: the npc; extra: the part)"),
		// Swim, jump and land, mount, sit (the comment above the table).
		Entry("Actor_Update", 37348, 0x67A7E0, { 0x48, 0x8B, 0xC4, 0x55, 0x56 }, RCX_FORM, NONE, true, false, "an actor's update, each frame for each actor in the high process (counted)"),
		Entry("Actor_UpdateMovement", 37350, 0x67BAC0, { 0x48, 0x8B, 0xC4, 0x55, 0x56 }, RCX_FORM, NONE, true, false, "an actor's movement for a frame (counted)"),
		Entry("Actor_MoveStep", 37356, 0x67C380, { 0x48, 0x8B, 0xC4, 0x55, 0x56 }, RCX_FORM, NONE, true, false, "an actor moved by its controller for a frame (counted)"),
		Entry("Water_HeldByWater", 19842, 0x2F5930, { 0x48, 0x8B, 0x51, 0x68, 0x33, 0xC0 }, RCX_PTR, NONE, false, false, "whether something is held up by water (counted)"),
		Call("Swim_In", 37348, 0xB57, 0x67B337, 0x6AE890, RCX_FORM, true, "Actor_Update puts an actor deep enough in water into the swim"),
		Call("Swim_Out", 37348, 0xDFB, 0x67B5DB, 0x6AE890, RCX_FORM, true, "Actor_Update takes an actor out of the swim"),
		Call("Swim_WaterWalk", 37348, 0xF33, 0x67B713, 0x6AE890, RCX_FORM, true, "Actor_Update's swim call for an actor that walks on water"),
		Call("Swim_Player_744699", 40445, 0x99, 0x744699, 0x6AE890, RCX_FORM, true, "+744600 (the player's, called by +743090) takes the player out of the swim"),
		Call("Swim_Player_75DE28", 40725, 0x68, 0x75DE28, 0x6AE890, RCX_FORM, true, "+75DDC0 takes the player out of the swim"),
		Entry("JumpHandler_Button", 42423, 0x7B3150, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 }, NONE, NONE, false, true, "the player's jump key"),
		Entry("Actor_Jump", 37257, 0x675110, { 0x48, 0x8B, 0xC4, 0x57, 0x48, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00 }, RCX_FORM, NONE, true, true, "an actor asked to jump"),
		Call("Jump_ByActor", 37257, 0x1AA, 0x6752BA, 0x10645E0, RCX_PTR, false, "Actor_Jump starts the controller's jump (tag: the controller)"),
		Entry("JumpAnim_Event", 42892, 0x7CF1E0, { 0x48, 0x89, 0x5C, 0x24, 0x08 }, RDX_FORM, NONE, true, true, "the animation graph's jump event for an actor"),
		Call("Jump_ByAnimEvent", 42892, 0x89, 0x7CF269, 0x10645E0, RCX_PTR, false, "the jump event starts the controller's jump (tag: the controller)"),
		Entry("CharState_Jumping", 80102, 0x10C8030, { 0x40, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 }, RDX_PTR, NONE, false, true, "the controller's jumping state: the push up, then in the air (tag: the controller)"),
		Call("Controller_Land", 80098, 0xB1, 0x10C7D71, 0x1065F00, RCX_PTR, false, "the in-air state found ground: the controller takes on-ground (tag: the controller)"),
		Entry("Actor_FallDamage", 38273, 0x6BD530, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x40 }, RCX_FORM, NONE, true, true, "an actor's fall damage worked out as it lands"),
		Entry("Actor_CanMount", 38706, 0x6D3720, { 0x48, 0x89, 0x5C, 0x24, 0x08 }, RCX_FORM, RDX_FORM, true, true, "whether an actor can mount (extra: the mount)"),
		Entry("Actor_Mount", 37905, 0x6ABE40, { 0x4C, 0x8B, 0xDC, 0x53, 0x55 }, RCX_FORM, RDX_FORM, true, true, "an actor mounts (extra: the mount)"),
		Entry("Actor_Dismount", 37906, 0x6AC260, { 0x40, 0x55, 0x53, 0x56, 0x57 }, RCX_FORM, NONE, true, true, "an actor gets off its mount"),
		Entry("Furniture_Activate", 17420, 0x26F340, { 0x48, 0x8B, 0xC4, 0x57, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00 }, RDX_FORM, R8_FORM, false, true, "furniture activated (tag: its reference; extra: who)"),
		Entry("Player_UseFurniture", 40486, 0x749750, { 0x48, 0x8B, 0xC4, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 }, RCX_FORM, RDX_FORM, true, true, "the player given the package to use furniture (extra: its reference)"),
		Entry("Actor_GetUp", 37569, 0x691370, { 0x4C, 0x8B, 0xDC, 0x56, 0x57 }, RCX_FORM, NONE, true, true, "an actor gets up from furniture or off its mount"),
		Entry("Player_GetUp", 40487, 0x749990, { 0x40, 0x53, 0x48, 0x83, 0xEC, 0x20 }, RCX_FORM, NONE, true, true, "the player gets up"),
		Entry("Actor_SetSitState", 38395, 0x6C2CC0, { 0x81, 0x61, 0x08, 0xFF, 0x3F, 0xFC, 0xFF }, RCX_PTR, RDX_INT, false, true, "an actor's sit and sleep state set (tag: its state; extra: the state)"),
		Entry("Player_SetSitState", 40735, 0x75E4A0, { 0x48, 0x83, 0xEC, 0x28, 0x81, 0x61, 0x08, 0xFF, 0x3F, 0xFC, 0xFF }, RCX_PTR, RDX_INT, false, true, "the player's sit and sleep state set (tag: its state; extra: the state)"),
		// A script's own mark (trace/PapyrusMarks.h). +A1FA00 (ID 55391) is the native +A1FBF0 (ID 55394) makes as "Debug"'s
		// "Trace", (VM, stack id, self, text, severity) with the text a BSFixedString const& in r9, called by +A22050 (ID 55424)
		// for a script. The probe's bytes come before its test of bEnableTrace:Papyrus (+20BCBC8, ID 383766, at +0xD), so a
		// mark is seen with the game's Papyrus log off. Scripts may call it from any of the VM's threads (+14B2260, ID 104789).
		// TraceStack is the next function, +A1FAA0 (ID 55392): not a mark.
		Entry("papyrus_mark", 55391, 0xA1FA00, { 0x48, 0x89, 0x5C, 0x24, 0x08 }, NONE, NONE, false, true, "a script's Debug.Trace(\"BM: name\") (tag: the name's number)"),
	};
}
