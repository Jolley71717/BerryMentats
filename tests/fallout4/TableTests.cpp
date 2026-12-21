// The Fallout 4 build's own tests: its probe table's lines that a rig run depends on, F4Multiplayer's marks through the
// filter, and the spans (a wrap probe, f4mp_frame) that `between` takes.

#include "Test.h"

#include "trace/Mark.h"
#include "trace/Probes.h"
#include "trace/Record.h"

namespace
{
	using Trace::Probes::COUNT;
	using Trace::Probes::PROBES;

	std::uint16_t Index(std::string_view a_name)
	{
		const auto i = Trace::Probes::Find(a_name);
		REQUIRE(i < COUNT);
		return static_cast<std::uint16_t>(i);
	}
}

TEST("Fallout 4: the two probes that matched on a rig run count apart, and the table keeps arguments at their own widths")
{
	using Trace::Probes::As;
	// The game calls both once a frame for the player, as ProbeTable.h says.
	Trace::Recorder r;
	r.on = 1;
	r.Select(Index("Actor_MoveStep"), true);
	r.Select(Index("AIProcess_Update3dModel"), true);
	r.Record(Index("Actor_MoveStep"), 1, 100, false, 0x14, 0);
	CHECK(r.Read(Index("Actor_MoveStep")).calls == 1);
	CHECK(r.Read(Index("AIProcess_Update3dModel")).calls == 0);
	CHECK(PROBES[Index("AIProcess_Update3dModel")].extra.as == As::kByte);
	CHECK(PROBES[Index("TESQuest_SetStage")].extra.as == As::kWord);
	CHECK(PROBES[Index("QuestEvent_668260")].extra.as == As::kInt);
}

TEST("Fallout 4: the players filter leaves F4Multiplayer's marks alone")
{
	Trace::Recorder r;
	r.on = 1;
	const auto disable = Trace::Probes::FindMark(static_cast<std::uint32_t>(Trace::MarkId::kDisable));
	const auto queued = Trace::Probes::FindMark(static_cast<std::uint32_t>(Trace::MarkId::kReset3DQueued));
	r.Select(disable, true);
	r.Select(queued, true);
	r.filter.Players();
	const std::array<std::uint32_t, 2> players{ 0x14, 0xFF000900 };
	r.filter.SetPlayers(players);
	// Marks for an encounter copy, or a stand-in already off the list, are kept: they are what `between` looks for.
	r.Record(disable, 2, 1, true, 0xFF000801, 0);
	r.Record(queued, 2, 1, true, 0xFF000A00, 0);
	CHECK(r.Read(disable).calls == 1);
	CHECK(r.Read(disable).filtered == 0);
	CHECK(r.Read(queued).calls == 1);
}

