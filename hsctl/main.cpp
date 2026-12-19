/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
// hsctl: hs-control's command line (docs/server/management.md, "hsctl"). It talks to the HTTP API only, like the
// GUI, so there is one permission and audit path, and it works the same through a tunnel. Slice M2: login, logout,
// whoami, password, totp, audit, admin and token. Slice M3: status, content apply, quests reload. Slice M4a: content
// published. Slice M4b: quests ls|grep|cat|check|put|rm|edit and cs (change sets, with the review steps). Slice
// M4c: quests log|show|restore (the quests git history). Slice M5: quests test (a test job, followed to its end).
//
// URL: --url, HSCTL_URL, the "control" block of hailstorm.json in the current or the binary's parent folder, else
// http://127.0.0.1:3010. Credentials: --token / HSCTL_TOKEN (an API token), else the session kept by `hsctl login`
// in ~/.config/hsctl/session (mode 0600).
//
// Exit codes: 0 ok, 1 refused (validation, conflict, permission, not logged in), 2 usage, 3 cannot reach hs-control.

#include "hs-control/control_config.h"

#include "common/http/httplib.h"
#include "common/json/json.hpp"

#include "fmt/format.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#else
#include "common/platform/win/private_file.h"
#include <uv.h>
#endif

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr int kOk = 0, kRefused = 1, kUsage = 2, kUnreachable = 3;

struct Options {
	std::string url;
	std::string token;
	bool        json_out = false;
};

std::string Dump(const json& j, int indent = -1)
{
	return j.dump(indent, ' ', false, json::error_handler_t::replace);
}

int Usage()
{
	std::fprintf(
		stderr,
		"usage: hsctl [--url URL] [--token TOKEN] [--json] COMMAND\n"
		"  login [NAME]                   password + TOTP; keeps a cli session in ~/.config/hsctl/session\n"
		"  logout | whoami\n"
		"  password                       change your password (ends your other sessions)\n"
		"  totp enroll                    a new TOTP secret (the old one stays until the code is confirmed)\n"
		"  audit [--since 1h] [--until T] [--actor NAME] [--action A|prefix*] [--target T] [--limit N]\n"
		"  audit verify                   walk the sealed chain (owner)\n"
		"  admin ls | add NAME ROLE | role NAME ROLE | disable NAME | enable NAME | reset NAME\n"
		"  admin ungrant NAME             clear a grant (none can be given before step 5)\n"
		"  token ls [NAME] | new NAME [--role R] [--expires 30d] | revoke ID\n"
		"  status                         world link, content version, zones, Spire\n"
		"  content apply [-m NOTE]        as #content apply: publishes direct edits of the content tables\n"
		"  content published [--version N] [--changeset ID]... [--reload TYPE]... [--npc-type ID]...\n"
		"        [--spawn-group ID]... [--repop ZONE]... [--quests] [--reset-timers] [--summary TEXT]\n"
		"                                 world adopts what hs-control published and invalidates every zone\n"
		"  quests reload [ZONE...] [--reset-timers]   every zone, or the named ones\n"
		"  quests ls [PREFIX] [--limit N] | grep TEXT | cat PATH\n"
		"  quests check FILE [--as PATH]  Lua syntax and header checks, nothing written\n"
		"  quests put PATH FILE [-m TITLE] [--draft ID] [--base HASH] [--reset-timers]\n"
		"  quests rm PATH [-m TITLE] [--draft ID] [--base HASH]\n"
		"        --base: the base_hash quests cat --json gave; refused (409) when the script changed since\n"
		"  quests edit PATH [-m TITLE]    $EDITOR on a copy, check, then a one-row change set published (409 when\n"
		"                                 the script changed while it was being edited)\n"
		"        put, rm and edit without --draft make a change set and publish it (a content developer's is\n"
		"        submitted for review instead)\n"
		"  quests log PATH [--limit N]    the script's git history (newest first)\n"
		"  quests show SHA PATH [--body]  what that commit changed in the script (--body: the script as it was)\n"
		"  quests restore PATH SHA [--draft ID]   the script as it was at SHA, as a draft change set row\n"
		"  quests test [PATH...] [--draft ID]   the quest test runner on the scripts (recorded cases and a smoke\n"
		"                                 run); --draft: with that change set's scripts (needs quests.edit), and\n"
		"                                 no PATH tests every script it writes. Exit 0 when every script passes\n"
		"  content tables [SECTION]       the tables change sets hold, how each goes live\n"
		"  content get TABLE KEY | refs TABLE KEY   one row and its base_hash; the rows naming it\n"
		"  content find TABLE [TEXT] [--zone Z] [--limit N] [col=value...]\n"
		"        KEY is col=value[,col=value] (the table's key columns)\n"
		"  policy [--changeset ID] [--keys]  the client policy as the table holds it (and after a change set's\n"
		"                                 hs_client_policy rows): its client form, server form, errors and warnings;\n"
		"                                 --keys lists the known sections and keys. Edit it with\n"
		"                                 cs set ID hs_client_policy section=S,name=N value=V\n"
		"  cs new TITLE [-d DESCRIPTION] | ls [--state S] [--limit N] | show ID\n"
		"  cs set ID TABLE KEY col=value...            update those columns (the rest as they are now)\n"
		"  cs insert ID TABLE col=value... [--like KEY] a new row: the key columns given; others from the row\n"
		"                                 --like names, else the column defaults\n"
		"  cs delete ID TABLE KEY | unset ID TABLE KEY  delete a row / take a row out of the draft\n"
		"  cs doc ID TABLE KEY FILE [--base HASH]      a whole document row (hs_quest: a quest's JSON; FILE - is stdin)\n"
		"        a value \\N is NULL; set and delete take --base HASH (409 when the row changed since)\n"
		"  cs validate ID | submit ID | publish ID [--repop [--yes]] [--reset-timers] | abandon ID | revert ID\n"
		"        --repop: the zones of the change set's spawn rows repop now (every NPC there respawns; quest\n"
		"        and zone timers there are cleared); without it spawn points go live at each zone's next boot.\n"
		"        The players in each of those zones are shown first; with players there it asks, or needs --yes\n"
		"  cs approve ID [-m NOTE] [--publish [--repop [--yes]]] | reject ID [-m NOTE]   (admins and owners)\n"
		"  resume rotate                  a new current resume key (client-resume.md 5.3; cluster.manage)\n"
		"  cluster resume [--zone Z]      the zones' resume metrics and their sum: offers, hellos, accepted, refused,\n"
		"                                 resyncs and their bytes, holds, buffer overflows, silence to resync end\n"
		"                                 p50/p99 (client-resume.md 18; cluster.read). Counted from each zone's start\n"
		"  cluster cold-start --yes [--no-restart] [--force]\n"
		"                                 the next world boot clears groups, raids, bazaar and merchants\n"
		"                                 (world-ha.md 4.1); with nodes: zones stop, world restarts, zones start\n"
		"                                 (cluster.manage). Refused when a node that may run zones is not\n"
		"                                 connected, aborted when a zone stop fails; --force goes on anyway\n"
		"  cluster [ls]                   the zone hosts, their zones, weights and backups, drains, placement, the\n"
		"                                 rebalancer's advice and the isolation hosts (zone-hosts.md 6.3; cluster.read)\n"
		"  host drain NAME [--deadline S] no new zones on the host; its players are warned at 5 and 1 minutes and what\n"
		"                                 is left stops at the deadline (900 s by default) and zones back in elsewhere\n"
		"  host undrain NAME | shutdown NAME | log-level NAME CATEGORY LEVEL   (NAME: 1 or zonehost-1; cluster.manage)\n"
		"  host roll RELEASE [--hosts A,B] [--deadline S] [--parallel N] [--mode shadow|bytes] [--start-timeout S]\n"
		"        [--cold-ok] [--no-wait]  rolling restart onto RELEASE (zone-hosts.md H5-8; cluster.manage and deploy.run):\n"
		"                                 host by host, a new host of RELEASE starts on the spare block (one up on\n"
		"                                 RELEASE from a failed roll is taken over), the old one is drained (deadline S,\n"
		"                                 900 s by default), its zones are moved there by planned moves and it stops once\n"
		"                                 empty. A zone whose move fails twice ends the roll and the old host is\n"
		"                                 undrained (nobody kicked); --cold-ok leaves such a zone to the deadline (its\n"
		"                                 players are kicked). Waits and prints each step unless --no-wait; exit 0 when\n"
		"                                 every host is done\n"
		"  host roll-status | roll-abort  the running or last roll (cluster.read) | no new move or host starts; an old\n"
		"                                 host left with zones is undrained (cluster.manage)\n"
		"  zone stop ZONE [INSTANCE] [--kind shutdown|idle|abandon]   stop a zone on the host that runs it\n"
		"  zone pin|unpin ZONE [INSTANCE]          keep or release its placement\n"
		"  zone isolate ZONE [INSTANCE] [--stop]   the zone boots only on an isolation host (max_zones 1) from now on;\n"
		"                                 --stop stops it where it runs, so its next boot is there\n"
		"  zone clear ZONE [INSTANCE]     isolation off: its next boot is by the usual choice\n"
		"  cluster move ZONE[@INST] HOST [--mode shadow|bytes] [--budget MS] [--fault refuse_format|digest_mismatch]\n"
		"               [--inject] [--strict]\n"
		"                                 a planned move of a running zone to zone host HOST (zone-state.md 7;\n"
		"                                 cluster.manage): the players see a loading screen and come back in the\n"
		"                                 same place. Prints the step timings; an abort leaves the zone where it\n"
		"                                 was. --fault and --inject are live tests (ZoneState:AllowFaultCommands)\n"
		"  world handover [--force] [--standby NAME] [--node N] [--release SHA] [--any-build] [--ucs] [--login]\n"
		"        [--standby-wait S] [--leader-wait S] [--serving-wait S]\n"
		"                                 the leading world hands over to a standby (hot-patch-ops.md 8.2; cluster.manage):\n"
		"                                 any ready standby, else a stopped world entry is started first; --standby:\n"
		"                                 that entry leads next (started if needed, other standbys stopped); --release:\n"
		"                                 the new leader is that release's world-<sha7> (also deploy.run). A standby\n"
		"                                 of another build is refused without --release or --any-build. --force: no\n"
		"                                 standby (hs-node restarts world). --ucs/--login restart those after. Prints\n"
		"                                 the time to the new leader (target under 5 s). Exit 0 when done\n"
		"  proc ls [--node N]             hs-node's process tables (hot-patch-ops.md 6; cluster.read)\n"
		"  proc start NAME [--node N] [--release SHA --bin NAME [--arg A]... [--restart MODE]\n"
		"        [--ports block|spare] [--watchdog] [--kind K]]\n"
		"                                 start an entry (clears a crash-loop stop); with --release and --bin (a binary\n"
		"                                 of that release; owners only) adds or replaces an entry added that way\n"
		"  proc stop NAME [--node N] [--signal TERM|INT|KILL|HUP|QUIT] [--timeout S] [--force]\n"
		"                                 (--force: stop the hs-control that answers, which only hs-node's CLI restarts)\n"
		"  proc restart NAME [--node N] [--signal SIG] [--timeout S]\n"
		"                                 stopped and started by hs-node (start, stop and restart need cluster.manage)\n"
		"  release ls                     the releases here and on the nodes (hot-patch-ops.md 3; deploy.read)\n"
		"  release show SHA               one release.json\n"
		"  release verify SHA             files and signature checked by every node (deploy.run)\n"
		"  deploy plan SHA [--from SHA] [--zones-only] [--one-way] [--cold-ok] [--drop-caps] [--canary ZONE]\n"
		"                                 the compatibility table (4.7), canary, host pairs and estimate between the\n"
		"                                 running release (or --from) and SHA, staged on every node and recorded as a\n"
		"                                 dry run (deploy.run). Exit 0 when the plan could start, 1 otherwise\n"
		"  deploy start SHA [the same flags] [--hold-publishes] [--canary-minutes N] [--mode shadow|bytes]\n"
		"                                 start the deploy: expand, segments under the publish hold, the canary\n"
		"                                 (N minutes; default hailstorm.json deploy.canary_minutes), then roll the\n"
		"                                 hosts and observe. --hold-publishes holds content publishes even when the\n"
		"                                 layouts match. Exit 0 when it started\n"
		"  deploy pause|resume|commit|abort ID   the running deploy: no new step, steps again, commit during observation,\n"
		"                                 end the record and release the hold (hosts stay)\n"
		"  deploy rollback ID [--reason TEXT]   back to R before commit (deploy.run and deploy.rollback)\n"
		"  deploy ls [--limit N] | status ID   recorded deploys and dry runs, one with its steps (deploy.read)\n"
		"  backup status                  the binary log stream, last dumps, LAN copies and restore tests, alerts\n"
		"                                 (hot-patch-ops.md 12.3.1, 12.5.1; backups.read). Exit 0 with no error alert,\n"
		"                                 1 otherwise\n"
		"  backup ls [--kind K] [--limit N]   hs_backup_runs, newest first (K: stream dump archive restore_test)\n"
		"  backup run dump|archive        a dump or a LAN copy now, done by the backup container (backups.run)\n"
		"  backup run restore_test [--lan]   a restore test now (to 10 minutes ago, in a scratch server of the backup\n"
		"                                 container), from the backup disk or with --lan the LAN copy (backups.run)\n"
		"Roles: owner admin gm content_developer read_only\n"
	);
	return kUsage;
}

std::string SessionPath()
{
	const char* home = std::getenv("HOME");
	return fmt::format("{}/.config/hsctl/session", home ? home : ".");
}

std::optional<json> ReadSession()
{
	std::ifstream in(SessionPath());
	if (!in) {
		return std::nullopt;
	}
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	auto        j = json::parse(text, nullptr, false);
	if (!j.is_object()) {
		return std::nullopt;
	}
	return j;
}

bool WriteSession(const json& j)
{
	const auto path = SessionPath();
	std::error_code ec;
	fs::create_directories(fs::path(path).parent_path(), ec);
#ifndef _WIN32
	const auto old = umask(077);
#endif
	std::ofstream out(path, std::ios::trunc);
	out << Dump(j) << "\n";
	out.close();
#ifndef _WIN32
	umask(old);
	chmod(path.c_str(), 0600);
#endif
	return static_cast<bool>(out);
}

std::string DefaultUrl()
{
	if (const char* env = std::getenv("HSCTL_URL"); env && *env) {
		return env;
	}
	std::vector<std::string> dirs = {"."};
#ifndef _WIN32
	char    self[4096] = {};
	ssize_t n          = readlink("/proc/self/exe", self, sizeof(self) - 1);
	if (n > 0) {
		dirs.push_back(fs::path(std::string(self, n)).parent_path().parent_path().string());
	}
#endif
	for (const auto& dir : dirs) {
		if (!fs::exists(fs::path(dir) / "hailstorm.json")) {
			continue;
		}
		hs::control::ControlConfig  c;
		hs::control::ConfigProblems p;
		hs::control::LoadControlConfig(dir, c, p);
		if (p.errors.empty()) {
			const bool v6 = hs::control::IsIpv6Literal(c.listen);
			return fmt::format("http://{}{}{}:{}", v6 ? "[" : "", c.listen, v6 ? "]" : "", c.port);
		}
	}
	return "http://127.0.0.1:3010";
}

std::string ReadLine(const char* prompt, bool secret)
{
	std::fprintf(stderr, "%s", prompt);
	std::fflush(stderr);
	std::string line;
#ifndef _WIN32
	termios old{};
	const bool tty = secret && isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &old) == 0;
	if (tty) {
		termios quiet = old;
		quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
		tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
	}
	std::getline(std::cin, line);
	if (tty) {
		tcsetattr(STDIN_FILENO, TCSANOW, &old);
		std::fprintf(stderr, "\n");
	}
#else
	std::getline(std::cin, line);
#endif
	if (!line.empty() && line.back() == '\r') {
		line.pop_back();
	}
	return line;
}

std::string When(const json& v)
{
	if (!v.is_number()) {
		return "-";
	}
	std::time_t t = v.get<std::time_t>();
	char        buf[32];
	std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
	return buf;
}

std::string UrlEncode(const std::string& s)
{
	std::string out;
	for (unsigned char c : s) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += static_cast<char>(c);
		}
		else {
			out += fmt::format("%{:02X}", c);
		}
	}
	return out;
}

struct Answer {
	int  status = 0; // 0: unreachable
	json body;
};

class Api {
public:
	Api(std::string url, std::string token) : m_url(std::move(url)), m_token(std::move(token)) {}

