#include "world/world_server_cli.h"

#include "common/events/hs_event_summary.h"
#include "world/worlddb.h"

#include <iostream>

// world events:summaries --run
//   summarises every due day after the watermark now (as world does one chunk a second from PlayerEventLogs::Process;
//   running both at once is safe: a day is replaced whole in one transaction). Prints the days written.
// world events:summaries --check YYYY-MM-DD
//   sums the day's detail rows again (hs::events::MeasureEvent) and compares them with its stored summary rows; one
//   line per difference, exit 1 on any (hot-patch-ops.md 12.10, the live test of slice D5-14).
// world events:summaries --day YYYY-MM-DD
//   summarises one already-summarised day again, whole (hs::events::ResummariseDay): after its detail rows changed, as
//   when the live test seeds and removes rows on a day world has already summarised. Refused (exit 1, the reason) for a
//   day after the watermark, not yet due, or that retention may have cut into.
// world events:summaries --last
//   prints the newest summarised day (the watermark), or "none".
void WorldserverCLI::EventsSummaries(int argc, char **argv, argh::parser &cmd, std::string &description)
{
	description = "Player event summaries (hs_event_summaries): --run, --check <day>, --day <day>, --last (hot-patch-ops.md 12.10)";

	std::vector<std::string> options = {"--run", "--check", "--day", "--last"};

	if (cmd[{"-h", "--help"}]) {
		return;
	}

	hs::events::DbSummaryStore store(database);

	if (cmd[{"--last"}]) {
		std::optional<std::string> last;
		if (!store.LastSummarisedDay(last)) {
			std::cerr << "events:summaries: cannot read " << hs::events::kSummaryTable << std::endl;
			std::exit(2);
		}
		std::cout << "last " << (last ? *last : std::string("none")) << std::endl;
		std::exit(0);
	}

	if (const auto day = cmd("--check").str(); !day.empty()) {
		if (!hs::events::IsDay(day)) {
			std::cerr << "events:summaries: [" << day << "] is not a day (YYYY-MM-DD)" << std::endl;
			std::exit(2);
		}
		std::vector<std::string> problems;
		if (!hs::events::CheckDay(store, day, problems)) {
			std::cerr << "events:summaries: a query failed" << std::endl;
			std::exit(2);
		}
		for (const auto& p : problems) {
			std::cout << "events:summaries: " << day << ": " << p << std::endl;
		}
		std::cout << "events:summaries: " << day << ": " << (problems.empty() ? "match" : "MISMATCH") << std::endl;
		std::exit(problems.empty() ? 0 : 1);
	}

	if (const auto day = cmd("--day").str(); !day.empty()) {
		using R = hs::events::ResummariseResult;
		uint64_t   events = 0;
		const auto r      = hs::events::ResummariseDay(store, day, &events);
		switch (r) {
		case R::Wrote:
			std::cout << "events:summaries: " << day << ": summarised again, " << events << " events" << std::endl;
			std::exit(0);
		case R::NotADay:
			std::cerr << "events:summaries: [" << day << "] is not a day (YYYY-MM-DD)" << std::endl;
			std::exit(2);
		case R::AfterWatermark:
			std::cerr << "events:summaries: " << day << " is after the newest summarised day: use --run" << std::endl;
			std::exit(1);
		case R::NotDue:
			std::cerr << "events:summaries: " << day << " is not over (an hour after its end) yet" << std::endl;
			std::exit(1);
		case R::DetailGone:
			std::cerr << "events:summaries: " << day << " is too old: retention may have deleted some of its detail, "
			          << "its stored summary is kept" << std::endl;
			std::exit(1);
		case R::Failed:
		default:
			std::cerr << "events:summaries: a query failed" << std::endl;
			std::exit(2);
		}
	}

	if (cmd[{"--run"}]) {
		hs::events::Summariser s;
		const int written = s.RunUntilIdle(store);
		if (written < 0) {
			std::cerr << "events:summaries: a query failed" << std::endl;
			std::exit(2);
		}
		std::cout << "events:summaries: days written " << written << std::endl;
		std::exit(0);
	}

	std::cerr << "events:summaries: give --run, --check <day>, --day <day> or --last" << std::endl;
	std::exit(2);
}