TEST("EngineTrace: between takes each span on the thread that ran it, and counts other threads' rows as concurrent")
{
	const auto step = Index("JobList_MainStep");
	const auto disable = static_cast<std::uint16_t>(Trace::Probes::FindMark(static_cast<std::uint32_t>(Trace::MarkId::kDisable)));
	const auto queued = static_cast<std::uint16_t>(Trace::Probes::FindMark(static_cast<std::uint32_t>(Trace::MarkId::kReset3DQueued)));
	// The game's: JobList_MainStep runs on the JobListManager thread (+BD7430), F4Multiplayer's marks on the main thread.
	constexpr std::uint32_t MAIN = 100, JOBS = 200, OTHER = 300;
	std::vector<Trace::Row> rows;
	std::uint64_t           seq = 0;
	const auto              add = [&](std::uint16_t a_probe, std::uint32_t a_frame, std::uint32_t a_thread, std::uint32_t a_extra) {
        rows.push_back({ .seq = seq++, .frame = a_frame, .thread = a_thread, .extra = a_extra, .probe = a_probe, .main = a_thread == MAIN });
	};
	add(step, 0, JOBS, 1);      // a return whose entry the ring no longer has: open, not a span
	add(disable, 0, MAIN, 0);   // outside any span
	add(step, 1, JOBS, 0);      // span 1, on the job thread
	add(queued, 1, MAIN, 0);    // the main thread's, in span 1's time: concurrent, not inside
	add(step, 1, JOBS, 1);
	add(disable, 1, MAIN, 0);   // between spans: fine
	add(step, 2, JOBS, 0);      // span 2, split by the frame count
	add(disable, 2, JOBS, 0);   // inside span 2, on its own thread
	add(disable, 2, OTHER, 0);  // a third thread's: concurrent
	add(step, 3, JOBS, 1);
	add(step, 3, JOBS, 0);      // entered, not returned yet: open
	const std::array<std::size_t, 2> ours{ disable, queued };
	const auto                       between = Trace::Inside(rows, step, ours);
	CHECK(between.spans == 2);
	CHECK(between.inside == 1);
	CHECK(between.concurrent == 2);
	CHECK(between.split == 1);
	CHECK(between.open == 2);
	CHECK(between.threads == 1);
	CHECK(between.onMain == 0);
	CHECK(between.firstInside == std::optional<std::uint32_t>{ 2 });
	CHECK(Trace::Describe(between, "JobList_MainStep", {}) ==
		  "between JobList_MainStep spans=2 inside=1 concurrent=2 split=1 open=2 stale=0 threads=1 onMain=0 firstInside=2 firstProbe=f4mp_disable dropped=0 lost=0 verdict=fail");

	// Without the inside row: a pass, but only with spans and a whole ring. The main thread's rows during the step stay
	// concurrent: a pass says nothing nested in the step, not that nothing ran alongside it.
	std::erase_if(rows, [&](const Trace::Row& a_row) { return a_row.thread == JOBS && a_row.probe == disable; });
	const auto clean = Trace::Inside(rows, step, ours);
	CHECK(clean.concurrent == 2);
	CHECK(Trace::Describe(clean, "JobList_MainStep", {}).ends_with("verdict=pass"));
	CHECK(Trace::Describe(clean, "JobList_MainStep", { .dropped = 1 }).ends_with("dropped=1 lost=0 verdict=unproven"));
	CHECK(Trace::Describe(Trace::Inside({}, step, ours), "JobList_MainStep", {}).ends_with(
		"spans=0 inside=0 concurrent=0 split=0 open=0 stale=0 threads=0 onMain=0 firstInside=none firstProbe=none dropped=0 lost=0 verdict=empty"));

	// A span on the main thread (f4mp_frame's) counts as before: the main thread's rows in it are inside.
	const auto frame = static_cast<std::uint16_t>(Trace::Probes::FindMark(static_cast<std::uint32_t>(Trace::MarkId::kFrame)));
	rows.clear();
	add(frame, 5, MAIN, 0);
	add(disable, 5, MAIN, 0);
	add(queued, 5, JOBS, 0);
	add(frame, 5, MAIN, 1);
	const auto onMain = Trace::Inside(rows, frame, ours);
	CHECK(onMain.spans == 1);
	CHECK(onMain.onMain == 1);
	CHECK(onMain.inside == 1);
	CHECK(onMain.concurrent == 1);

	// Spans on two threads at once are each their own: a row is inside only on its own thread's open span.
	rows.clear();
	add(step, 6, JOBS, 0);
	add(step, 6, OTHER, 0);
	add(disable, 6, OTHER, 0);  // inside OTHER's span
	add(step, 6, JOBS, 1);
	add(disable, 6, JOBS, 0);   // JOBS's span is over, OTHER's still open: concurrent
	add(step, 6, OTHER, 1);
	const auto two = Trace::Inside(rows, step, ours);
	CHECK(two.spans == 2);
	CHECK(two.threads == 2);
	CHECK(two.inside == 1);
	CHECK(two.concurrent == 1);
	CHECK(two.open == 0);

	// A begin that never returned (an exception out of +BD7240) and isn't its thread's last: every row after it on that
	// thread looked inside, so the check is unproven, not failed. The last begin, still open, is only a span in progress.
	std::vector<Trace::Row> stuck;
	std::uint64_t           n = 0;
	const auto              put = [&](std::uint16_t a_probe, std::uint32_t a_frame, std::uint32_t a_extra) {
        stuck.push_back({ .seq = n++, .frame = a_frame, .thread = JOBS, .extra = a_extra, .probe = a_probe });
	};
	put(step, 1, 0);  // never returns
	put(step, 2, 0);
	put(disable, 2, 0);
	put(step, 2, 1);
	put(step, 3, 0);  // in progress
	const auto abandoned = Trace::Inside(stuck, step, ours);
	CHECK(abandoned.stale == 1);
	CHECK(abandoned.open == 1);
	CHECK(Trace::Describe(abandoned, "JobList_MainStep", {}).ends_with("verdict=unproven"));
	stuck.erase(stuck.begin());
	const auto inProgress = Trace::Inside(stuck, step, ours);
	CHECK(inProgress.stale == 0);
	CHECK(inProgress.open == 1);
	CHECK(Trace::Describe(inProgress, "JobList_MainStep", {}).ends_with("verdict=fail"));
}