	Answer Call(const std::string& method, const std::string& path, const json* body = nullptr)
	{
		httplib::Client cli(m_url);
		cli.set_connection_timeout(5);
		cli.set_read_timeout(m_read_timeout_s);
		httplib::Headers headers;
		// hs-control answers only Host 127.0.0.1, localhost or [::1] (its DNS-rebinding guard for browsers). hsctl
		// is not a browser: it names itself local whatever address it reaches (the container's bridge address on
		// the test server, or a tunnel's local end).
		headers.emplace("Host", fmt::format("localhost:{}", Port()));
		if (!m_token.empty()) {
			headers.emplace("Authorization", "Bearer " + m_token);
		}
		const std::string full    = "/api/v1/" + path;
		const std::string payload = body ? Dump(*body) : std::string();
		auto res = [&]() -> httplib::Result {
			if (method == "POST") {
				return cli.Post(full.c_str(), headers, payload, "application/json");
			}
			if (method == "PATCH") {
				return cli.Patch(full.c_str(), headers, payload, "application/json");
			}
			if (method == "PUT") {
				return cli.Put(full.c_str(), headers, payload, "application/json");
			}
			if (method == "DELETE") {
				return cli.Delete(full.c_str(), headers);
			}
			return cli.Get(full.c_str(), headers);
		}();
		Answer a;
		if (!res) {
			return a;
		}
		a.status = res->status;
		a.body   = json::parse(res->body, nullptr, false);
		if (a.body.is_discarded()) {
			a.body = json{{"error", {{"code", "bad_answer"}, {"message", res->body.substr(0, 200)}}}};
		}
		return a;
	}

	const std::string& Url() const { return m_url; }

	// The URL's port (80 when it names none).
	std::string Port() const
	{
		auto rest  = m_url.substr(m_url.find("://") == std::string::npos ? 0 : m_url.find("://") + 3);
		rest       = rest.substr(0, rest.find('/'));
		auto colon = rest.rfind(':');
		if (colon == std::string::npos || rest.find(']', colon) != std::string::npos) {
			return "80";
		}
		return rest.substr(colon + 1);
	}
	void SetToken(std::string token) { m_token = std::move(token); }
	void SetReadTimeout(int seconds) { m_read_timeout_s = seconds; }

private:
	std::string m_url;
	std::string m_token;
	int         m_read_timeout_s = 60;
};

// Prints an error answer; returns the exit code for it.
int Fail(const Answer& a, const std::string& url)
{
	if (a.status == 0) {
		std::fprintf(stderr, "Cannot reach hs-control at %s\n", url.c_str());
		return kUnreachable;
	}
	std::string code = "error", message;
	if (a.body.contains("error") && a.body["error"].is_object()) {
		code    = a.body["error"].value("code", "error");
		message = a.body["error"].value("message", "");
	}
	std::fprintf(stderr, "Refused (%d %s): %s\n", a.status, code.c_str(), message.c_str());
	if (a.status == 401) {
		std::fprintf(stderr, "Log in with: hsctl login\n");
	}
	return kRefused;
}

bool Good(const Answer& a)
{
	return a.status >= 200 && a.status < 300;
}

std::string Age(int64_t seconds)
{
	if (seconds < 120) {
		return fmt::format("{}s", seconds);
	}
	if (seconds < 7200) {
		return fmt::format("{}m", seconds / 60);
	}
	if (seconds < 172800) {
		return fmt::format("{}h", seconds / 3600);
	}
	return fmt::format("{}d", seconds / 86400);
}

// hsctl release and deploy (slices D5-6a, D5-6b): GET releases, GET releases/{sha}, POST releases/{sha}/verify, POST
// deploys, GET deploys, GET deploys/{id}, POST deploys/{id}/pause|resume|rollback|commit|abort.
void PrintStage(const json& stage)
{
	const auto& nodes = stage.contains("nodes") && stage["nodes"].is_array() ? stage["nodes"] : json::array();
	if (nodes.empty()) {
		std::printf("Stage: no node is connected, nothing staged\n");
		return;
	}
	std::printf("Stage: %s\n", stage.value("ok", false) ? "staged on every node" : "FAILED");
	for (const auto& n : nodes) {
		std::printf("  %-20s %-6s %s\n", n.value("node", std::string()).c_str(), n.value("ok", false) ? "ok" : "FAILED",
			n.value("message", std::string()).c_str());
	}
}

void PrintPlan(const json& plan)
{
	std::printf("Plan %s -> %s: %s%s\n", plan.value("from", std::string()).substr(0, 12).c_str(),
		plan.value("to", std::string()).substr(0, 12).c_str(), plan.value("verdict", std::string()).c_str(),
		plan.value("startable", false) ? " (could start)" : " (could not start)");
	std::printf("  %-19s %-13s %s\n", "CHECK", "RESULT", "DETAIL");
	for (const auto& r : plan["rows"]) {
		std::printf("  %-19s %-13s %s\n", r.value("check", std::string()).c_str(), r.value("result", std::string()).c_str(),
			r.value("detail", std::string()).c_str());
	}
	if (plan.contains("canary") && plan["canary"].is_object()) {
		std::printf("Canary: %s on %s\n", plan["canary"].value("zone", std::string()).c_str(),
			plan["canary"].value("host", std::string()).c_str());
	}
	if (!plan["pairs"].empty()) {
		std::printf("Pairs (in order; the same step on a machine runs at once):\n");
		std::printf("  %3s %4s %-16s %-24s %-28s %s\n", "#", "STEP", "MACHINE", "R HOST", "T HOST (spare block)", "ZONES (quietest first)");
		for (const auto& p : plan["pairs"]) {
			std::string zones;
			for (const auto& z : p["zones"]) {
				if (!zones.empty()) {
					zones += " ";
				}
				zones += z.value("zone", std::string());
				if (z.value("instance", 0) != 0) {
					zones += fmt::format(":{}", z.value("instance", 0));
				}
				zones += fmt::format("({})", z.value("players", 0));
			}
			std::printf("  %3d %4d %-16s %-24s %-28s %s\n", p.value("order", 0), p.value("step", 0),
				p.value("machine", std::string()).c_str(), p.value("r_host", std::string()).c_str(),
				p.value("t_host", std::string()).c_str(), zones.c_str());
		}
	}
	if (!plan["cold"].empty()) {
		std::printf("Cold moves (outside zone hosts): %zu zone(s)\n", plan["cold"].size());
	}
	const auto& e = plan["estimate"];
	if (e.is_object()) {
		std::printf("Estimate: %d zone(s) moved, canary %ds, roll %ds, world %ds, observe %ds: about %d min; +%d MB per machine in flight\n",
			e.value("zones_moved", 0), e.value("canary_s", 0), e.value("roll_s", 0), e.value("world_s", 0),
			e.value("observe_s", 0), (e.value("total_s", 0) + 59) / 60, e.value("extra_memory_mb", 0));
	}
	for (const auto& r : plan["refusals"]) {
		std::printf("Refused: %s\n", r.get<std::string>().c_str());
	}
}

int Release(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	if (sub == "ls" && args.size() == 1) {
		auto a = api.Call("GET", "releases");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf("  %-58s %-9s %-4s %-5s %-20s %-20s %s\n", "RELEASE", "STATE", "DEV", "RUN", "BUILT", "VERIFIED", "NODES");
		for (const auto& r : a.body["releases"]) {
			std::string nodes;
			for (const auto& n : r["nodes"]) {
				nodes += (nodes.empty() ? "" : ",") + n.get<std::string>();
			}
			std::printf("  %-58s %-9s %-4s %-5s %-20s %-20s %s%s\n", r.value("release", std::string()).c_str(),
				r.value("state", std::string()).c_str(), r.value("dev", false) ? "yes" : "", r.value("running", false) ? "yes" : "",
				r.value("built_at", std::string()).substr(0, 19).c_str(), When(r.value("verified_at", json())).c_str(),
				nodes.c_str(), r.value("local", true) ? "" : " (not here)");
		}
		return kOk;
	}
	if ((sub == "show" || sub == "verify") && args.size() == 2) {
		api.SetReadTimeout(180);
		const json empty = json::object();
		auto a = sub == "show" ? api.Call("GET", "releases/" + UrlEncode(args[1]))
		                       : api.Call("POST", "releases/" + UrlEncode(args[1]) + "/verify", &empty);
		if (!Good(a) && !(sub == "verify" && a.status == 409 && a.body.contains("nodes"))) {
			return Fail(a, api.Url());
		}
		if (opt.json_out || sub == "show") {
			std::printf("%s\n", Dump(a.body, opt.json_out ? -1 : 2).c_str());
			return kOk;
		}
		std::printf("Release %s:\n", a.body.value("release", std::string()).c_str());
		PrintStage(json{{"ok", a.body.value("ok", false)}, {"nodes", a.body["nodes"]}});
		return a.body.value("ok", false) ? kOk : kRefused;
	}
	return Usage();
}

