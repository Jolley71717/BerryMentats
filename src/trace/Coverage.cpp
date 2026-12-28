#include "trace/Coverage.h"

#include "trace/Game.h"
#include "trace/Host.h"
#include "trace/Marks.h"
#include "trace/Trace.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <string>
#include <vector>

namespace Trace::Coverage
{
	namespace
	{
		constexpr std::string_view USAGE = "error: usage: enginetrace ran [start | action | again | stop [all]]";

		// Made at the first `ran start` and never freed (Marks.h says why). The game's exe never moves, so its functions are
		// chosen once.
		struct Session
		{
			Session(Core& a_core, Choice a_choice) :
				out(std::move(a_choice.out)),
				book(const_cast<std::uint8_t*>(a_core.GameImage().base), std::move(a_choice.starts)),
				// The game's counter itself: the core's own is there only once a probe went in.
				marks(book, a_core.MainThread(), Game::FrameCount())
			{}

			std::vector<LeftOut> out;
			Book                 book;
			Marks                marks;
			std::uint64_t        start = 0;  // the clock as the marks went in at `ran start`
		};
		std::atomic<Session*> session{ nullptr };

		// The game quitting with marks in. Its own exit still runs some of its functions, and other plugins' too, after this
		// DLL has been told to go.
		struct AtExit
		{
			~AtExit()
			{
				if (const auto s = session.load()) {
					s->marks.TakeOutAtExit();
				}
			}
		} atExit;

		std::string FileName() { return std::format("{}-ran.csv", RECEIVER); }

		// Functions by address, in the log, some to a line.
		void LogThose(Host& a_host, std::string_view a_what, const std::vector<std::uint32_t>& a_rvas)
		{
			constexpr std::size_t PER_LINE = 32;
			for (std::size_t i = 0; i < a_rvas.size(); i += PER_LINE) {
				std::string line = std::format("EngineTrace: ran: {}:", a_what);
				for (std::size_t j = i; j < (std::min)(a_rvas.size(), i + PER_LINE); ++j) {
					line += std::format(" +{:X}", a_rvas[j]);
				}
				a_host.Info(line);
			}
		}

		std::string Status(const Session* a_session)
		{
			if (!a_session) {
				return "ran marks=out (enginetrace ran start)";
			}
			const auto& book = a_session->book;
			const auto  all = book.Notes().size();
			const auto  background = book.Background();
			const auto  notWatched = a_session->out.size() + a_session->marks.LastPut().foreign;
			return std::format("ran marks={} phase={} functions={} notWatched={} notRun={} background={} action={}", a_session->marks.In() ? "in" : "out",
				book.HasAction() ? "action" : "background", book.Size() + a_session->out.size(), notWatched, book.Size() - a_session->marks.LastPut().foreign - all, background, all - background);
		}

		std::string Put(Core& a_core, Session& a_session, bool a_again)
		{
			if (const auto why = a_session.marks.Put(a_again); !why.empty()) {
				return std::format("error: no mark put in: {}", why);
			}
			if (!a_again) {
				a_session.start = a_session.marks.PutAt();
			}
			auto& host = a_core.GetHost();
			LogThose(host, "not watched, an int3 of somebody else's is there", a_session.book.Foreign());
			host.Flush();
			return std::format("{} marked={} stoppedMs={:.1f}{}", Status(&a_session), a_session.marks.LastPut().in, a_session.marks.StoppedMs(),
				a_again ? "" : " (let the game idle, then enginetrace ran action)");
		}

		std::string Start(Core& a_core)
		{
			if (!a_core.DataReady()) {
				// Other plugins are still putting their hooks in: one that copied an int3 into its trampoline would crash the
				// game at the first call.
				return "error: not before the game's data is loaded";
			}
			auto s = session.load();
			if (s && s->marks.In()) {
				return "error: the marks are in already (enginetrace ran action, again or stop)";
			}
			if (!s) {
				const auto& image = a_core.GameImage();
				auto        choice = Choose(image, [&](std::uint32_t a_rva) { return Marks::Executable(image.Address(a_rva)); });
				if (choice.starts.empty()) {
					return "error: the exe's .pdata names no function";
				}
				std::vector<std::uint32_t> handlers, notCode;
				for (const auto& out : choice.out) {
					(out.why == LeftOut::Why::kHandler ? handlers : notCode).push_back(out.rva);
				}
				LogThose(a_core.GetHost(), "not watched, the exe's own exception handlers", handlers);
				LogThose(a_core.GetHost(), "not watched, not in memory that runs", notCode);
				s = new Session(a_core, std::move(choice));
				session.store(s);
			}
			return Put(a_core, *s, false);
		}

		std::string Stop(Core& a_core, Session& a_session, bool a_all)
		{
			auto&      host = a_core.GetHost();
			const bool wereIn = a_session.marks.In();
			if (const auto why = a_session.marks.TakeOut(); !why.empty()) {
				return std::format("error: the marks are still in: {}", why);
			}
			if (wereIn) {
				LogThose(host, "written over by another DLL while marked, not watched from then on", a_session.book.Lost());
			}
			const auto& book = a_session.book;
			const bool  all = a_all || !book.HasAction();
			const auto& modules = a_core.Modules();
			const auto  lines = Lines(
                book, all, a_session.start, a_core.TicksPerMicrosecond(),
                [&](std::uint32_t a_rva) {
                    Called called{ .id = Game::IdAt(a_rva) };
                    if (called.id) {
                        called.name = a_core.NameOfId(*called.id);
                    }
                    return called;
                },
                [&](std::uint64_t a_address) { return modules.Describe(a_address); });
			const bool written = host.WriteRows(FileName(), lines);
			host.Flush();
			const auto status = Status(&a_session);
			return written ? std::format("{} wrote={} ({}) file={}", status, lines.size() - 1, book.HasAction() ? (all ? "background and action" : "action") : "background", FileName())
			               : std::format("error: {} could not be written (open in another program?), enginetrace ran stop tries again; {}", FileName(), status);
		}
	}

	bool MarksIn() noexcept
	{
		const auto s = session.load();
		return s && s->marks.In();
	}

	std::string Command(Core& a_core, std::span<const Word> a_words)
	{
		const auto verb = ParseVerb(a_words);
		if (!verb) {
			return std::string{ USAGE };
		}
		const auto s = session.load();
		if (*verb == Verb::kStatus) {
			return Status(s);
		}
		if (*verb == Verb::kStart) {
			return Start(a_core);
		}
		if (!s) {
			return "error: nothing marked yet (enginetrace ran start)";
		}
		switch (*verb) {
		case Verb::kAction:
			if (!s->marks.In()) {
				return "error: the marks are out (enginetrace ran start, or ran again for the last action's functions)";
			}
			s->book.Action();
			return Status(s);
		case Verb::kAgain:
			if (!s->book.HasAction()) {
				return "error: no action yet to run again (enginetrace ran action)";
			}
			return Put(a_core, *s, true);
		default:
			return Stop(a_core, *s, *verb == Verb::kStopAll);
		}
	}
}