int Deploy(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	if ((sub == "plan" || sub == "start") && args.size() >= 2 && !args[1].empty() && args[1][0] != '-') {
		json body{{"sha", args[1]}, {"dry_run", sub == "plan"}};
		for (size_t i = 2; i < args.size(); ++i) {
			const auto& a   = args[i];
			const bool  has = i + 1 < args.size();
			if (a == "--from" && has) {
				body["from"] = args[++i];
			}
			else if (a == "--canary" && has) {
				body["canary"] = args[++i];
			}
			else if (a == "--zones-only") {
				body["zones_only"] = true;
			}
			else if (a == "--one-way") {
				body["one_way"] = true;
			}
			else if (a == "--cold-ok") {
				body["cold_ok"] = true;
			}
			else if (a == "--drop-caps") {
				body["drop_caps"] = true;
			}
			else if (a == "--hold-publishes" && sub == "start") {
				body["hold_publishes"] = true;
			}
			else if (a == "--canary-minutes" && has && sub == "start") {
				const auto& v = args[++i];
				if (v.empty() || v.size() > 4 || v.find_first_not_of("0123456789") != std::string::npos) {
					return Usage();
				}
				body["canary_minutes"] = std::stoi(v);
			}
			else if (a == "--mode" && has && sub == "start") {
				body["mode"] = args[++i];
			}
			else {
				return Usage();
			}
		}
		api.SetReadTimeout(180);
		auto a = api.Call("POST", "deploys", &body);
		if (sub == "start") {
			if (!Good(a)) {
				if (!opt.json_out && a.body.is_object() && a.body.contains("plan") && a.body["plan"].is_object()) {
					PrintPlan(a.body["plan"]);
					if (a.body.contains("stage")) {
						PrintStage(a.body["stage"]);
					}
				}
				return Fail(a, api.Url());
			}
			if (opt.json_out) {
				std::printf("%s\n", Dump(a.body).c_str());
				return kOk;
			}
			PrintPlan(a.body["plan"]);
			std::printf("Deploy %s started (%s): follow it with hsctl deploy status %s\n", a.body["id"].dump().c_str(),
				a.body.value("state", std::string()).c_str(), a.body["id"].dump().c_str());
			return kOk;
		}
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			PrintPlan(a.body["plan"]);
			PrintStage(a.body["stage"]);
			if (a.body["id"].is_number()) {
				std::printf("Recorded as deploy %s (a dry run: nothing was switched)\n", a.body["id"].dump().c_str());
			}
			else {
				std::printf("Not recorded: %s\n", a.body.value("warning", std::string()).c_str());
			}
		}
		return a.body["plan"].value("startable", false) && a.body["stage"].value("ok", false) ? kOk : kRefused;
	}
	if (sub == "ls") {
		std::string query;
		for (size_t i = 1; i < args.size(); ++i) {
			if (args[i] == "--limit" && i + 1 < args.size()) {
				query = "?limit=" + UrlEncode(args[++i]);
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("GET", "deploys" + query);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf("  %6s %-12s %-12s %-12s %-7s %-16s %s\n", "ID", "FROM", "TO", "STATE", "DRYRUN", "BY", "STARTED");
		for (const auto& d : a.body["deploys"]) {
			std::printf("  %6s %-12s %-12s %-12s %-7s %-16s %s\n", d["id"].dump().c_str(),
				d.value("from", std::string()).substr(0, 12).c_str(), d.value("to", std::string()).substr(0, 12).c_str(),
				d.value("state", std::string()).c_str(), d.value("dry_run", false) ? "yes" : "", d.value("started_by", std::string()).c_str(),
				When(d.value("started_at", json())).c_str());
		}
		return kOk;
	}
	if ((sub == "pause" || sub == "resume" || sub == "commit" || sub == "abort" || sub == "rollback") && args.size() >= 2) {
		json body = json::object();
		for (size_t i = 2; i < args.size(); ++i) {
			if (sub == "rollback" && args[i] == "--reason" && i + 1 < args.size()) {
				body["reason"] = args[++i];
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("POST", "deploys/" + UrlEncode(args[1]) + "/" + sub, &body);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		const auto message = a.body.value("message", std::string());
		std::printf("Deploy %s: %s%s\n", a.body["id"].dump().c_str(), a.body.value("state", std::string()).c_str(),
			message.empty() ? "" : (" (" + message + ")").c_str());
		return kOk;
	}
	if (sub == "status" && args.size() == 2) {
		auto a = api.Call("GET", "deploys/" + UrlEncode(args[1]));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf("Deploy %s: %s -> %s, %s%s, by %s (%s) at %s\n", a.body["id"].dump().c_str(),
			a.body.value("from", std::string()).c_str(), a.body.value("to", std::string()).c_str(),
			a.body.value("state", std::string()).c_str(), a.body.value("dry_run", false) ? " (dry run)" : "",
			a.body.value("started_by", std::string()).c_str(), a.body.value("source", std::string()).c_str(),
			When(a.body.value("started_at", json())).c_str());
		for (const auto& st : a.body["steps"]) {
			std::printf("  %2d %-9s %-20s %-7s\n", st.value("seq", 0), st.value("phase", std::string()).c_str(),
				st.value("target", std::string()).c_str(), st.value("state", std::string()).c_str());
			if (st.value("phase", std::string()) == "plan" && st["detail"].is_object()) {
				PrintPlan(st["detail"]);
			}
			else if (st["detail"].is_object() && st["detail"].contains("message")) {
				std::printf("     %s\n", st["detail"].value("message", std::string()).c_str());
			}
		}
		if (a.body.contains("live") && a.body["live"].is_object()) {
			const auto& l = a.body["live"];
			std::printf("Now: %s%s%s%s", l.value("state", std::string()).c_str(), l.value("paused", false) ? ", paused" : "",
				l.value("waiting", json(nullptr)) == "roll" ? ", waiting for the roll" : "", l.value("rolling_back", false) ? ", rolling back" : "");
			if (l.contains("canary_left_s") && l["canary_left_s"].is_number()) {
				std::printf(", canary %llds left", static_cast<long long>(l["canary_left_s"].get<int64_t>()));
			}
			std::printf("\n");
			if (!l.value("message", std::string()).empty()) {
				std::printf("  %s\n", l.value("message", std::string()).c_str());
			}
		}
		if (a.body.contains("publish_holds") && a.body["publish_holds"].is_array()) {
			for (const auto& h : a.body["publish_holds"]) {
				std::printf("Publish hold: %s\n", h.value("message", std::string()).c_str());
			}
		}
		return kOk;
	}
	return Usage();
}

// hsctl proc (slice D5-4a): GET processes, POST processes/{name}/start|stop|restart.
// hsctl cluster resume [--zone Z] (slice C5-8, client-resume.md 18): GET cluster/resume, one line per zone and the
// sum, then the sum's counters by kind (offers by reason, hellos by flag, accepted by case, refused by reason, resyncs
// by reason).
int ClusterResume(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	std::string query;
	for (size_t i = 1; i < args.size(); ++i) {
		if (args[i] == "--zone" && i + 1 < args.size()) {
			query = "?zone=" + UrlEncode(args[++i]);
		}
		else {
			return Usage();
		}
	}
	auto a = api.Call("GET", "cluster/resume" + query);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	auto n = [](const json& j, const char* group, const char* key) -> std::string {
		if (!j.contains(group) || !j[group].is_object() || !j[group].contains(key)) {
			return "0";
		}
		return j[group][key].dump();
	};
	auto row = [&n](const std::string& name, const std::string& server, const std::string& age, const json& c) {
		const auto& h = c.value("silence_to_resync_end", json::object());
		std::printf(
			"%-20s %-6s %-6s %7s %7s %5s %7s %7s %7s %10s %6s %6s %6s %s/%s\n", name.c_str(), server.c_str(), age.c_str(),
			n(c, "offers", "total").c_str(), n(c, "hellos", "total").c_str(), n(c, "hellos", "dropped").c_str(),
			n(c, "accepted", "total").c_str(), n(c, "refused", "total").c_str(), n(c, "resyncs", "total").c_str(),
			n(c, "resyncs", "bytes").c_str(), n(c, "holds", "started").c_str(), n(c, "holds", "ran_out").c_str(),
			n(c, "buffer", "overflows").c_str(), h.value("p50_ms", json(0)).dump().c_str(),
			h.value("p99_ms", json(0)).dump().c_str()
		);
	};
	const auto& zones = a.body["zones"];
	std::printf("Resume metrics: %zu zones%s\n", zones.size(),
		a.body.value("skipped", 0) ? fmt::format(" ({} reports skipped: not readable)", a.body.value("skipped", 0)).c_str() : "");
	std::printf(
		"%-20s %-6s %-6s %7s %7s %5s %7s %7s %7s %10s %6s %6s %6s %s\n", "ZONE", "SERVER", "AGE", "OFFERS", "HELLOS", "DROP",
		"ACCEPT", "REFUSED", "RESYNCS", "BYTES", "HOLDS", "RANOUT", "OVERFL", "SILENCE p50/p99 ms"
	);
	for (const auto& z : zones) {
		row(fmt::format("{}/{}", z.value("zone", std::string("?")), z.value("instance_id", 0)), z["zone_server_id"].dump(),
			fmt::format("{}s", z.value("age_s", 0)), z["counters"]);
	}
	const auto& t = a.body["total"];
	row("TOTAL", "", "", t);
	auto group = [&t](const char* title, const char* name, std::initializer_list<const char*> keys) {
		std::string line;
		const auto& g = t.contains(name) ? t[name] : json::object();
		for (const char* k : keys) {
			if (g.contains(k)) {
				line += fmt::format(" {}={}", k, g[k].dump());
			}
		}
		std::printf("  %-9s%s\n", title, line.c_str());
	};
	group("offers", "offers", {"zone_in", "refresh", "backup_changed", "accepted", "gm", "other"});
	if (t.contains("hellos") && t["hellos"].contains("flags")) {
		std::string line;
		for (const auto& [k, v] : t["hellos"]["flags"].items()) {
			line += fmt::format(" {}={}", k, v.dump());
		}
		std::printf("  %-9s%s\n", "hellos", line.c_str());
	}
	group("accepted", "accepted", {"A1", "A2", "placeholder", "D", "other"});
	group("refused", "refused", {"bad_token", "expired", "not_owner", "loading", "not_here", "superseded", "rate_limited",
		"unknown_format", "other"});
	group("resyncs", "resyncs", {"planned_move", "failover", "reconnect", "afk_return", "client_asked", "gm", "other",
		"records", "bytes"});
	group("buffer", "buffer", {"overflows", "trims"});
	const auto& h = t.value("silence_to_resync_end", json::object());
	std::printf("  %-9s count=%s min=%s p50=%s p99=%s max=%s mean=%s (ms)\n", "silence", h.value("count", json(0)).dump().c_str(),
		h.value("min_ms", json(0)).dump().c_str(), h.value("p50_ms", json(0)).dump().c_str(),
		h.value("p99_ms", json(0)).dump().c_str(), h.value("max_ms", json(0)).dump().c_str(),
		h.value("mean_ms", json(0)).dump().c_str());
	return kOk;
}

// hsctl cluster, host and zone (slice H5-7, zone-hosts.md 6.3, 7.4): GET cluster, POST hosts/{name}/drain|undrain|
// shutdown|log_level, POST zones/{zone}/{instance}/stop|isolate|clear.
int ClusterShow(Api& api, const Options& opt)
{
	auto a = api.Call("GET", "cluster");
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	const auto& b = a.body;
	std::printf("%-10s %-14s %-9s %-9s %5s %6s %6s %-12s %-8s %s\n", "HOST", "PROCESS", "STATE", "ISOLATION", "ZONES",
		"LOAD", "BUSY", "DRAIN", "RELEASE", "MEMORY");
	for (const auto& h : b.value("hosts", json::array())) {
		const auto left = h.value("drain_left_s", 0);
		// H5-8: the release folder the host runs from ("bin": a build folder), * when it is the preferred one
		const auto rel  = h.value("release", std::string());
		const auto relt = (rel.empty() ? std::string("bin") : rel.substr(0, 7)) + (h.value("preferred", false) ? "*" : "");
		std::printf("%-10s %-14s %-9s %-9s %2zu/%-2d %6.1f %3d/%-2d %-12s %-8s %s\n", h.value("host", std::string()).c_str(),
			h.value("process", std::string()).c_str(), h.value("state", std::string()).c_str(),
			h.value("isolation", false) ? "yes" : "", h.value("zones", json::array()).size(), h.value("max_zones", 0),
			h.value("load", 0.0), h.value("busy_zones", 0), h.value("max_busy_zones", 0),
			left > 0 ? fmt::format("{}s left", left).c_str() : (h.value("state", std::string()) == "draining" ? "done" : ""),
			relt.c_str(), h.value("rss_kb", 0) ? fmt::format("{} MB", h.value("rss_kb", 0) / 1024).c_str() : "");
		for (const auto& z : h.value("zones", json::array())) {
			std::printf("    %-24s port %-5d players %-4d weight %-5.1f backup %-8s%s%s%s\n",
				(z.value("zone", std::string()) + (z.value("instance_id", 0) ? fmt::format("@{}", z.value("instance_id", 0)) : "")).c_str(),
				z.value("port", 0), z.value("players", 0), z.value("weight", 0.0), z.value("backup", std::string("-")).c_str(),
				z.value("static", false) ? " static" : "", z.value("pinned", false) ? " pinned" : "",
				z.value("isolated", false) ? " ISOLATED" : "");
		}
	}
	if (!b.value("preferred_release", std::string()).empty()) {
		std::printf("Preferred release (new zones go to its hosts first, *): %s\n",
			b.value("preferred_release", std::string()).c_str());
	}
	std::printf("Placement: %zu rows\n", b.value("placement", json::array()).size());
	for (const auto& p : b.value("placement", json::array())) {
		if (!p.value("isolated", false) && !p.value("pinned", false) && !p.value("static", false)) {
			continue; // the running zones are listed under their hosts
		}
		std::printf("  %-24s primary %-8s backup %-8s%s%s%s\n",
			(p.value("zone", std::string()) + (p.value("instance_id", 0) ? fmt::format("@{}", p.value("instance_id", 0)) : "")).c_str(),
			p.value("primary", std::string()).c_str(), p.value("backup", std::string()).c_str(),
			p.value("static", false) ? " static" : "", p.value("pinned", false) ? " pinned" : "",
			p.value("isolated", false) ? " ISOLATED" : "");
	}
	for (const auto& i : b.value("isolation_hosts", json::array())) {
		std::printf("Isolation host %s (%s): %s\n", i.value("host", std::string()).c_str(), i.value("process", std::string()).c_str(),
			i.value("connected", false) ? "connected" : i.value("starting", false) ? "starting" : "not running");
	}
	for (const auto& p : b.value("pending_stops", json::array())) {
		std::printf("Pending stop: %s stops once isolation host %s says hello\n", p.value("zone", std::string()).c_str(),
			p.value("host", std::string()).c_str());
	}
	const auto& r = b.value("rebalance", json::object());
	if (r.contains("move") && r["move"].is_object()) {
		const auto& m = r["move"];
		std::printf("Rebalance advice: move %s from %s to %s (%s, weight %.1f); advice only until planned moves exist\n",
			m.value("zone", std::string()).c_str(), m.value("from", std::string()).c_str(), m.value("to", std::string()).c_str(),
			m.value("reason", std::string()).c_str(), m.value("weight", 0.0));
	}
	else if (!r.value("note", std::string()).empty()) {
		std::printf("Rebalance: %s\n", r.value("note", std::string()).c_str());
	}
	return kOk;
}

// hsctl host roll, roll-status, roll-abort (slice H5-8): POST hosts/roll, GET hosts/roll, POST hosts/roll/abort
void PrintRoll(const json& r)
{
	std::printf("Rolling restart %s onto %s: %s (%s s)%s\n", r["id"].dump().c_str(), r.value("release", std::string()).c_str(),
		r.value("state", std::string()).c_str(), r["elapsed_s"].dump().c_str(),
		r.value("message", std::string()).empty() ? "" : (": " + r.value("message", std::string())).c_str());
	for (const auto& p : r.value("pairs", json::array())) {
		std::printf("  %-14s -> %-22s %-8s moved %-3s left %-3s %s\n", p.value("r_host", std::string()).c_str(),
			p.value("t_host", std::string()).c_str(), p.value("phase", std::string()).c_str(), p["moved"].dump().c_str(),
			p["left"].dump().c_str(), p.value("message", std::string()).c_str());
		for (const auto& z : p.value("zones", json::array())) {
			if (z.value("moved", false) || z.value("left", false) || z.value("in_flight", false)) {
				std::printf("      %-24s %s%s\n",
					(z.value("zone", std::string()) + "@" + z["instance_id"].dump()).c_str(),
					z.value("moved", false) ? fmt::format("moved, frozen {} ms", z.value("freeze_ms", 0)).c_str()
					: z.value("left", false) ? "NOT MOVED: " : "moving",
					z.value("left", false) ? z.value("error", std::string()).c_str() : "");
			}
		}
	}
}

int HostRoll(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	const auto& sub = args[0];
	if (sub == "roll-status" && args.size() == 1) {
		auto a = api.Call("GET", "hosts/roll");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else if (a.body.value("state", std::string()) == "none") {
			std::printf("No rolling restart since hs-control started\n");
		}
		else {
			PrintRoll(a.body);
		}
		return kOk;
	}
	if (sub == "roll-abort" && args.size() == 1) {
		auto a = api.Call("POST", "hosts/roll/abort");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			PrintRoll(a.body);
		}
		return kOk;
	}
	if (sub != "roll" || args.size() < 2) {
		return Usage();
	}
	json body{{"release", args[1]}};
	bool wait = true;
	const auto number = [](const std::string& v) {
		return !v.empty() && v.size() <= 6 && v.find_first_not_of("0123456789") == std::string::npos;
	};
	for (size_t i = 2; i < args.size(); ++i) {
		const bool has = i + 1 < args.size();
		if (args[i] == "--hosts" && has) {
			json hosts = json::array();
			std::stringstream ss(args[++i]);
			std::string       h;
			while (std::getline(ss, h, ',')) {
				if (!h.empty()) {
					hosts.push_back(h);
				}
			}
			body["hosts"] = hosts;
		}
		else if ((args[i] == "--deadline" || args[i] == "--parallel" || args[i] == "--start-timeout") && has &&
		         number(args[i + 1])) {
			const char* key = args[i] == "--deadline" ? "deadline_s" : args[i] == "--parallel" ? "parallel_moves" : "start_timeout_s";
			body[key] = std::stoul(args[++i]);
		}
		else if (args[i] == "--mode" && has) {
			body["mode"] = args[++i];
		}
		else if (args[i] == "--no-wait") {
			wait = false;
		}
		else if (args[i] == "--cold-ok") {
			body["cold_ok"] = true;
		}
		else {
			return Usage();
		}
	}
	auto a = api.Call("POST", "hosts/roll", &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (!wait) {
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			PrintRoll(a.body);
		}
		return kOk;
	}
	// every 2 s until it ends; a line per phase change
	std::map<std::string, std::string> seen;
	json last = a.body;
	for (;;) {
		for (const auto& p : last.value("pairs", json::array())) {
			const auto key  = p.value("r_host", std::string());
			const auto line = p.value("phase", std::string()) + " " + p.value("message", std::string());
			if (seen[key] != line && !opt.json_out) {
				std::printf("[%s s] %s -> %s: %s\n", last["elapsed_s"].dump().c_str(), key.c_str(),
					p.value("t_host", std::string()).c_str(), line.c_str());
				std::fflush(stdout);
			}
			seen[key] = line;
		}
		const auto state = last.value("state", std::string());
		if (state != "running" && state != "aborting") {
			break;
		}
		std::this_thread::sleep_for(std::chrono::seconds(2));
		auto g = api.Call("GET", "hosts/roll");
		if (!Good(g)) {
			return Fail(g, api.Url());
		}
		last = g.body;
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(last).c_str());
	}
	else {
		PrintRoll(last);
	}
	return last.value("state", std::string()) == "done" ? kOk : kRefused;
}

int HostCmd(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (!args.empty() && args[0].rfind("roll", 0) == 0) {
		return HostRoll(api, opt, args);
	}
	if (args.size() < 2) {
		return Usage();
	}
	const auto& sub  = args[0];
	const auto& name = args[1];
	json        body = json::object();
	std::string action;
	if (sub == "drain") {
		action = "drain";
		for (size_t i = 2; i < args.size(); ++i) {
			if (args[i] == "--deadline" && i + 1 < args.size()) {
				const auto& v = args[++i];
				if (v.empty() || v.size() > 6 || v.find_first_not_of("0123456789") != std::string::npos) {
					return Usage();
				}
				body["deadline_s"] = std::stoul(v);
			}
			else {
				return Usage();
			}
		}
	}
	else if ((sub == "undrain" || sub == "shutdown") && args.size() == 2) {
		action = sub;
	}
	else if (sub == "log-level" && args.size() == 4) {
		action          = "log_level";
		body["category"] = args[2];
		if (args[3].size() != 1 || args[3][0] < '0' || args[3][0] > '3') {
			return Usage();
		}
		body["level"] = args[3][0] - '0';
	}
	else {
		return Usage();
	}
	api.SetReadTimeout(sub == "shutdown" ? 200 : 60);
	auto a = api.Call("POST", "hosts/" + UrlEncode(name) + "/" + action, &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	if (action == "drain") {
		std::printf("Zone host %s draining: no new zones; players warned at 5 and 1 minutes; what is left stops in %s s%s\n",
			a.body.value("host", std::string()).c_str(), a.body["deadline_s"].dump().c_str(),
			a.body.value("default_deadline", false) ? " (the host's default)" : "");
	}
	else if (action == "undrain") {
		std::printf("Zone host %s takes zones again\n", a.body.value("host", std::string()).c_str());
	}
	else if (action == "shutdown") {
		std::printf("Zone host %s stopped: %s\n", a.body.value("host", std::string()).c_str(),
			a.body.value("how", std::string()).c_str());
	}
	else {
		std::printf("Zone host %s: log category %s at level %s\n", a.body.value("host", std::string()).c_str(),
			a.body.value("category", std::string()).c_str(), a.body["level"].dump().c_str());
	}
	return kOk;
}

int ZoneCmd(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.size() < 2) {
		return Usage();
	}
	const auto& sub  = args[0];
	const auto& zone = args[1];
	std::string instance = "0";
	json        body = json::object();
	size_t      i    = 2;
	if (i < args.size() && args[i].rfind("--", 0) != 0) {
		instance = args[i++];
	}
	for (; i < args.size(); ++i) {
		if (sub == "stop" && args[i] == "--kind" && i + 1 < args.size()) {
			body["kind"] = args[++i];
		}
		else if (sub == "isolate" && args[i] == "--stop") {
			body["stop"] = true;
		}
		else {
			return Usage();
		}
	}
	if (sub != "stop" && sub != "isolate" && sub != "clear" && sub != "pin" && sub != "unpin") {
		return Usage();
	}
	api.SetReadTimeout(sub == "clear" ? 60 : 200);
	auto a = api.Call("POST", "zones/" + UrlEncode(zone) + "/" + UrlEncode(instance) + "/" + sub, &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	const auto text = a.body.value("zone", zone) + (a.body.value("instance_id", 0) ? fmt::format("@{}", a.body.value("instance_id", 0)) : "");
	if (sub == "stop") {
		std::printf("Zone %s stopped on host %s (%s)\n", text.c_str(), a.body.value("host", std::string()).c_str(),
			a.body.value("kind", std::string()).c_str());
	}
	else if (sub == "pin" || sub == "unpin") {
		std::printf("Zone %s pinned=%s\n", text.c_str(), a.body.value("pinned", false) ? "true" : "false");
	}
	else if (sub == "isolate") {
		std::printf("Zone %s isolated on host %s%s: %s\n", text.c_str(), a.body.value("host", std::string()).c_str(),
			a.body.value("starting", false) ? (a.body.value("stop_pending", false) ? " (being started; the stop waits for it)"
			                                                                      : " (being started)")
			                                : "",
			a.body.value("note", std::string()).c_str());
	}
	else {
		std::printf("Zone %s no longer isolated (was on %s): %s\n", text.c_str(), a.body.value("was_on", std::string()).c_str(),
			a.body.value("note", std::string()).c_str());
	}
	return kOk;
}

int Backup(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	auto line = [](const json& r) {
		std::string detail;
		const auto& d = r["detail"];
		if (d.is_object()) {
			for (const char* k : {"error", "name", "gtid", "file", "lag_bytes", "method", "snapshot", "count", "from", "target_time",
			                      "target_gtid", "step"}) {
				if (d.contains(k) && !d[k].is_null()) {
					const auto v = d[k].is_string() ? d[k].get<std::string>() : d[k].dump();
					if (!v.empty()) {
						detail += fmt::format("{}{}={}", detail.empty() ? "" : " ", k, v.substr(0, 64));
					}
				}
			}
		}
		std::printf("  %-6s %-12s %-9s %-4s %-19s %-19s %-12s %s\n", r["id"].dump().c_str(), r.value("kind", std::string()).c_str(),
			r.value("state", std::string()).c_str(), r["ok"].is_null() ? "-" : (r["ok"].get<bool>() ? "yes" : "NO"),
			When(r["started_at"].is_null() ? r["requested_at"] : r["started_at"]).c_str(), When(r["ended_at"]).c_str(),
			r.value("requested_by", std::string()).substr(0, 12).c_str(), detail.c_str());
	};
	if (sub == "status" && args.size() == 1) {
		auto a = api.Call("GET", "backups?limit=1");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		const auto& s = a.body["summary"];
		bool error = false;
		for (const auto& al : s["alerts"]) {
			error = error || al.value("severity", std::string()) == "error";
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(s).c_str());
			return error ? kRefused : kOk;
		}
		const auto& st = s["stream"];
		std::printf("Binary log stream: %s", st.value("state", std::string()).c_str());
		if (st.contains("file")) {
			std::printf(", %s, %s bytes behind, heartbeat %s s ago", st.value("file", std::string()).c_str(),
				st["lag_bytes"].dump().c_str(), st["heartbeat_age_s"].dump().c_str());
		}
		std::printf("\n  %-6s %-12s %-9s %-4s %-19s %-19s %-12s %s\n", "RUN", "KIND", "STATE", "OK", "STARTED", "ENDED", "BY", "DETAIL");
		for (const char* k : {"last_good_dump", "last_dump", "last_good_archive", "last_archive", "last_good_restore_test",
		                      "last_restore_test"}) {
			if (!s.contains(k)) {
				continue;
			}
			if (!s[k].is_null()) {
				line(s[k]);
			}
		}
		for (const auto& p : s["pending"]) {
			if (p.value("kind", std::string()) != "stream") {
				line(p);
			}
		}
		for (const auto& al : s["alerts"]) {
			std::printf("%s %s: %s\n", al.value("severity", std::string()) == "error" ? "ERROR" : "warn ",
				al.value("code", std::string()).c_str(), al.value("message", std::string()).c_str());
		}
		if (s["alerts"].empty()) {
			std::printf("No alerts.\n");
		}
		return error ? kRefused : kOk;
	}
	if (sub == "ls") {
		std::string query;
		for (size_t i = 1; i + 1 < args.size(); i += 2) {
			if (args[i] == "--kind") {
				query += (query.empty() ? "?" : "&") + std::string("kind=") + UrlEncode(args[i + 1]);
			}
			else if (args[i] == "--limit") {
				query += (query.empty() ? "?" : "&") + std::string("limit=") + UrlEncode(args[i + 1]);
			}
			else {
				return Usage();
			}
		}
		if (args.size() % 2 == 0) {
			return Usage();
		}
		auto a = api.Call("GET", "backups" + query);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body["items"]).c_str());
			return kOk;
		}
		std::printf("  %-6s %-12s %-9s %-4s %-19s %-19s %-12s %s\n", "RUN", "KIND", "STATE", "OK", "STARTED", "ENDED", "BY", "DETAIL");
		for (const auto& r : a.body["items"]) {
			line(r);
		}
		return kOk;
	}
	if (sub == "run" && (args.size() == 2 || (args.size() == 3 && args[1] == "restore_test" && args[2] == "--lan"))) {
		json body = json{{"kind", args[1]}};
		if (args.size() == 3) {
			body["from"] = "lan";
		}
		auto a = api.Call("POST", "backups/run", &body);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			std::printf("%s requested: run %s (the backup container takes it within 15 s; hsctl backup ls --kind %s)\n",
				args[1].c_str(), a.body["id"].dump().c_str(), args[1].c_str());
		}
		return kOk;
	}
	return Usage();
}

int Proc(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	if (sub == "ls") {
		std::string node;
		for (size_t i = 1; i < args.size(); ++i) {
			if (args[i] == "--node" && i + 1 < args.size()) {
				node = args[++i];
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("GET", "processes");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		const auto& l = a.body["listener"];
		if (!l.value("listening", false)) {
			std::printf("hs-control has no node listener (control.host_port)\n");
		}
		const auto& nodes = a.body["nodes"];
		if (nodes.empty()) {
			std::printf("No node has connected.\n");
		}
		for (const auto& n : nodes) {
			if (!node.empty() && n.value("node", std::string()) != node) {
				continue;
			}
			std::printf(
				"node %s (machine %s, build %s, pid %d)%s%s\n", n.value("node", std::string()).c_str(),
				n.value("machine", std::string()).c_str(), n.value("build", std::string()).c_str(), n.value("pid", 0),
				n.value("connected", false) ? "" : "  NOT CONNECTED", n.value("compatible", true) ? "" : "  UNKNOWN NODE PROTOCOL"
			);
			std::printf("  %-18s %-9s %8s %8s %4s %4s %-11s %10s  %s\n", "NAME", "STATE", "PID", "UPTIME", "RST", "WIN",
				"PORTS", "PSS", "LAST EXIT");
			for (const auto& p : n["processes"]) {
				std::string last;
				if (p.contains("last_exit") && p["last_exit"].is_object()) {
					const auto& e = p["last_exit"];
					last = e.value("reason", std::string());
					if (e.contains("status") && e["status"].is_number()) {
						last += fmt::format(" {}", e["status"].get<int>());
					}
					if (e.contains("signal_name") && e["signal_name"].is_string()) {
						last += " " + e["signal_name"].get<std::string>();
					}
					if (e.value("counted", false)) {
						last += " (counted)";
					}
					if (e.contains("error") && e["error"].is_string()) {
						last += ": " + e["error"].get<std::string>();
					}
				}
				std::string pss = "-";
				if (p.contains("memory") && p["memory"].is_object()) {
					pss = fmt::format("{} MB", p["memory"].value("pss_kb", 0) / 1024);
				}
				std::printf(
					"  %-18s %-9s %8d %8s %4d %4d %-11s %10s  %s\n", p.value("name", std::string()).c_str(),
					p.value("state", std::string()).c_str(), p.value("pid", 0),
					p.value("pid", 0) ? Age(p.value("uptime_s", int64_t(0))).c_str() : "-", p.value("restarts", 0),
					p.value("in_window", 0), p["ports"].is_string() ? p["ports"].get<std::string>().c_str() : "-",
					pss.c_str(), last.c_str()
				);
				const auto detail = p.value("detail", std::string());
				if (p.value("state", std::string()) == "failed" || p.value("state", std::string()) == "waiting") {
					std::printf("  %-18s %s\n", "", detail.c_str());
				}
			}
		}
		return kOk;
	}
	if ((sub != "start" && sub != "stop" && sub != "restart") || args.size() < 2 || args[1].empty() || args[1][0] == '-') {
		return Usage();
	}
	const auto& name = args[1];
	json        body = json::object();
	json        argl = json::array();
	for (size_t i = 2; i < args.size(); ++i) {
		const auto& a   = args[i];
		const bool  has = i + 1 < args.size();
		if (a == "--node" && has) {
			body["node"] = args[++i];
		}
		else if (sub == "start" && a == "--bin" && has) {
			body["bin"] = args[++i];
		}
		else if (sub == "start" && a == "--release" && has) {
			body["release"] = args[++i];
		}
		else if (sub == "start" && a == "--arg" && has) {
			argl.push_back(args[++i]);
		}
		else if (sub == "start" && a == "--restart" && has) {
			body["restart"] = args[++i];
		}
		else if (sub == "start" && a == "--ports" && has) {
			body["ports"] = args[++i];
		}
		else if (sub == "start" && a == "--kind" && has) {
			body["kind"] = args[++i];
		}
		else if (sub == "start" && a == "--watchdog") {
			body["watchdog"] = true;
		}
		else if (sub != "start" && a == "--signal" && has) {
			body["signal"] = args[++i];
		}
		else if (sub != "start" && a == "--timeout" && has) {
			body["timeout_s"] = std::atoi(args[++i].c_str());
		}
		else if (sub == "stop" && a == "--force") {
			body["force"] = true;
		}
		else {
			return Usage();
		}
	}
	if (body.contains("bin") != body.contains("release")) {
		std::fprintf(stderr, "--bin and --release go together (a binary of a release)\n");
		return kUsage;
	}
	if (!argl.empty()) {
		if (!body.contains("bin")) {
			std::fprintf(stderr, "--arg needs --release and --bin (a new or replaced entry)\n");
			return kUsage;
		}
		body["args"] = argl;
	}
	api.SetReadTimeout(body.contains("timeout_s") ? std::max(60, body["timeout_s"].get<int>() + 30) : 120);
	auto r = api.Call("POST", fmt::format("processes/{}/{}", UrlEncode(name), sub), &body);
	if (!Good(r)) {
		return Fail(r, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(r.body).c_str());
		return kOk;
	}
	if (sub == "stop") {
		const auto& e = r.body.contains("exit") ? r.body["exit"] : json();
		if (e.is_object()) {
			std::printf("%s stopped (pid %d, %s)\n", name.c_str(), e.value("pid", 0), e.value("reason", std::string()).c_str());
		}
		else {
			std::printf("%s stopped (it was %s)\n", name.c_str(), r.body.value("was", std::string("not running")).c_str());
		}
	}
	else if (r.body.value("self", false)) {
		std::printf("%s is the hs-control that answered: hs-node restarts it in %d ms\n", name.c_str(),
			r.body.value("restart_in_ms", 0));
	}
	else {
		std::printf("%s %s: %s, pid %d%s\n", name.c_str(), sub == "start" ? "started" : "restarted",
			r.body.value("state", std::string()).c_str(), r.body.value("pid", 0),
			r.body.value("state", std::string()) == "waiting" ? (" (" + r.body.value("detail", std::string()) + ")").c_str() : "");
	}
	return kOk;
}

// --- Commands ---

int ChangePassword(Api& api, bool forced)
{
	if (forced) {
		std::fprintf(stderr, "Your password is temporary: choose a new one (at least 12 characters).\n");
	}
	auto old_pw = ReadLine("Current password: ", true);
	auto new_pw = ReadLine("New password: ", true);
	if (ReadLine("Again: ", true) != new_pw) {
		std::fprintf(stderr, "The passwords differ\n");
		return kRefused;
	}
	json body{{"old", old_pw}, {"new", new_pw}};
	auto a = api.Call("POST", "auth/password", &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	std::printf("Password changed; your other sessions have ended.\n");
	return kOk;
}

int Login(Api& api, std::string name, const Options& opt)
{
	if (name.empty()) {
		name = ReadLine("Name: ", false);
	}
	auto password = ReadLine("Password: ", true);
	json body{{"name", name}, {"password", password}, {"kind", "cli"}};
	api.SetToken("");
	auto a = api.Call("POST", "auth/login", &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	const auto stage  = a.body.value("stage", "");
	const auto ticket = a.body.value("ticket", "");
	if (stage == "enroll") {
		std::printf("TOTP is not set up for this account yet. Add this secret to an authenticator app:\n");
		std::printf("  secret:  %s\n  otpauth: %s\n", a.body.value("secret", "").c_str(), a.body.value("otpauth", "").c_str());
	}
	Answer t;
	while (true) {
		auto code = ReadLine(stage == "enroll" ? "Code from the app: " : "TOTP or recovery code: ", false);
		json tb{{"ticket", ticket}, {"code", code}};
		t = api.Call("POST", "auth/totp", &tb);
		if (Good(t)) {
			break;
		}
		const bool void_ticket = t.body.contains("error") && t.body["error"].value("ticket_void", false);
		Fail(t, api.Url());
		if (void_ticket || t.status != 401 || std::cin.eof()) {
			return kRefused;
		}
	}
	const auto token = t.body.value("token", "");
	if (!WriteSession(json{{"url", api.Url()}, {"token", token}, {"name", name}})) {
		std::fprintf(stderr, "Logged in, but cannot write %s\n", SessionPath().c_str());
		return kRefused;
	}
	api.SetToken(token);
	if (opt.json_out) {
		std::printf("%s\n", Dump(t.body["admin"]).c_str());
	}
	else {
		std::printf("Logged in as %s (%s).\n", name.c_str(), t.body.value("role", "").c_str());
	}
	if (t.body.contains("recovery_codes")) {
		std::printf("Recovery codes (each works once; keep them offline):\n");
		for (const auto& c : t.body["recovery_codes"]) {
			std::printf("  %s\n", c.get<std::string>().c_str());
		}
	}
	if (t.body.value("must_change_password", false)) {
		return ChangePassword(api, true);
	}
	return kOk;
}

int Whoami(Api& api, const Options& opt)
{
	auto a = api.Call("GET", "auth/me");
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	std::string perms;
	for (const auto& p : a.body["permissions"]) {
		perms += (perms.empty() ? "" : " ") + p.get<std::string>();
	}
	std::printf(
		"%s (%s) via %s at %s\npermissions: %s\n", a.body.value("name", "").c_str(), a.body.value("role", "").c_str(),
		a.body.value("via_token", false) ? "an API token" : a.body.value("kind", "session").c_str(), api.Url().c_str(),
		perms.c_str()
	);
	if (a.body.value("must_change_password", false)) {
		std::printf("The password is temporary: run hsctl password\n");
	}
	return kOk;
}

int Audit(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (!args.empty() && args[0] == "verify") {
		auto a = api.Call("GET", "audit/verify");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			std::printf(
				"%s: %llu sealed row(s) checked, head %llu%s%s\n", a.body.value("ok", false) ? "ok" : "BROKEN",
				static_cast<unsigned long long>(a.body.value("checked", 0ull)),
				static_cast<unsigned long long>(a.body.value("head_seq", 0ull)),
				a.body.value("problem", "").empty() ? "" : "; ", a.body.value("problem", "").c_str()
			);
		}
		return a.body.value("ok", false) ? kOk : kRefused;
	}
	std::string query;
	auto add = [&](const char* name, const std::string& v) {
		query += fmt::format("{}{}={}", query.empty() ? "?" : "&", name, UrlEncode(v));
	};
	for (size_t i = 0; i < args.size(); ++i) {
		const auto& a = args[i];
		if (i + 1 >= args.size()) {
			return Usage();
		}
		if (a == "--since") add("since", args[++i]);
		else if (a == "--until") add("until", args[++i]);
		else if (a == "--actor") add("actor", args[++i]);
		else if (a == "--action") add("action", args[++i]);
		else if (a == "--target") add("target", args[++i]);
		else if (a == "--limit") add("limit", args[++i]);
		else if (a == "--after") add("after", args[++i]);
		else return Usage();
	}
	auto a = api.Call("GET", "audit" + query);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	for (const auto& r : a.body["items"]) {
		auto s = [&](const char* k) { return r.contains(k) && r[k].is_string() ? r[k].get<std::string>() : std::string("-"); };
		std::printf(
			"%llu %s %-9s %-16s %-24s %-6s %s %s %s%s\n", static_cast<unsigned long long>(r.value("id", 0ull)),
			s("at").c_str(), s("source").c_str(), s("admin_name").c_str(), s("action").c_str(), s("result").c_str(),
			s("target_type").c_str(), s("target_key").c_str(), s("message").c_str(),
			r["seal_seq"].is_null() ? " (unsealed)" : ""
		);
	}
	if (a.body["next"].is_string()) {
		std::printf("more: hsctl audit ... --after %s\n", a.body["next"].get<std::string>().c_str());
	}
	return kOk;
}

// The account id for a name (from GET admins).
std::optional<uint32_t> AccountId(Api& api, const std::string& name, int& rc)
{
	auto a = api.Call("GET", "admins");
	if (!Good(a)) {
		rc = Fail(a, api.Url());
		return std::nullopt;
	}
	for (const auto& r : a.body["items"]) {
		auto n = r.value("name", "");
		if (n.size() == name.size() &&
		    std::equal(n.begin(), n.end(), name.begin(), [](char x, char y) { return std::tolower(x) == std::tolower(y); })) {
			return r.value("id", 0u);
		}
	}
	std::fprintf(stderr, "No account named %s\n", name.c_str());
	rc = kRefused;
	return std::nullopt;
}

int Admin(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	if (sub == "ls" && args.size() == 1) {
		auto a = api.Call("GET", "admins");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& r : a.body["items"]) {
			std::string flags;
			if (r.value("disabled", false)) flags += " disabled";
			if (r.value("must_change_password", false)) flags += " temporary-password";
			if (!r.value("totp_enrolled", false)) flags += " no-totp";
			for (const auto& g : r["grants"]) flags += " +" + g.get<std::string>();
			std::printf(
				"%4u %-24s %-18s last login %s%s\n", r.value("id", 0u), r.value("name", "").c_str(),
				r.value("role", "").c_str(), When(r["last_login_at"]).c_str(), flags.c_str()
			);
		}
		return kOk;
	}
	if (sub == "add" && args.size() == 3) {
		json body{{"name", args[1]}, {"role", args[2]}};
		auto a = api.Call("POST", "admins", &body);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf(
			"Account %s (%s) created. Temporary password: %s\nAt the first login it must be changed and TOTP set up.\n",
			args[1].c_str(), args[2].c_str(), a.body.value("temporary_password", "").c_str()
		);
		return kOk;
	}
	if (args.size() < 2) {
		return Usage();
	}
	int  rc = kOk;
	auto id = AccountId(api, args[1], rc);
	if (!id) {
		return rc;
	}
	json        body;
	std::string path = fmt::format("admins/{}", *id);
	if (sub == "role" && args.size() == 3) {
		body = json{{"role", args[2]}};
	}
	else if ((sub == "disable" || sub == "enable") && args.size() == 2) {
		body = json{{"disabled", sub == "disable"}};
	}
	else if (sub == "ungrant" && args.size() == 2) {
		body = json{{"grants", json::array()}};
	}
	else if (sub == "reset" && args.size() == 2) {
		auto a = api.Call("POST", path + "/reset");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		std::printf(
			"%s reset. Temporary password: %s\nTheir sessions ended and their API tokens are revoked; at the next login "
			"TOTP is set up again.\n",
			args[1].c_str(), a.body.value("temporary_password", "").c_str()
		);
		return kOk;
	}
	else {
		return Usage();
	}
	auto a = api.Call("PATCH", path, &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	std::printf("%s: %s\n", args[1].c_str(), opt.json_out ? Dump(a.body).c_str() : "done");
	return kOk;
}

int Token(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	if (args[0] == "ls" && args.size() <= 2) {
		std::string path = "tokens";
		if (args.size() == 2) { // another account's tokens (admins.manage)
			int  rc = kOk;
			auto id = AccountId(api, args[1], rc);
			if (!id) {
				return rc;
			}
			path = fmt::format("tokens?admin={}", *id);
		}
		auto a = api.Call("GET", path);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& t : a.body["items"]) {
			const std::string revoked = t["revoked_at"].is_null() ? "" : " revoked " + When(t["revoked_at"]);
			std::printf(
				"%4u %-24s %-18s expires %s%s\n", t.value("id", 0u), t.value("name", "").c_str(),
				t.value("role", "").c_str(), When(t["expires_at"]).c_str(), revoked.c_str()
			);
		}
		return kOk;
	}
	if (args[0] == "new" && args.size() >= 2) {
		json body{{"name", args[1]}};
		for (size_t i = 2; i < args.size(); ++i) {
			if (i + 1 >= args.size()) {
				return Usage();
			}
			if (args[i] == "--role") body["role"] = args[++i];
			else if (args[i] == "--expires") body["expires"] = args[++i];
			else return Usage();
		}
		auto a = api.Call("POST", "tokens", &body);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf(
			"Token (shown once): %s\nid %u, role %s, expires %s\n", a.body.value("token", "").c_str(),
			a.body.value("id", 0u), a.body.value("role", "").c_str(), When(a.body["expires_at"]).c_str()
		);
		return kOk;
	}
	if (args[0] == "revoke" && args.size() == 2) {
		auto a = api.Call("DELETE", "tokens/" + UrlEncode(args[1]));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		std::printf("Token %s revoked.\n", args[1].c_str());
		return kOk;
	}
	return Usage();
}

int Status(Api& api, const Options& opt)
{
	auto a = api.Call("GET", "status");
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	const auto& b     = a.body;
	const auto  world = b.value("world", json::object());
	std::printf("hs-control build %s\n", b.value("build", "").c_str());
	if (world.value("connected", false)) {
		std::printf("world: connected since %s, build %s\n", When(world.value("since", json())).c_str(),
			world.value("build", "").c_str());
	}
	else {
		std::printf("world: not connected (since %s)\n", When(world.value("since", json())).c_str());
	}
	if (b.contains("feed") && b["feed"].is_object()) {
		const auto& f = b["feed"];
		std::printf("content: version %u (set %s), feed %s%s%s\n", f.value("version", 0u), f.value("set", "").c_str(),
			f.value("on", false) ? "on" : "off", f.value("applying", false) ? ", an apply is running" : "",
			f.value("current", false) ? "" : " (as world last said)");
		if (f.contains("text") && f["text"].is_string()) {
			std::printf("  %s\n", f["text"].get<std::string>().c_str());
		}
		if (f.contains("error") && f["error"].is_string()) {
			std::printf("  (content.status: %s)\n", f["error"].get<std::string>().c_str());
		}
	}
	if (b.contains("zones") && b["zones"].is_array()) {
		std::printf("zone servers: %zu\n", b["zones"].size());
		for (const auto& z : b["zones"]) {
			const auto name = z.value("short_name", "");
			std::printf("  #%-4u %-16s instance %-5u players %-4u port %u%s\n", z.value("id", 0u),
				name.empty() ? "(idle)" : name.c_str(), z.value("instance", 0u), z.value("players", 0u), z.value("port", 0u),
				z.value("booting", false) ? " booting" : "");
		}
	}
	std::printf("spire: %s\n", b.value("spire_running", false) ? "running" : "not running");
	return kOk;
}

// A whole number below 2^32, or nothing.
std::optional<uint32_t> U32(const std::string& s)
{
	if (s.empty() || s.size() > 10 || s.find_first_not_of("0123456789") != std::string::npos) {
		return std::nullopt;
	}
	const auto v = std::stoull(s);
	if (v > 0xffffffffull) {
		return std::nullopt;
	}
	return static_cast<uint32_t>(v);
}

// content published (slice M4a): the content.published fields; world checks the reload type names.
int ContentPublished(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	json body{
		{"changesets", json::array()},
		{"reloads", json::array()},
		{"npc_types", json::array()},
		{"spawn_groups", json::array()},
		{"spawn_zones", json::array()},
	};
	for (size_t i = 1; i < args.size(); ++i) {
		const auto& a   = args[i];
		const bool  arg = i + 1 < args.size();
		if (a == "--quests") {
			body["quests"] = true;
		}
		else if (a == "--reset-timers") {
			body["reset_quest_timers"] = true;
		}
		else if (a == "--summary" && arg) {
			body["summary"] = args[++i];
		}
		else if (a == "--reload" && arg) {
			body["reloads"].push_back(args[++i]);
		}
		else if (a == "--repop" && arg) {
			body["spawn_zones"].push_back(args[++i]);
			body["spawns"] = "repop";
		}
		else if ((a == "--version" || a == "--changeset" || a == "--npc-type" || a == "--spawn-group") && arg) {
			const auto v = U32(args[++i]);
			if (!v) {
				std::fprintf(stderr, "%s takes a whole number\n", a.c_str());
				return kUsage;
			}
			if (a == "--version") body["version"] = *v;
			else if (a == "--changeset") body["changesets"].push_back(*v);
			else if (a == "--npc-type") body["npc_types"].push_back(*v);
			else body["spawn_groups"].push_back(*v);
		}
		else {
			return Usage();
		}
	}
	auto r = api.Call("POST", "content/published", &body);
	if (!Good(r)) {
		return Fail(r, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(r.body).c_str());
		return kOk;
	}
	std::printf("%s\n", r.body.value("message", "").c_str());
	std::printf("Version %u live; invalidation sent to %u zone servers", r.body.value("version", 0u), r.body.value("sent", 0u));
	if (r.body.value("repopped", 0u)) {
		std::printf("; %u repopped", r.body.value("repopped", 0u));
	}
	std::printf("\n");
	if (r.body.contains("not_running") && r.body["not_running"].is_array() && !r.body["not_running"].empty()) {
		std::printf("Not running (no repop): %s\n", Dump(r.body["not_running"]).c_str());
	}
	return kOk;
}

int ContentRead(Api& api, const Options& opt, const std::vector<std::string>& args);

int Content(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (!args.empty() && args[0] == "published") {
		return ContentPublished(api, opt, args);
	}
	if (!args.empty() && (args[0] == "tables" || args[0] == "get" || args[0] == "find" || args[0] == "refs")) {
		return ContentRead(api, opt, args);
	}
	if (args.empty() || args[0] != "apply") {
		return Usage();
	}
	json body = json::object();
	for (size_t i = 1; i < args.size(); ++i) {
		if ((args[i] == "-m" || args[i] == "--note") && i + 1 < args.size()) {
			body["note"] = args[++i];
		}
		else {
			return Usage();
		}
	}
	auto a = api.Call("POST", "content/apply", &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	std::printf("%s\n", a.body.value("message", "").c_str());
	return kOk;
}

int QuestsM4b(Api& api, const Options& opt, const std::vector<std::string>& args);

int Quests(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (!args.empty() && args[0] != "reload") {
		return QuestsM4b(api, opt, args);
	}
	if (args.empty()) {
		return Usage();
	}
	json zones = json::array();
	bool reset = false;
	for (size_t i = 1; i < args.size(); ++i) {
		if (args[i] == "--reset-timers") {
			reset = true;
		}
		else if (!args[i].empty() && args[i][0] == '-') {
			return Usage();
		}
		else {
			zones.push_back(args[i]);
		}
	}
	json body{{"zones", zones.empty() ? json("*") : zones}, {"reset_timers", reset}};
	auto a = api.Call("POST", "quests/reload", &body);
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	std::printf("Quests reloaded%s: %u zone servers\n", reset ? " (timers reset)" : "", a.body.value("sent", 0u));
	if (a.body.contains("not_running") && a.body["not_running"].is_array() && !a.body["not_running"].empty()) {
		std::printf("Not running: %s\n", Dump(a.body["not_running"]).c_str());
	}
	return kOk;
}


// ---- Change sets and quests (slice M4b) ----

void PrintProblems(const json& problems)
{
	if (!problems.is_array()) {
		return;
	}
	for (const auto& p : problems) {
		const auto path = p.value("path", "");
		const int  line = p.value("line", 0);
		std::fprintf(
			stderr, "  %s%s%s %s: %s\n", path.empty() ? "(content)" : path.c_str(),
			line ? fmt::format(":{}", line).c_str() : "", "", p.value("error", true) ? "error" : "warning",
			p.value("message", "").c_str()
		);
	}
}

// An error answer, with the problems or conflicts it carries.
int FailWithDetails(const Answer& a, const std::string& url)
{
	const int rc = Fail(a, url);
	if (a.body.contains("error") && a.body["error"].is_object() && a.body["error"].contains("details")) {
		const auto& d = a.body["error"]["details"];
		if (d.is_object()) {
			PrintProblems(d.value("problems", json::array()));
			PrintProblems(d.value("warnings", json::array()));
			for (const auto& c : d.value("conflicts", json::array())) {
				std::fprintf(stderr, "  conflict: %s %s %s: %s\n", c.value("table", "").c_str(), Dump(c["key"]).c_str(),
					c.value("op", "").c_str(), c.value("why", "").c_str());
			}
		}
		else {
			PrintProblems(d);
		}
	}
	return rc;
}

std::optional<std::string> ReadFile(const std::string& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return std::nullopt;
	}
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void PrintSet(const json& b)
{
	std::printf(
		"#%llu %-10s live %-7s v%s  %s  (by %s)\n", static_cast<unsigned long long>(b.value("id", 0ull)),
		b.value("state", "").c_str(), b.value("live_state", "").c_str(),
		b["content_version"].is_number() ? std::to_string(b["content_version"].get<uint32_t>()).c_str() : "-",
		b.value("title", "").c_str(), b.value("created_by", "").c_str()
	);
}

// POST changesets: the new change set's id, or 0 (the error printed).
uint64_t NewSet(Api& api, const std::string& title, const std::string& description, int& rc)
{
	json body{{"title", title}, {"description", description}};
	auto a = api.Call("POST", "changesets", &body);
	if (!Good(a)) {
		rc = FailWithDetails(a, api.Url());
		return 0;
	}
	return a.body.value("id", 0ull);
}

// The rows edited outside change sets a validation found (domain and key), the first 20.
void PrintDirectEdits(const json& validation)
{
	const auto keys = validation.value("direct_edit_keys", json::array());
	size_t     n    = 0;
	for (const auto& k : keys) {
		if (n++ == 20) {
			std::printf("  ... %zu more\n", keys.size() - 20);
			break;
		}
		if (k.is_array() && k.size() == 2 && k[0].is_number_integer() && k[1].is_string()) {
			std::printf("  direct edit: domain %d key %s\n", k[0].get<int>(), k[1].get<std::string>().c_str());
		}
	}
}

// Before a publish with spawns: repop, who is in each zone it would repop (a repop despawns every NPC there and
// clears quest and zone timers: running encounters break). True to go on: nobody is there, --yes was given, or the
// caller says yes at the prompt. Without a terminal, players there and no --yes: false (nothing is published).
bool ConfirmRepop(Api& api, const Options& opt, uint64_t id, bool yes)
{
	FILE* out = opt.json_out ? stderr : stdout;
	auto  v   = api.Call("POST", fmt::format("changesets/{}/validate", id));
	if (!Good(v) || !v.body.contains("spawn_zones") || !v.body["spawn_zones"].is_array()) {
		return true; // the publish refuses what does not validate, and says why
	}
	auto     status = api.Call("GET", "status");
	uint32_t total  = 0;
	for (const auto& z : v.body["spawn_zones"]) {
		if (!z.is_string()) {
			continue;
		}
		uint32_t players = 0;
		bool     known   = Good(status) && status.body.contains("zones") && status.body["zones"].is_array();
		if (known) {
			for (const auto& running : status.body["zones"]) {
				if (running.value("short_name", "") == z.get<std::string>()) {
					players += running.value("players", 0u);
				}
			}
		}
		total += players;
		std::fprintf(out, "Repop of %s: %s players there; every NPC there respawns, and encounters and quest timers "
			"there reset.\n", z.get<std::string>().c_str(), known ? std::to_string(players).c_str() : "unknown");
	}
	if (total == 0 || yes) {
		return true;
	}
#ifndef _WIN32
	const bool terminal = isatty(STDIN_FILENO) != 0;
#else
	const bool terminal = false;
#endif
	if (terminal && !opt.json_out) {
		const auto answer = ReadLine(fmt::format("{} players are there. Publish and repop now? [y/N] ", total).c_str(), false);
		if (answer == "y" || answer == "Y" || answer == "yes") {
			return true;
		}
		std::fprintf(stderr, "Change set %llu is not published.\n", static_cast<unsigned long long>(id));
		return false;
	}
	std::fprintf(stderr, "%u players are in the zones it would repop: give --yes to publish and repop anyway. Change set "
		"%llu is not published.\n", total, static_cast<unsigned long long>(id));
	return false;
}

// Publishes (or, for a content developer, submits) a change set and prints the outcome. With repop, who is in the
// zones first (ConfirmRepop).
int PublishSet(Api& api, const Options& opt, uint64_t id, bool repop, bool reset, bool yes = false)
{
	if (repop && !ConfirmRepop(api, opt, id, yes)) {
		return kRefused;
	}
	json body{{"spawns", repop ? "repop" : "next_boot"}, {"reset_quest_timers", reset}};
	auto a = api.Call("POST", fmt::format("changesets/{}/publish", id), &body);
	if (!Good(a)) {
		return FailWithDetails(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	if (a.status == 202) {
		std::printf("Change set %llu submitted for review: an admin or owner approves and publishes it.\n",
			static_cast<unsigned long long>(id));
		return kOk;
	}
	std::printf("Change set %llu published: content version %u (%u rows); world is told now (live_state pending "
		"until it confirms).\n", static_cast<unsigned long long>(id), a.body.value("version", 0u), a.body.value("rows", 0u));
	if (a.body.value("direct_edits", 0u)) {
		std::printf("%u rows edited outside change sets went live with it.\n", a.body.value("direct_edits", 0u));
	}
	PrintProblems(a.body.value("warnings", json::array()));
	return kOk;
}

// What a put is based on: the script's hash when it was read (hs-control refuses with 409 when it changed since), or
// that it did not exist (an insert: 409 when someone made it meanwhile). Neither: the script as it is at the put.
struct ScriptBase {
	std::optional<std::string> hash;
	bool                       insert = false;
};

// PUT one quest_scripts row (body nullopt: delete).
int PutScript(Api& api, uint64_t id, const std::string& path, const std::optional<std::string>& script,
	const ScriptBase& base)
{
	json body{{"table", "quest_scripts"}, {"key", {{"path", path}}},
		{"op", !script ? "delete" : base.insert ? "insert" : ""}};
	if (script) {
		body["row"] = json{{"path", path}, {"body", *script}};
	}
	if (base.hash) {
		body["base_hash"] = *base.hash;
	}
	auto a = api.Call("PUT", fmt::format("changesets/{}/rows", id), &body);
	if (!Good(a)) {
		return FailWithDetails(a, api.Url());
	}
	PrintProblems(a.body.value("problems", json::array()));
	return kOk;
}

std::optional<uint64_t> U64(const std::string& s)
{
	if (s.empty() || s.size() > 19 || s.find_first_not_of("0123456789") != std::string::npos) {
		return std::nullopt;
	}
	return std::stoull(s);
}

// put, rm, edit: into --draft ID, or a new change set published at once.
int QuestChange(Api& api, const Options& opt, const std::string& path, const std::optional<std::string>& script,
	std::string title, std::optional<uint64_t> draft, bool reset, const ScriptBase& base)
{
	int rc = kOk;
	if (draft) {
		rc = PutScript(api, *draft, path, script, base);
		if (rc == kOk && !opt.json_out) {
			std::printf("%s %s in change set %llu (not published).\n", script ? "Put" : "Removal of", path.c_str(),
				static_cast<unsigned long long>(*draft));
		}
		return rc;
	}
	if (title.empty()) {
		title = fmt::format("{} {}", script ? "quests put" : "quests rm", path);
	}
	const auto id = NewSet(api, title.substr(0, 200), "", rc);
	if (!id) {
		return rc;
	}
	rc = PutScript(api, id, path, script, base);
	if (rc != kOk) {
		std::fprintf(stderr, "Change set %llu is left as a draft.\n", static_cast<unsigned long long>(id));
		return rc;
	}
	rc = PublishSet(api, opt, id, false, reset);
	if (rc != kOk) {
		std::fprintf(stderr, "Change set %llu is left unpublished (hsctl cs show %llu).\n",
			static_cast<unsigned long long>(id), static_cast<unsigned long long>(id));
	}
	return rc;
}

// A new file only this user can read, made with O_EXCL (mkstemps) in the temporary directory; `ext` kept as its
// suffix so the editor knows the language.
std::optional<fs::path> WriteTempFile(const std::string& text, std::string ext)
{
	if (ext.size() > 16 || ext.find_first_of("/\\") != std::string::npos) {
		ext.clear();
	}
#ifdef _WIN32
	if (ext.find_first_not_of(".-_0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string::npos) {
		ext.clear();
	}
	uint64_t nonce = 0;
	if (uv_random(nullptr, nullptr, &nonce, sizeof(nonce), 0, nullptr) != 0) return std::nullopt;
	const auto path = fs::temp_directory_path() / ("hsctl-" + std::to_string(nonce) + ext);
	const auto file = hs::win::CreatePrivateFile(path);
	if (file == INVALID_HANDLE_VALUE) return std::nullopt;
	if (!hs::win::WriteAndFlush(file, text)) {
		DeleteFileW(path.c_str());
		return std::nullopt;
	}
	return path;
#else
	std::string name = (fs::temp_directory_path() / ("hsctl-XXXXXX" + ext)).string();
	const int   fd   = mkstemps(name.data(), static_cast<int>(ext.size()));
	if (fd < 0) {
		return std::nullopt;
	}
	size_t at = 0;
	while (at < text.size()) {
		const auto n = ::write(fd, text.data() + at, text.size() - at);
		if (n <= 0) {
			::close(fd);
			fs::remove(name);
			return std::nullopt;
		}
		at += static_cast<size_t>(n);
	}
	::close(fd);
	return fs::path(name);
#endif
}

// $EDITOR (vi when unset) on `file`. The editor setting goes through the shell as git's does (it may hold
// arguments); the file is the shell's $1, never part of the command text.
bool RunEditor(const fs::path& file)
{
#ifdef _WIN32
	const auto* editor = _wgetenv(L"EDITOR");
	std::wstring command = editor && *editor ? editor : L"notepad.exe";
	command += L" \"" + file.wstring() + L"\"";
	STARTUPINFOW startup{};
	startup.cb = sizeof(startup);
	PROCESS_INFORMATION process{};
	if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
		return false;
	}
	CloseHandle(process.hThread);
	DWORD status = 1;
	const bool ok = WaitForSingleObject(process.hProcess, INFINITE) == WAIT_OBJECT_0 &&
		GetExitCodeProcess(process.hProcess, &status) && status == 0;
	CloseHandle(process.hProcess);
	return ok;
#else
	const char*       env    = std::getenv("EDITOR");
	const std::string editor = env && *env ? env : "vi";
	const std::string script = editor + " \"$1\"";
	const pid_t       pid    = fork();
	if (pid < 0) {
		return false;
	}
	if (pid == 0) {
		execl("/bin/sh", "sh", "-c", script.c_str(), "hsctl-editor", file.c_str(), static_cast<char*>(nullptr));
		_exit(127);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0) {
		if (errno != EINTR) {
			return false;
		}
	}
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

int QuestsM4b(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	const auto& sub = args[0];
	if (sub == "ls" || sub == "grep") {
		std::string query;
		std::string limit;
		std::vector<std::string> words;
		for (size_t i = 1; i < args.size(); ++i) {
			if (args[i] == "--limit" && i + 1 < args.size()) {
				limit = args[++i];
			}
			else {
				words.push_back(args[i]);
			}
		}
		if (words.size() > 1 || (sub == "grep" && words.empty())) {
			return Usage();
		}
		if (!words.empty()) {
			query = fmt::format("?{}={}", sub == "ls" ? "prefix" : "q", UrlEncode(words[0]));
		}
		if (!limit.empty()) {
			query += fmt::format("{}limit={}", query.empty() ? "?" : "&", UrlEncode(limit));
		}
		auto a = api.Call("GET", "quests" + query);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& q : a.body["items"]) {
			const auto path  = q.value("path", "");
			const auto place = q["attach"].is_string() ? q["attach"].get<std::string>() : std::string();
			std::printf("%-60s %8llu  %s%s\n", path.c_str(), static_cast<unsigned long long>(q.value("bytes", 0ull)),
				place.empty() || place == path ? "" : "-> ", place == path ? "" : place.c_str());
		}
		if (a.body["next"].is_string()) {
			std::printf("(more: --limit)\n");
		}
		return kOk;
	}
	if (sub == "cat" && args.size() == 2) {
		auto a = api.Call("GET", "quests/file?path=" + UrlEncode(args[1]));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		const auto body = a.body.value("body", "");
		std::fwrite(body.data(), 1, body.size(), stdout);
		return kOk;
	}
	if (sub == "check" && (args.size() == 2 || (args.size() == 4 && args[2] == "--as"))) {
		auto text = ReadFile(args[1]);
		if (!text) {
			std::fprintf(stderr, "Cannot read %s\n", args[1].c_str());
			return kUsage;
		}
		const auto path = args.size() == 4 ? args[3] : args[1];
		json       body{{"path", path}, {"body", *text}};
		auto       a = api.Call("POST", "quests/check", &body);
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			std::printf("%s: %s (attaches to %s)\n", path.c_str(), a.body.value("ok", false) ? "ok" : "refused",
				a.body.value("attach", "").c_str());
			PrintProblems(a.body.value("problems", json::array()));
		}
		return a.body.value("ok", false) ? kOk : kRefused;
	}
	if (sub == "put" || sub == "rm" || sub == "edit") {
		const size_t fixed = sub == "put" ? 3 : 2;
		if (args.size() < fixed) {
			return Usage();
		}
		std::string             title;
		std::optional<uint64_t> draft;
		bool                    reset = false;
		ScriptBase              base;
		for (size_t i = fixed; i < args.size(); ++i) {
			if ((args[i] == "-m" || args[i] == "--title") && i + 1 < args.size()) {
				title = args[++i];
			}
			else if (args[i] == "--base" && i + 1 < args.size() && sub != "edit") {
				base.hash = args[++i];
				if (base.hash->size() != 64 || base.hash->find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
					return Usage();
				}
			}
			else if (args[i] == "--draft" && i + 1 < args.size() && sub != "edit") {
				draft = U64(args[++i]);
				if (!draft) {
					return Usage();
				}
			}
			else if (args[i] == "--reset-timers") {
				reset = true;
			}
			else {
				return Usage();
			}
		}
		const auto& path = args[1];
		if (sub == "rm") {
			return QuestChange(api, opt, path, std::nullopt, title, draft, reset, base);
		}
		if (sub == "put") {
			auto text = ReadFile(args[2]);
			if (!text) {
				std::fprintf(stderr, "Cannot read %s\n", args[2].c_str());
				return kUsage;
			}
			return QuestChange(api, opt, path, *text, title, draft, reset, base);
		}
		// edit: a copy in a temporary file, $EDITOR, the check, then put and publish, based on the script as read:
		// a change published meanwhile makes the put a 409 conflict instead of being overwritten
		auto a = api.Call("GET", "quests/file?path=" + UrlEncode(path));
		std::string original;
		if (Good(a)) {
			original = a.body.value("body", "");
			if (a.body.contains("base_hash") && a.body["base_hash"].is_string()) {
				base.hash = a.body["base_hash"].get<std::string>();
			}
		}
		else if (a.status == 404) {
			base.insert = true;
		}
		else {
			return Fail(a, api.Url());
		}
		const auto tmp = WriteTempFile(original, fs::path(path).extension().string());
		if (!tmp) {
			std::fprintf(stderr, "Cannot make a temporary file; nothing changed.\n");
			return kRefused;
		}
		if (!RunEditor(*tmp)) {
			std::fprintf(stderr, "The editor failed; nothing changed.\n");
			fs::remove(*tmp);
			return kRefused;
		}
		auto edited = ReadFile(tmp->string());
		fs::remove(*tmp);
		if (!edited || *edited == original) {
			std::printf("No change.\n");
			return kOk;
		}
		json body{{"path", path}, {"body", *edited}};
		auto c = api.Call("POST", "quests/check", &body);
		if (!Good(c)) {
			return FailWithDetails(c, api.Url());
		}
		PrintProblems(c.body.value("problems", json::array()));
		if (!c.body.value("ok", false)) {
			std::fprintf(stderr, "The script does not pass its checks; nothing published.\n");
			return kRefused;
		}
		return QuestChange(api, opt, path, *edited, title, std::nullopt, reset, base);
	}
	if (sub == "log" && args.size() >= 2) {
		std::string limit;
		for (size_t i = 2; i < args.size(); ++i) {
			if (args[i] == "--limit" && i + 1 < args.size()) {
				limit = args[++i];
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("GET", "quests/history?path=" + UrlEncode(args[1]) + (limit.empty() ? "" : "&limit=" + UrlEncode(limit)));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		if (a.body.contains("reason") && a.body["reason"].is_string()) {
			std::fprintf(stderr, "No history: %s\n", a.body["reason"].get<std::string>().c_str());
			return a.body.value("repository", false) ? kRefused : kOk;
		}
		const auto& items = a.body["items"];
		if (!items.is_array() || items.empty()) {
			std::printf("No commits touch %s.\n", args[1].c_str());
			return kOk;
		}
		for (const auto& e : items) {
			const auto date = e.value("date", "");
			std::printf("%.12s  %-19.19s  %-16s  %s\n", e.value("sha", "").c_str(), date.c_str(),
				e.value("author", "").c_str(), e.value("subject", "").c_str());
		}
		return kOk;
	}
	if (sub == "show" && args.size() >= 3) {
		bool body_only = false;
		for (size_t i = 3; i < args.size(); ++i) {
			if (args[i] == "--body") {
				body_only = true;
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("GET", "quests/history/" + UrlEncode(args[1]) + "?path=" + UrlEncode(args[2]));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		if (body_only) {
			if (!a.body["body"].is_string()) {
				std::fprintf(stderr, "%s is not in commit %s (it was removed there)\n", args[2].c_str(), args[1].c_str());
				return kRefused;
			}
			const auto text = a.body["body"].get<std::string>();
			std::fwrite(text.data(), 1, text.size(), stdout);
			return kOk;
		}
		std::printf("commit %s\nAuthor: %s\nDate:   %s\n\n    %s\n\n", a.body.value("sha", "").c_str(),
			a.body.value("author", "").c_str(), a.body.value("date", "").c_str(), a.body.value("subject", "").c_str());
		const auto diff = a.body.value("diff", "");
		std::fwrite(diff.data(), 1, diff.size(), stdout);
		return kOk;
	}
	if (sub == "test") {
		json body{{"paths", json::array()}};
		for (size_t i = 1; i < args.size(); ++i) {
			if (args[i] == "--draft" && i + 1 < args.size()) {
				auto d = U64(args[++i]);
				if (!d) {
					return Usage();
				}
				body["changeset"] = *d;
			}
			else if (!args[i].empty() && args[i][0] == '-') {
				return Usage();
			}
			else {
				body["paths"].push_back(args[i]);
			}
		}
		if (body["paths"].empty() && !body.contains("changeset")) {
			return Usage();
		}
		auto a = api.Call("POST", "quests/tests", &body);
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		const auto job = a.body.value("job", 0ull);
		if (!opt.json_out) {
			std::fprintf(stderr, "Test job %llu started\n", static_cast<unsigned long long>(job));
		}
		// follow the job: its output as it comes, then its result (a job outlives hsctl; GET jobs/ID reads it later)
		uint64_t   after    = 0;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(30);
		while (true) {
			auto j = api.Call("GET", fmt::format("jobs/{}?after={}", job, after));
			if (!Good(j)) {
				return Fail(j, api.Url());
			}
			const auto out = j.body.value("output", "");
			if (!opt.json_out && !out.empty()) {
				std::fwrite(out.data(), 1, out.size(), stdout);
				std::fflush(stdout);
			}
			after = j.body.value("next", after);
			if (j.body.value("finished", false)) {
				const auto state = j.body.value("state", "error");
				if (opt.json_out) {
					j.body.erase("output");
					std::printf("%s\n", Dump(j.body).c_str());
				}
				else if (j.body.value("truncated", false)) {
					std::printf("(the job's output was cut at its limit; the summary above is complete)\n");
				}
				if (!opt.json_out && state == "error") {
					const auto& r = j.body["result"];
					std::fprintf(stderr, "The test job could not run: %s\n",
						r.is_object() && r.contains("runner_error") && r["runner_error"].is_string()
							? r["runner_error"].get<std::string>().c_str() : "no reason given");
				}
				return state == "passed" ? kOk : kRefused;
			}
			if (std::chrono::steady_clock::now() > deadline) {
				std::fprintf(stderr, "Gave up waiting for test job %llu (hsctl --json ... GET jobs/%llu later)\n",
					static_cast<unsigned long long>(job), static_cast<unsigned long long>(job));
				return kRefused;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(500));
		}
	}
	if (sub == "restore" && args.size() >= 3) {
		json body{{"path", args[1]}, {"sha", args[2]}};
		for (size_t i = 3; i < args.size(); ++i) {
			if (args[i] == "--draft" && i + 1 < args.size()) {
				auto d = U64(args[++i]);
				if (!d) {
					return Usage();
				}
				body["changeset"] = *d;
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("POST", "quests/restore", &body);
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		const auto id = a.body.value("id", 0ull);
		std::printf("%s as of %.12s is in change set %llu (not published: hsctl cs publish %llu).\n", args[1].c_str(),
			args[2].c_str(), static_cast<unsigned long long>(id), static_cast<unsigned long long>(id));
		PrintProblems(a.body.value("problems", json::array()));
		return kOk;
	}
	return Usage();
}

int RowCommand(Api& api, const Options& opt, uint64_t id, const std::string& sub, std::vector<std::string> args);
int DocCommand(Api& api, const Options& opt, uint64_t id, const std::vector<std::string>& args);

int ChangeSets(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	if (args.empty()) {
		return Usage();
	}
	const auto& sub = args[0];
	if (sub == "new" && args.size() >= 2) {
		std::string description;
		for (size_t i = 2; i < args.size(); ++i) {
			if ((args[i] == "-d" || args[i] == "--description") && i + 1 < args.size()) {
				description = args[++i];
			}
			else {
				return Usage();
			}
		}
		json body{{"title", args[1]}, {"description", description}};
		auto a = api.Call("POST", "changesets", &body);
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			std::printf("Change set %llu created.\n", static_cast<unsigned long long>(a.body.value("id", 0ull)));
		}
		return kOk;
	}
	if (sub == "ls") {
		std::string query;
		for (size_t i = 1; i < args.size(); ++i) {
			if ((args[i] == "--state" || args[i] == "--limit") && i + 1 < args.size()) {
				query += fmt::format("{}{}={}", query.empty() ? "?" : "&", args[i].substr(2), UrlEncode(args[i + 1]));
				++i;
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("GET", "changesets" + query);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& b : a.body["items"]) {
			PrintSet(b);
		}
		return kOk;
	}
	if (args.size() < 2) {
		return Usage();
	}
	const auto id = U64(args[1]);
	if (!id) {
		std::fprintf(stderr, "A change set id is a whole number\n");
		return kUsage;
	}
	if (sub == "show" && args.size() == 2) {
		auto a = api.Call("GET", fmt::format("changesets/{}", *id));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		const auto& b = a.body;
		PrintSet(b);
		if (b["description"].is_string() && !b["description"].get<std::string>().empty()) {
			std::printf("  %s\n", b["description"].get<std::string>().c_str());
		}
		if (b["reviewed_by"].is_string()) {
			std::printf("  reviewed by %s at %s%s%s\n", b["reviewed_by"].get<std::string>().c_str(),
				When(b["reviewed_at"]).c_str(), b["review_note"].is_string() ? ": " : "",
				b["review_note"].is_string() ? b["review_note"].get<std::string>().c_str() : "");
		}
		if (b["published_by"].is_string()) {
			std::printf("  published by %s at %s; live %s%s\n", b["published_by"].get<std::string>().c_str(),
				When(b["published_at"]).c_str(), b.value("live_state", "").c_str(),
				b["live_at"].is_number() ? (" at " + When(b["live_at"])).c_str() : "");
		}
		if (b["git_commit"].is_string()) {
			std::printf("  quests git commit %s\n", b["git_commit"].get<std::string>().c_str());
		}
		for (const auto& r : b["rows"]) {
			std::printf("  %-7s %s %s\n", r.value("op", "").c_str(), r.value("table", "").c_str(), Dump(r["key"]).c_str());
		}
		if (b["validation"].is_object()) {
			PrintProblems(b["validation"].value("problems", json::array()));
		}
		return kOk;
	}
	if (sub == "set" || sub == "insert" || sub == "delete" || sub == "unset") {
		return RowCommand(api, opt, *id, sub, std::vector<std::string>(args.begin() + 2, args.end()));
	}
	if (sub == "doc") {
		return DocCommand(api, opt, *id, std::vector<std::string>(args.begin() + 2, args.end()));
	}
	if (sub == "validate" && args.size() == 2) {
		auto a = api.Call("POST", fmt::format("changesets/{}/validate", *id));
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf("Change set %llu validates: it would make content version %u", static_cast<unsigned long long>(*id),
			a.body.value("version", 0u));
		if (a.body.value("direct_edits", 0u)) {
			std::printf("; %u rows edited outside change sets will go live too", a.body.value("direct_edits", 0u));
		}
		std::printf(".\n");
		PrintDirectEdits(a.body);
		PrintProblems(a.body.value("warnings", json::array()));
		return kOk;
	}
	if (sub == "publish") {
		bool repop = false, reset = false, yes = false;
		for (size_t i = 2; i < args.size(); ++i) {
			if (args[i] == "--repop") repop = true; // refused by hs-control when the set holds no spawn rows
			else if (args[i] == "--reset-timers") reset = true;
			else if (args[i] == "--yes") yes = true;
			else return Usage();
		}
		if (yes && !repop) {
			return Usage();
		}
		return PublishSet(api, opt, *id, repop, reset, yes);
	}
	if (sub == "submit" || sub == "approve" || sub == "reject" || sub == "abandon") {
		std::string note;
		bool        publish = false, repop = false, yes = false;
		for (size_t i = 2; i < args.size(); ++i) {
			if ((args[i] == "-m" || args[i] == "--note") && i + 1 < args.size() && (sub == "approve" || sub == "reject")) {
				note = args[++i];
			}
			else if (args[i] == "--publish" && sub == "approve") {
				publish = true;
			}
			else if (args[i] == "--repop" && sub == "approve") {
				repop = true;
			}
			else if (args[i] == "--yes" && sub == "approve") {
				yes = true;
			}
			else {
				return Usage();
			}
		}
		json body{{"note", note}};
		auto a = api.Call("POST", fmt::format("changesets/{}/{}", *id, sub), &body);
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out && !publish) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else if (!opt.json_out) {
			std::printf("Change set %llu %s.\n", static_cast<unsigned long long>(*id), a.body.value("state", "").c_str());
			if (sub == "approve" && a.body.contains("validation") && a.body["validation"].is_object()) {
				// what the approval covers beyond the set's own rows
				PrintDirectEdits(a.body["validation"]);
			}
		}
		if ((repop && !publish) || (yes && !repop)) {
			return Usage();
		}
		return publish ? PublishSet(api, opt, *id, repop, false, yes) : kOk;
	}
	if (sub == "revert" && args.size() == 2) {
		auto a = api.Call("POST", fmt::format("changesets/{}/revert", *id));
		if (!Good(a)) {
			return FailWithDetails(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		std::printf("Change set %llu made: it reverts %llu (publish it with hsctl cs publish %llu).\n",
			static_cast<unsigned long long>(a.body.value("id", 0ull)), static_cast<unsigned long long>(*id),
			static_cast<unsigned long long>(a.body.value("id", 0ull)));
		return kOk;
	}
	return Usage();
}

// ---- Content rows (slice M6) ----

// "col=value[,col=value]" into a JSON object of text (a value \N is null); nullopt when malformed.
std::optional<json> KeyArg(const std::string& text)
{
	json   out  = json::object();
	size_t from = 0;
	while (from <= text.size()) {
		const auto comma = text.find(',', from);
		const auto part  = text.substr(from, comma == std::string::npos ? std::string::npos : comma - from);
		const auto eq    = part.find('=');
		if (eq == std::string::npos || eq == 0) {
			return std::nullopt;
		}
		out[part.substr(0, eq)] = part.substr(eq + 1);
		if (comma == std::string::npos) {
			break;
		}
		from = comma + 1;
	}
	return out;
}

// col=value arguments into `row` (a value \N is null); false when one is malformed.
bool ColumnArgs(const std::vector<std::string>& args, json& row)
{
	for (const auto& a : args) {
		const auto eq = a.find('=');
		if (eq == std::string::npos || eq == 0) {
			std::fprintf(stderr, "'%s' is not col=value\n", a.c_str());
			return false;
		}
		const auto value = a.substr(eq + 1);
		row[a.substr(0, eq)] = value == "\\N" ? json(nullptr) : json(value);
	}
	return true;
}

// The descriptor of TABLE from GET content/tables; nullopt (printed) when unknown.
std::optional<json> TableOf(Api& api, const std::string& table, int& rc)
{
	auto a = api.Call("GET", "content/tables");
	if (!Good(a)) {
		rc = Fail(a, api.Url());
		return std::nullopt;
	}
	for (const auto& t : a.body.value("tables", json::array())) {
		if (t.value("name", "") == table) {
			return t;
		}
	}
	std::fprintf(stderr, "%s is not a table change sets hold (hsctl content tables)\n", table.c_str());
	rc = kRefused;
	return std::nullopt;
}

std::string KeyQuery(const json& key)
{
	return "?key=" + UrlEncode(Dump(key));
}

// cs set|insert|delete|unset ID TABLE ...
int RowCommand(Api& api, const Options& opt, uint64_t id, const std::string& sub, std::vector<std::string> args)
{
	if (args.empty()) {
		return Usage();
	}
	const std::string table = args[0];
	args.erase(args.begin());
	std::optional<std::string> base, like;
	std::vector<std::string>   cols;
	for (size_t i = 0; i < args.size(); ++i) {
		if (args[i] == "--base" && i + 1 < args.size() && (sub == "set" || sub == "delete")) {
			base = args[++i];
		}
		else if (args[i] == "--like" && i + 1 < args.size() && sub == "insert") {
			like = args[++i];
		}
		else {
			cols.push_back(args[i]);
		}
	}
	json body{{"table", table}};
	if (sub == "insert") {
		int        rc = kOk;
		const auto t  = TableOf(api, table, rc);
		if (!t) {
			return rc;
		}
		json row = json::object();
		if (like) {
			const auto from = KeyArg(*like);
			if (!from) {
				return Usage();
			}
			auto got = api.Call("GET", fmt::format("content/{}/row{}", UrlEncode(table), KeyQuery(*from)));
			if (!Good(got)) {
				return Fail(got, api.Url());
			}
			row = got.body.value("row", json::object());
			// only the columns a change set writes
			json hashed = json::object();
			for (const auto& c : t->value("columns", json::array())) {
				const auto name = c.value("name", "");
				if (c.value("hashed", false) && row.contains(name)) {
					hashed[name] = row[name];
				}
			}
			row = std::move(hashed);
		}
		if (!ColumnArgs(cols, row)) {
			return kUsage;
		}
		json key = json::object();
		for (const auto& k : t->value("key", json::array())) {
			const auto name = k.get<std::string>();
			if (!row.contains(name) || row[name].is_null()) {
				std::fprintf(stderr, "an insert into %s needs its key column %s=...\n", table.c_str(), name.c_str());
				return kUsage;
			}
			key[name] = row[name];
		}
		body["key"]     = key;
		body["op"]      = "insert";
		body["row"]     = row;
		body["partial"] = true;
	}
	else {
		if (cols.empty()) {
			return Usage();
		}
		const auto key = KeyArg(cols[0]);
		if (!key) {
			std::fprintf(stderr, "KEY is col=value[,col=value]\n");
			return kUsage;
		}
		if (sub == "unset") {
			auto a = api.Call("DELETE", fmt::format("changesets/{}/rows?table={}&key={}", id, UrlEncode(table), UrlEncode(Dump(*key))));
			if (!Good(a)) {
				return FailWithDetails(a, api.Url());
			}
			std::printf("%s %s taken out of change set %llu.\n", table.c_str(), Dump(*key).c_str(), static_cast<unsigned long long>(id));
			return kOk;
		}
		body["key"] = *key;
		if (sub == "delete") {
			if (cols.size() != 1) {
				return Usage();
			}
			body["op"] = "delete";
		}
		else {
			json row = json::object();
			if (cols.size() < 2 || !ColumnArgs(std::vector<std::string>(cols.begin() + 1, cols.end()), row)) {
				return Usage();
			}
			body["op"]      = "update";
			body["row"]     = row;
			body["partial"] = true;
		}
		if (base) {
			body["base_hash"] = *base;
		}
	}
	auto a = api.Call("PUT", fmt::format("changesets/{}/rows", id), &body);
	if (!Good(a)) {
		return FailWithDetails(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	std::printf("%s %s %s in change set %llu.\n", a.body.value("op", "").c_str(), table.c_str(), Dump(a.body["key"]).c_str(),
		static_cast<unsigned long long>(id));
	if (a.body.contains("note") && a.body["note"].is_string()) {
		std::printf("  %s\n", a.body["note"].get<std::string>().c_str());
	}
	PrintProblems(a.body.value("problems", json::array()));
	PrintProblems(a.body.value("warnings", json::array()));
	return kOk;
}

// policy [--changeset ID] [--keys] (slice M6b)
int Policy(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	std::string changeset;
	bool        keys = false;
	for (size_t i = 0; i < args.size(); ++i) {
		if (args[i] == "--changeset" && i + 1 < args.size()) {
			changeset = args[++i];
		}
		else if (args[i] == "--keys") {
			keys = true;
		}
		else {
			return Usage();
		}
	}
	auto a = api.Call("GET", changeset.empty() ? std::string("policy") : "policy?changeset=" + UrlEncode(changeset));
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	if (keys) {
		for (const auto& section : a.body["schema"].value("sections", json::array())) {
			for (const auto& k : section.value("keys", json::array())) {
				std::printf("[%s] %-22s %s%s\n", section.value("name", "").c_str(), k.value("name", "").c_str(),
					k.value("kind", "").c_str(), k.value("server", false) ? " (server only)" : "");
			}
		}
		return kOk;
	}
	const auto lines = [](const std::string& text) {
		std::vector<std::string> out;
		size_t                   from = 0;
		while (from < text.size()) {
			const auto end = text.find('\n', from);
			out.push_back(text.substr(from, end == std::string::npos ? std::string::npos : end - from));
			from = end == std::string::npos ? text.size() : end + 1;
		}
		return out;
	};
	const auto show = [&lines](const char* title, const json& p) {
		std::printf("%s: %zu keys, client form %llu bytes, %s\n", title, p.value("entries", json::array()).size(),
			static_cast<unsigned long long>(p.value("client_bytes", 0ull)), p.value("ok", false) ? "valid" : "INVALID");
		for (const auto& e : p.value("errors", json::array())) {
			std::printf("  error: %s\n", e.get<std::string>().c_str());
		}
		for (const auto& w : p.value("warnings", json::array())) {
			std::printf("  warning: %s\n", w.get<std::string>().c_str());
		}
		const auto server = p.value("server", "");
		if (!server.empty()) {
			std::printf("  server form:\n");
			for (const auto& line : lines(server)) {
				if (!line.empty()) {
					std::printf("    %s\n", line.c_str());
				}
			}
		}
		std::printf("  client form:\n");
		for (const auto& line : lines(p.value("client", ""))) {
			std::printf("    %s\n", line.c_str());
		}
	};
	show("Now", a.body["current"]);
	if (a.body.contains("after")) {
		std::printf("\n");
		show(fmt::format("After change set {} ({})", changeset, a.body["changeset"].value("state", "")).c_str(), a.body["after"]);
	}
	return kOk;
}

// cs doc ID TABLE KEY FILE [--base HASH]: a whole document row (a document descriptor's table, such as hs_quest),
// inserted when the key has no row, else updated; FILE "-" is the standard input.
int DocCommand(Api& api, const Options& opt, uint64_t id, const std::vector<std::string>& args)
{
	std::optional<std::string> base;
	std::vector<std::string>   rest;
	for (size_t i = 0; i < args.size(); ++i) {
		if (args[i] == "--base" && i + 1 < args.size()) {
			base = args[++i];
		}
		else {
			rest.push_back(args[i]);
		}
	}
	if (rest.size() != 3) {
		return Usage();
	}
	const auto& table = rest[0];
	const auto  key   = KeyArg(rest[1]);
	if (!key) {
		std::fprintf(stderr, "KEY is col=value[,col=value]\n");
		return kUsage;
	}
	std::optional<std::string> text;
	if (rest[2] == "-") {
		text = std::string((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
	}
	else {
		text = ReadFile(rest[2]);
	}
	if (!text) {
		std::fprintf(stderr, "Cannot read %s\n", rest[2].c_str());
		return kUsage;
	}
	json body{{"table", table}, {"key", *key}, {"row", json{{"document", *text}}}};
	if (base) {
		body["base_hash"] = *base;
	}
	auto a = api.Call("PUT", fmt::format("changesets/{}/rows", id), &body);
	if (!Good(a)) {
		return FailWithDetails(a, api.Url());
	}
	if (opt.json_out) {
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	std::printf("%s %s %s in change set %llu.\n", a.body.value("op", "").c_str(), table.c_str(), Dump(a.body["key"]).c_str(),
		static_cast<unsigned long long>(id));
	PrintProblems(a.body.value("problems", json::array()));
	return kOk;
}

// content tables|get|find|refs
int ContentRead(Api& api, const Options& opt, const std::vector<std::string>& args)
{
	const auto& sub = args[0];
	Answer      a;
	if (sub == "tables" && args.size() <= 2) {
		a = api.Call("GET", "content/tables");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& t : a.body.value("tables", json::array())) {
			if (args.size() == 2 && t.value("section", "") != args[1]) {
				continue;
			}
			std::string live = t.value("live", "");
			if (t.contains("reload")) {
				live += " " + t.value("reload", "");
			}
			std::printf("%-11s %-30s key %-28s %-20s %s\n", t.value("section", "").c_str(), t.value("name", "").c_str(),
				Dump(t["key"]).c_str(), live.c_str(),
				!t.value("loaded", false) ? "not in this database" : t.value("editable", false) ? "editable" : t.value("read_only_why", "read-only").c_str());
		}
		return kOk;
	}
	if ((sub == "get" || sub == "refs") && args.size() == 3) {
		const auto key = KeyArg(args[2]);
		if (!key) {
			std::fprintf(stderr, "KEY is col=value[,col=value]\n");
			return kUsage;
		}
		a = api.Call("GET", fmt::format("content/{}/{}{}", UrlEncode(args[1]), sub == "get" ? "row" : "refs", KeyQuery(*key)));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		if (sub == "get") {
			std::printf("%s %s  base_hash %s\n", args[1].c_str(), Dump(a.body["key"]).c_str(), a.body.value("base_hash", "").c_str());
			if (a.body["row"].contains("document") && a.body["row"]["document"].is_string()) {
				// a document descriptor's row: the document as it is
				const auto doc = a.body["row"]["document"].get<std::string>();
				std::fwrite(doc.data(), 1, doc.size(), stdout);
				if (!doc.empty() && doc.back() != '\n') {
					std::printf("\n");
				}
				return kOk;
			}
			for (const auto& [col, v] : a.body["row"].items()) {
				std::printf("  %-28s %s\n", col.c_str(), v.is_null() ? "NULL" : v.get<std::string>().c_str());
			}
			return kOk;
		}
		for (const auto& r : a.body.value("refs", json::array())) {
			std::printf("%s.%s = %s: %s%llu rows\n", r.value("table", "").c_str(), r.value("column", "").c_str(),
				r.value("value", "").c_str(), r.value("at_least", false) ? "at least " : "",
				static_cast<unsigned long long>(r.value("count", 0ull)));
			for (const auto& item : r.value("items", json::array())) {
				std::printf("  %s %s\n", Dump(item["key"]).c_str(), item.contains("label") && item["label"].is_string() ? item["label"].get<std::string>().c_str() : "");
			}
		}
		return kOk;
	}
	if (sub == "find" && args.size() >= 2) {
		std::string query;
		const auto  add = [&](const std::string& k, const std::string& v) {
			query += fmt::format("{}{}={}", query.empty() ? "?" : "&", UrlEncode(k), UrlEncode(v));
		};
		for (size_t i = 2; i < args.size(); ++i) {
			if ((args[i] == "--zone" || args[i] == "--limit" || args[i] == "--after") && i + 1 < args.size()) {
				add(args[i].substr(2), args[i + 1]);
				++i;
			}
			else if (args[i].find('=') != std::string::npos && args[i][0] != '=') {
				add(args[i].substr(0, args[i].find('=')), args[i].substr(args[i].find('=') + 1));
			}
			else if (query.find("?q=") == std::string::npos && query.find("&q=") == std::string::npos) {
				add("q", args[i]);
			}
			else {
				return Usage();
			}
		}
		a = api.Call("GET", fmt::format("content/{}{}", UrlEncode(args[1]), query));
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return kOk;
		}
		for (const auto& item : a.body.value("items", json::array())) {
			std::printf("%s %s%s\n", Dump(item["key"]).c_str(),
				item.contains("label") && item["label"].is_string() ? item["label"].get<std::string>().c_str() : "",
				item.contains("zone") && item["zone"].is_string() ? (" (" + item["zone"].get<std::string>() + ")").c_str() : "");
		}
		if (a.body["next"].is_string()) {
			std::printf("... more: --after %s\n", a.body["next"].get<std::string>().c_str());
		}
		return kOk;
	}
	return Usage();
}

int TotpEnroll(Api& api)
{
	auto a = api.Call("POST", "auth/totp/enroll");
	if (!Good(a)) {
		return Fail(a, api.Url());
	}
	std::printf("New TOTP secret (the old one works until this is confirmed):\n");
	std::printf("  secret:  %s\n  otpauth: %s\n", a.body.value("secret", "").c_str(), a.body.value("otpauth", "").c_str());
	json body{{"code", ReadLine("Code from the app: ", false)}};
	auto c = api.Call("POST", "auth/totp/confirm", &body);
	if (!Good(c)) {
		return Fail(c, api.Url());
	}
	std::printf("TOTP replaced. New recovery codes (each works once; keep them offline):\n");
	for (const auto& code : c.body["recovery_codes"]) {
		std::printf("  %s\n", code.get<std::string>().c_str());
	}
	return kOk;
}

} // namespace

int main(int argc, char** argv)
{
	Options                  opt;
	std::vector<std::string> args;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--url" && i + 1 < argc) {
			opt.url = argv[++i];
		}
		else if (a == "--token" && i + 1 < argc) {
			opt.token = argv[++i];
		}
		else if (a == "--json") {
			opt.json_out = true;
		}
		else if (a == "--help" || a == "-h") {
			Usage();
			return kOk;
		}
		else {
			args.push_back(a);
		}
	}
	if (args.empty()) {
		return Usage();
	}
	if (opt.token.empty()) {
		if (const char* env = std::getenv("HSCTL_TOKEN"); env && *env) {
			opt.token = env;
		}
	}
	auto session = ReadSession();
	if (opt.url.empty()) {
		// A session remembers the URL it was made on; an explicit token goes to the default URL.
		opt.url = (opt.token.empty() && session && session->contains("url")) ? (*session)["url"].get<std::string>()
		                                                                       : DefaultUrl();
	}
	if (opt.token.empty() && session && session->contains("token") && args[0] != "login") {
		opt.token = (*session)["token"].get<std::string>();
	}
	Api api(opt.url, opt.token);

	const std::string        cmd = args[0];
	std::vector<std::string> rest(args.begin() + 1, args.end());
	if (cmd == "login" && rest.size() <= 1) {
		return Login(api, rest.empty() ? std::string() : rest[0], opt);
	}
	if (cmd == "logout" && rest.empty()) {
		auto a = api.Call("POST", "auth/logout");
		std::error_code ec;
		fs::remove(SessionPath(), ec);
		if (!Good(a) && a.status != 401) {
			return Fail(a, api.Url());
		}
		std::printf("Logged out.\n");
		return kOk;
	}
	if (cmd == "whoami" && rest.empty()) {
		return Whoami(api, opt);
	}
	if (cmd == "password" && rest.empty()) {
		return ChangePassword(api, false);
	}
	if (cmd == "totp" && rest.size() == 1 && rest[0] == "enroll") {
		return TotpEnroll(api);
	}
	if (cmd == "audit") {
		return Audit(api, opt, rest);
	}
	if (cmd == "admin") {
		return Admin(api, opt, rest);
	}
	if (cmd == "token") {
		return Token(api, opt, rest);
	}
	if (cmd == "status" && rest.empty()) {
		return Status(api, opt);
	}
	if (cmd == "content") {
		return Content(api, opt, rest);
	}
	if (cmd == "quests") {
		return Quests(api, opt, rest);
	}
	if (cmd == "cs") {
		return ChangeSets(api, opt, rest);
	}
	if (cmd == "policy") {
		return Policy(api, opt, rest);
	}
	if (cmd == "proc") {
		return Proc(api, opt, rest);
	}
	if (cmd == "release") {
		return Release(api, opt, rest);
	}
	if (cmd == "deploy") {
		return Deploy(api, opt, rest);
	}
	if (cmd == "backup") {
		return Backup(api, opt, rest);
	}
	if (cmd == "resume" && rest.size() == 1 && rest[0] == "rotate") {
		// client-resume.md 5.3 (slice C5-1): a new current resume key; the old current stays as the previous one
		const json empty = json::object();
		auto a = api.Call("POST", "resume/rotate", &empty);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			const auto prev = a.body.value("previous_key_id", json());
			std::printf(
				"Resume key rotated: key %s current, %s previous\n", a.body.value("key_id", json()).dump().c_str(),
				prev.is_null() ? "none" : prev.dump().c_str()
			);
		}
		return kOk;
	}
	if (cmd == "cluster" && rest.size() == 1 && rest[0] == "incidents") {
		auto a = api.Call("GET", "cluster/incidents");
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		std::printf("%s\n", Dump(a.body).c_str());
		return kOk;
	}
	if (cmd == "cluster" && !rest.empty() && (rest[0] == "pin" || rest[0] == "unpin")) {
		return ZoneCmd(api, opt, rest);
	}
	if (cmd == "cluster" && (rest.empty() || (rest.size() == 1 && rest[0] == "ls"))) {
		return ClusterShow(api, opt); // H5-7
	}
	if (cmd == "host") {
		return HostCmd(api, opt, rest); // H5-7
	}
	if (cmd == "zone") {
		return ZoneCmd(api, opt, rest); // H5-7
	}
	if (cmd == "cluster" && !rest.empty() && rest[0] == "resume") {
		return ClusterResume(api, opt, rest);
	}
	if (cmd == "cluster" && !rest.empty() && rest[0] == "move") {
		// zone-state.md 7 (slice S5-17): POST zones/{zone}/{instance}/move
		if (rest.size() < 3) {
			return Usage();
		}
		std::string zone = rest[1], instance = "0";
		if (const auto at = zone.find('@'); at != std::string::npos) {
			instance = zone.substr(at + 1);
			zone     = zone.substr(0, at);
		}
		json body = json{{"target", rest[2]}};
		for (size_t i = 3; i < rest.size(); ++i) {
			const bool more = i + 1 < rest.size();
			if (rest[i] == "--mode" && more) {
				body["mode"] = rest[++i];
			}
			else if (rest[i] == "--budget" && more) {
				body["budget_ms"] = std::strtoul(rest[++i].c_str(), nullptr, 10);
			}
			else if (rest[i] == "--fault" && more) {
				body["fault"] = rest[++i];
			}
			else if (rest[i] == "--inject") {
				body["inject"] = true;
			}
			else if (rest[i] == "--strict") {
				body["fidelity_strict"] = true;
			}
			else {
				return Usage();
			}
		}
		auto a = api.Call("POST", "zones/" + zone + "/" + instance + "/move", &body);
		const bool moved_answer = a.body.is_object() && a.body.contains("on");
		if (!Good(a) && !moved_answer) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
			return a.body.value("ok", false) ? kOk : kRefused;
		}
		std::string timings;
		if (a.body.contains("timings") && a.body["timings"].is_object()) {
			for (const auto& [k, v] : a.body["timings"].items()) {
				timings += " " + k + "=" + v.dump() + "ms";
			}
		}
		if (a.body.value("ok", false)) {
			std::printf("Moved %s to %s at epoch %llu (mode %s): frozen %llu ms, %llu player(s), %llu message(s) "
				"forwarded\n", rest[1].c_str(), rest[2].c_str(),
				static_cast<unsigned long long>(a.body.value("epoch", uint64_t{0})), a.body.value("mode", std::string()).c_str(),
				static_cast<unsigned long long>(a.body.value("freeze_ms", uint64_t{0})),
				static_cast<unsigned long long>(a.body.value("players", uint64_t{0})),
				static_cast<unsigned long long>(a.body.value("forwarded", uint64_t{0})));
			if (a.body.contains("target_ready")) {
				const auto& r = a.body["target_ready"];
				std::printf("  target: digest %s, applied in %s ms, zone sections %s\n", r.value("digest", json()).dump().c_str(),
					r.value("apply_ms", json()).dump().c_str(),
					r.value("fidelity_ok", false) ? "equal" : ("differ: " + r.value("fidelity", std::string())).c_str());
			}
			std::printf("  timings:%s\n", timings.c_str());
			return kOk;
		}
		std::printf("Move aborted, the zone stays on %s: %s\n", a.body.value("source", std::string("its host")).c_str(),
			a.body.value("reason", std::string("?")).c_str());
		std::printf("  timings:%s\n", timings.c_str());
		return kRefused;
	}
	if (cmd == "world" && !rest.empty() && rest[0] == "handover") {
		// hot-patch-ops.md 8.2 (slice D5-5): POST world/handover, with its result and timings
		json body = json::object();
		for (size_t i = 1; i < rest.size(); ++i) {
			const auto& a   = rest[i];
			const bool  has = i + 1 < rest.size();
			if (a == "--force") {
				body["force"] = true;
			}
			else if (a == "--ucs") {
				body["restart_ucs"] = true;
			}
			else if (a == "--any-build") {
				body["any_build"] = true;
			}
			else if (a == "--login") {
				body["restart_login"] = true;
			}
			else if ((a == "--standby" || a == "--node" || a == "--release") && has) {
				body[a.substr(2)] = rest[++i];
			}
			else if ((a == "--standby-wait" || a == "--leader-wait" || a == "--serving-wait") && has) {
				auto key = a.substr(2);
				std::replace(key.begin(), key.end(), '-', '_');
				body[key + "_s"] = std::atoi(rest[++i].c_str());
			}
			else {
				return Usage();
			}
		}
		// every wait the server can use, in order: the standby's start (30 s), its row, the other standbys' stop (60 s),
		// world's reply (15 s), the new leader and the link back (both from the send), the ucs/login restarts (60 s)
		auto wait_s = [&body](const char* k, int d) { return body.contains(k) ? body[k].get<int>() : d; };
		api.SetReadTimeout(30 + wait_s("standby_wait_s", 60) + 60 + 15 +
			std::max(wait_s("leader_wait_s", 30), wait_s("serving_wait_s", 60)) + 60 + 30);
		auto a = api.Call("POST", "world/handover", &body);
		if (a.status == 0 || !a.body.is_object() || !a.body.contains("result")) {
			return Good(a) ? kOk : Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else {
			auto ms = [&a](const char* k) {
				return a.body.contains(k) && a.body[k].is_number() ? fmt::format("{} ms", a.body[k].get<int64_t>())
				                                                    : std::string("-");
			};
			const auto result = a.body.value("result", std::string());
			std::printf("World handover %s (%s): %s\n", result.c_str(), a.body.value("stage", std::string()).c_str(),
				a.body.value("message", std::string()).c_str());
			std::printf("  leader:  %s -> %s%s\n", a.body.value("old_leader", std::string()).c_str(),
				a.body["new_leader"].is_string() ? a.body["new_leader"].get<std::string>().c_str() : "-",
				a.body["new_build"].is_string() ? (" (build " + a.body["new_build"].get<std::string>() + ")").c_str() : "");
			if (a.body["standby_started"].is_string()) {
				std::printf("  started: %s\n", a.body["standby_started"].get<std::string>().c_str());
			}
			for (const auto& e : a.body.value("standbys_stopped", json::array())) {
				std::printf("  stopped: %s\n", e.get<std::string>().c_str());
			}
			std::printf("  standby ready %s, world replied %s, new leader after %s%s, serving after %s\n",
				ms("standby_ready_ms").c_str(), ms("handover_reply_ms").c_str(), ms("leader_ms").c_str(),
				a.body.value("within_target", false) ? " (under 5 s)" : a.body["leader_ms"].is_number() ? " (OVER 5 s)" : "",
				ms("serving_ms").c_str());
			for (const auto& e : a.body.value("restarted", json::array())) {
				std::printf("  restarted: %s\n", e.get<std::string>().c_str());
			}
			for (const auto& e : a.body.value("errors", json::array())) {
				std::printf("  warning: %s\n", e.get<std::string>().c_str());
			}
		}
		return a.body.value("result", std::string()) == "done" ? kOk : kRefused;
	}
	if (cmd == "cluster" && !rest.empty() && rest[0] == "cold-start") {
		// world-ha.md 4.1 (slice W5-4b): the next world boot clears everything; with nodes, zones stop and world restarts
		bool yes = false, restart = true, force = false;
		for (size_t i = 1; i < rest.size(); ++i) {
			if (rest[i] == "--yes") {
				yes = true;
			}
			else if (rest[i] == "--force") {
				force = true;
			}
			else if (rest[i] == "--no-restart") {
				restart = false;
			}
			else {
				return Usage();
			}
		}
		if (!yes) {
			std::fprintf(stderr, "A cold start clears every group, raid, guild online flag, bazaar listing and merchant's "
				"sold stock, and (without --no-restart) stops every zone process and restarts world. Add --yes.\n");
			return kRefused;
		}
		json body = json{{"yes", true}, {"restart", restart}};
		if (force) {
			body["force"] = true;
		}
		auto a = api.Call("POST", "cluster/cold-start", &body);
		if (!Good(a)) {
			return Fail(a, api.Url());
		}
		if (opt.json_out) {
			std::printf("%s\n", Dump(a.body).c_str());
		}
		else if (a.body.value("aborted", false)) {
			std::printf("Cold start aborted: a zone process could not be stopped, so world was not restarted and the "
				"request was withdrawn; %s zone processes started again\n", a.body["zones_started"].dump().c_str());
			for (const auto& e : a.body["errors"]) {
				std::printf("  error: %s\n", e.get<std::string>().c_str());
			}
			return kRefused;
		}
		else if (!a.body.value("restarted", false)) {
			std::printf("Cold start requested. %s\n", a.body.value("message", std::string()).c_str());
		}
		else {
			std::printf("Cold start: %s zone processes stopped, %s worlds restarted, %s zone processes started\n",
				a.body["zones_stopped"].dump().c_str(), a.body["worlds_restarted"].dump().c_str(),
				a.body["zones_started"].dump().c_str());
			for (const auto& e : a.body["errors"]) {
				std::printf("  error: %s\n", e.get<std::string>().c_str());
			}
			return a.body["errors"].empty() ? kOk : kRefused;
		}
		return kOk;
	}
	return Usage();
}
