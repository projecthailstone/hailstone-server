#include "hs-control/api/definitions.h"
#include "hs-control/api/support.h"
#include "hs-control/api/crashes.h"
#include "hs-control/api/chat.h"
#include "hs-control/api/storage.h"
#include "hs-control/api/currency.h"
#include "hs-control/api/quest_state.h"
#include "hs-control/api/webhooks.h"
#include "hs-control/api/client_files.h"
#include "hs-control/api/item_icons.h"
#include "hs-control/api/zone_map.h"
#include "hs-control/api/configuration.h"
#include "hs-control/crash_webhook_destination.h"
#include "hs-control/auth/crypto.h"
#include "common/hs_reload_choices.h"
#include "ucs/chatchannel.h"
#include "common/eqemu_config.h"
#include "common/event/event_loop.h"

#include <iostream>
#include <filesystem>
#include <cstdlib>
#include <stdexcept>
#include <utility>
#ifndef _WIN32
#include <sys/stat.h>
#endif

using namespace hs::control;
using api::json;

int main() try
{
	ChatChannelList::AddToChannelBlockList("Staff_CHAT2");
	ChatChannelList::AddToChannelBlockList("staff_chat2");
	if (!ChatChannelList::IsOnChannelBlockList("STAFF_chat2") || ChatChannelList::IsOnChannelBlockList("staff") ||
	    ChatChannelList::GetBlockedChannelNames().size() != 1) throw std::runtime_error("UCS reservation case handling");
	ChatChannelList::ClearChannelBlockList();
	if (ChatChannelList::IsOnChannelBlockList("Staff_chat2")) throw std::runtime_error("UCS reservation reload");
	std::cout << "PASS UCS reservation normalization and reload\n";
	Workers workers(1, DbSettings{});
	LoopQueue loop;
	auth::SecretKey key{};
	auth::AuthService auth_service(key);
	auth::PasswordPool passwords(0, 0);
	api::Services services{workers, loop, auth_service, passwords};
	std::filesystem::path destination_root;
#ifndef _WIN32
	char destination_template[] = "/tmp/hs-config-api-test-XXXXXX";
	char* destination_dir = ::mkdtemp(destination_template);
	if (!destination_dir) throw std::runtime_error("create private webhook test directory");
	destination_root = destination_dir;
	services.crash_alert_destination_file = (destination_root / "destination").string();
	const std::string test_webhook = "https://discord.com/api/webhooks/1/abcdefghijklmnop";
	if (SetDiscordCrashWebhookDestination(services.crash_alert_destination_file, test_webhook) !=
	    DestinationWriteResult::Applied)
		throw std::runtime_error("write private webhook test fixture");
#endif
	http::Router router;
	api::RegisterDefinitions(router, services);
	api::RegisterRuleWrites(router, services);
	api::RegisterPlayerEvents(router, services);
	api::RegisterSupport(router, services);
	api::RegisterCrashes(router, services);
	api::RegisterChat(router, services);
	api::RegisterStorage(router, services);
	api::RegisterCurrency(router, services);
	api::RegisterWebhooks(router, services);
	api::RegisterClientFiles(router, services);
	api::RegisterItemIcons(router, services);
	api::RegisterZoneMap(router, services);
	struct StartupFixture : EQEmuConfig {};
	StartupFixture config;
	config.Locked = true;
	config.MaxClients = -1;
	config.TelnetEnabled = false;
	config.WorldHTTPEnabled = false;
	config.ZonePortLow = 7000;
	config.ZonePortHigh = 7099;
	config.DefaultStatus = 10;
	config.auto_database_updates = true;
	config.MigrateAtBootSetting = false;
	config.LocalAddress = "  \t";
	config.DatabasePassword = config.WorldAddress = config.SharedKey = "fixture_private";
	api::RegisterConfiguration(router, services, &config);
	config.Locked = false;
	api::RegisterQuestState(router, services);
	api::RegisterContent(router, services);
	api::RegisterQuests(router, services);
	router.SetAuthenticator([](const std::string& token, http::AuthDone done) {
		auth::Caller caller;
		caller.role = token == "writer" ? auth::Role::Admin : token == "gm" ? auth::Role::Gm : auth::Role::ReadOnly;
		caller.perms = auth::RolePermissions(caller.role);
		if (token == "chat-manager") caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kAdminsManage;
		if (token == "triage-reader") caller.perms = auth::kPlayersRead | auth::kLogsRead;
		if (token == "players-content") caller.perms = auth::kPlayersRead | auth::kContentRead;
		if (token == "logs-content") caller.perms = auth::kLogsRead | auth::kContentRead;
		if (token == "currency-reader") caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kContentRead;
		if (token == "crash-reader") caller.perms = auth::kLogsRead | auth::kClusterRead;
		if (token == "logs") caller.perms = auth::kLogsRead;
		if (token == "webhook-admin-only") caller.perms = auth::kAdminsManage;
		if (token == "cluster") caller.perms = auth::kClusterRead;
		if (token == "rule-reader") caller.perms = auth::kRulesRead;
		if (token == "quest-metadata") caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kQuestsEdit;
		if (token == "quest-no-edit") caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kPlayersManage;
		if (token == "quest-no-logs") caller.perms = auth::kPlayersRead | auth::kQuestsEdit | auth::kPlayersManage;
		if (token == "quest-no-players") caller.perms = auth::kLogsRead | auth::kQuestsEdit | auth::kPlayersManage;
		if (token == "quest-no-publish")
			caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kPlayersManage | auth::kQuestsEdit;
		if (token == "quest-update")
			caller.perms = auth::kPlayersRead | auth::kLogsRead | auth::kPlayersManage | auth::kQuestsEdit |
			               auth::kChangesPublish;
		caller.name = "fixture";
		caller.admin_id = 1;
		done(caller);
	});
	auto call = [&](const std::string& who, const std::string& path, const json& body, int status,
	                std::string query = "", std::string method = "") {
		http::Request request;
		request.method = method.empty() ? (body.is_null() ? "GET" : "POST") : std::move(method);
		request.path = "/api/v1/" + path;
		request.query = query;
		if (!who.empty()) request.headers["authorization"] = "Bearer " + who;
		request.body = body.dump();
		http::Response response;
		bool answered = false;
		bool dispatching = true;
		router.Dispatch(request, [&](http::Response r) {
			response = std::move(r);
			answered = true;
			if (!dispatching) EQ::EventLoop::Get().Shutdown();
		});
		dispatching = false;
		if (!answered) {
			EQ::EventLoop::Get().Run();
			EQ::EventLoop::Get().Process();
		}
		if (!answered || response.status != status) throw std::runtime_error(path + " expected " + std::to_string(status));
		std::cout << "PASS " << request.method << " " << path << " " << status << '\n';
		return response;
	};
	const json valid_source =
		json::parse(R"({"kind":"definitions","repo":"owner/repo","ref":"refs/heads/main","legacy":false})");

	call("", "quests/source", nullptr, 401);
	call("", "quests/source", valid_source, 401);
	call("logs", "quests/source", nullptr, 403);
	call("logs", "quests/source", valid_source, 403);
	call("reader", "quests/source", valid_source, 503);

	services.quest_source_helper = "/disabled/test/quest_sources.py";

	call("reader", "quests/source",
		 json::parse(R"({"kind":"definitions","repo":"../bad","ref":"refs/heads/main","legacy":false})"),
		 400);
	call("reader", "quests/source",
		 json::parse(R"({"kind":"definitions","repo":"owner/repo","ref":"refs/heads/../bad","legacy":false})"),
		 400);
	call("reader", "quests/source",
		 json::parse(R"({"kind":"definitions","repo":"owner/repo","ref":"refs/heads/main","legacy":true})"),
		 400);

	services.quest_source_helper.clear();
	for (const auto* path : {"titles", "flags", "motd", "reloads", "player-events", "log-settings", "support"}) {
		call("", path, nullptr, 401);
		call("gm", path, {{"action", "save"}}, 403);
		call("writer", path, {{"action", "save"}, {"reason", " "}}, 400);
	}
	call("", "spawn-status", nullptr, 401);
	call("logs", "spawn-status", nullptr, 403, "point=1");
	call("reader", "spawn-status", {{"action","disable"}}, 403);
	for (auto query : {"", "point=0", "point=1&instance=65536", "point=1&instance=-1", "point=1&instance=00",
	                   "point=2147483648", "point=1&point=2", "point=1&unknown=1", "point=%GG"})
		call("reader", "spawn-status", nullptr, 400, query);
	const json spawn = {{"point","1"},{"instance","0"},{"zone","ridge"},{"group","1"},{"version","0"},
	                    {"enabled",true},{"base",nullptr},{"override",nullptr}};
	call("writer", "spawn-status", {{"point","1"},{"instance","0"}}, 400);
	call("writer", "spawn-status", {{"before",spawn},{"action","repop"},{"reason","fixture"}}, 400);
	call("writer", "spawn-status", {{"before",spawn},{"action","enable"},{"reason","  "}}, 400);
	call("writer", "spawn-status", {{"before",spawn},{"action","reset"},{"reason",std::string(201, 'x')}}, 400);
	for (const auto* route : {"configuration", "webhooks"}) {
		call("", route, nullptr, 401);
		call("logs", route, nullptr, 403);
		call("triage-reader", route, nullptr, 403);
	}
	call("logs", "webhooks", json::object(), 403, "", "POST");
	call("webhook-admin-only", "webhooks", nullptr, 400, "", "POST");
	call("logs", "webhooks/7", json::object(), 403, "", "PUT");
	call("webhook-admin-only", "webhooks/7", nullptr, 400, "", "PUT");
	call("logs", "webhooks/7", json::object(), 403, "", "DELETE");
	call("webhook-admin-only", "webhooks/7", nullptr, 400, "", "DELETE");
	const json expected_webhook = {{"name", "fixture"}, {"fingerprint", ""}, {"deleted", false}};
	call("webhook-admin-only", "webhooks/7", {{"expected", expected_webhook}}, 503, "", "DELETE");
	call("webhook-admin-only", "webhooks/not-an-id", nullptr, 400, "", "PUT");
	const auto settings = json::parse(call("writer", "configuration", nullptr, 200).body);
	if (settings.size() != 15 || settings.at("worldAddressSet") != true || settings.at("localAddressSet") != false ||
	    settings.at("locked") != true || settings.at("maxClients") != -1 ||
	    settings.at("defaultStatus") != 10 || settings.at("autoUpdates") != true || settings.at("migrateAtBoot") != false ||
	    settings.at("crashWebhookConfigured") != !destination_root.empty() ||
	    settings.at("crashWebhookManagementEnabled") != !destination_root.empty() ||
	    settings.dump().find("fixture_private") != std::string::npos ||
	    (!destination_root.empty() && settings.dump().find(destination_root.string()) != std::string::npos) ||
	    settings.dump().find("abcdefghijklmnop") != std::string::npos)
		throw std::runtime_error("startup configuration projection or webhook secret redaction");
	call("logs", "configuration/crash-webhook", {{"url","https://discord.com/api/webhooks/1/abcdefghijklmnop"}}, 403, "", "PUT");
	call("writer", "configuration/crash-webhook", {{"url","invalid"}}, 400, "", "PUT");
	call("logs", "configuration/crash-webhook", nullptr, 403, "", "DELETE");
#ifndef _WIN32
	if (!destination_root.empty()) {
		if (::chmod(services.crash_alert_destination_file.c_str(), 0644) != 0)
			throw std::runtime_error("make crash webhook destination unsafe for status check");
		const auto unsafe_settings = json::parse(call("writer", "configuration", nullptr, 200).body);
		if (unsafe_settings.at("crashWebhookManagementEnabled") != false ||
		    unsafe_settings.at("crashWebhookConfigured") != false)
			throw std::runtime_error("configuration status did not refresh for unsafe destination permissions");
		if (::chmod(services.crash_alert_destination_file.c_str(), 0600) != 0)
			throw std::runtime_error("restore crash webhook destination permissions");
		const auto restored_settings = json::parse(call("writer", "configuration", nullptr, 200).body);
		if (restored_settings.at("crashWebhookManagementEnabled") != true ||
		    restored_settings.at("crashWebhookConfigured") != true)
			throw std::runtime_error("configuration status did not refresh after destination repair");
	}
#endif
	if (!destination_root.empty()) {
		if (ClearDiscordCrashWebhookDestination(services.crash_alert_destination_file) !=
		    DestinationWriteResult::Applied)
			throw std::runtime_error("clear private webhook test fixture");
		std::filesystem::remove_all(destination_root);
	}
	call("", "client-file-columns", nullptr, 401);
	call("reader", "client-file-columns", nullptr, 403);
	auto layout = json::parse(call("writer", "client-file-columns", nullptr, 200).body);
	if (layout.at("dbstring") != json::array({"id","type","value"}) || layout.at("spells").size() != 237 ||
	    layout.at("spells").front() != "id" || layout.dump().find('`') != std::string::npos)
		throw std::runtime_error("legacy client file column order");
	call("", "client-files", nullptr, 401);
	call("reader", "client-files", nullptr, 403, "type=skills");
	call("writer", "client-files", nullptr, 400, "type=other");
	call("", "item-models", nullptr, 401);
	call("logs", "item-models", nullptr, 403);
	call("", "item-icon-index", nullptr, 401);
	call("logs", "item-icon-index", nullptr, 403);
	call("", "item-icons", nullptr, 401);
	call("logs", "item-icons", nullptr, 403);
	call("", "zone-paths", nullptr, 401);
	call("logs", "zone-paths", nullptr, 403);
	call("", "zone-map", nullptr, 401);
	call("logs", "zone-map", nullptr, 403);
	call("", "chat", nullptr, 401);
	call("", "chat/owner-accounts", nullptr, 401);
	call("triage-reader", "chat/owner-accounts", nullptr, 403);
	call("chat-manager", "chat/owner-accounts", nullptr, 403);
	call("", "chat/validate", nullptr, 401);
	call("logs", "chat/validate", nullptr, 403);
	call("", "chat/spire-history", nullptr, 401);
	call("triage-reader", "chat/spire-history", nullptr, 403);
	call("", "chat/history", nullptr, 401);
	call("triage-reader", "chat/history", nullptr, 403);
	call("", "storage", nullptr, 401);
	for (const auto* path : {"currency-account", "currency-adjustments"}) {
		call("", path, nullptr, 401);
		for (const auto* token : {"triage-reader", "players-content", "logs-content"}) call(token, path, nullptr, 403);
	}
	call("", "currency-adjustments", json::object(), 401);
	call("currency-reader", "currency-adjustments", json::object(), 403);
	call("writer", "currency-adjustments", json::array(), 400);
	call("", "currency-balances", nullptr, 401, "currency=1");
	for (const auto* token : {"triage-reader", "players-content", "logs-content"})
		call(token, "currency-balances", nullptr, 403, "currency=1");
	call("", "currency-replacement", nullptr, 401, "currency=1&target=2");
	for (const auto* token : {"triage-reader", "players-content", "logs-content"})
		call(token, "currency-replacement", nullptr, 403, "currency=1&target=2");
	const json quest_value = {{"mode","player"},{"row",nullptr}};
	for (const auto* who : {"quest-metadata", "quest-no-edit", "quest-no-logs", "quest-no-players"})
		call(who, "quest-state/value", quest_value, 403);
	call("", "quest-state/value", quest_value, 401);
	call("writer", "quest-state/value", quest_value, 400);
	const json quest_update = {{"mode","runtime"},{"row",nullptr},{"before","x"},{"after","y"},
	                           {"reason","authorization test"}};
	call("quest-update", "quest-state/create", json::object(), 400);
	call("quest-no-publish", "quest-state/create", json::object(), 403);
	call("", "quest-state/create", json::object(), 401);
	call("quest-update", "quest-state/update", quest_update, 400);
	call("quest-no-publish", "quest-state/update", quest_update, 403);
	call("", "quest-state/update", quest_update, 401);
	call("quest-metadata", "quest-state/spire-history", nullptr, 403);
	call("", "quest-state/spire-history", nullptr, 401);
	call("quest-metadata", "quest-state/history", nullptr, 403);
	call("", "quest-state/history", nullptr, 401);
	call("", "quest-state", nullptr, 401);
	call("gm", "chat", nullptr, 403);
	call("gm", "storage", nullptr, 403);
	call("gm", "quest-state", nullptr, 403);
	call("logs", "chat", nullptr, 403);
	call("logs", "storage", nullptr, 403);
	call("logs", "quest-state", nullptr, 403);
	call("triage-reader", "quest-state", nullptr, 403);
	call("triage-reader", "chat", {{"mode","reserved"},{"before",nullptr},{"after",{{"name","Unused"}}},{"reason","test"}}, 403);
	call("", "crash-archive", nullptr, 401);
	call("", "crash-archive", {{"action","import"}}, 401);
	call("logs", "crash-archive", nullptr, 403);
	call("logs", "crash-archive", nullptr, 403, "offset=0");
	call("logs", "crash-archive", {{"action","import"}}, 403);
	call("crash-reader", "crash-archive", {{"action","import"}}, 403);
	call("crash-reader", "crash-archive", {{"action","resolve"}}, 403);
	call("crash-reader", "crash-archive", {{"action","reopen"}}, 403);
	call("crash-reader", "crash-archive", json::object(), 403);
	call("", "crashes", nullptr, 401);
	call("logs", "crashes", nullptr, 403);
	call("cluster", "crashes", nullptr, 403);
	call("logs", "crashes", nullptr, 403, "history=1");
	call("logs", "crashes", nullptr, 403, "report=1");
	call("crash-reader", "crashes", {{"action","resolve"}}, 403);
	call("gm", "support", nullptr, 403);
	call("logs", "support", nullptr, 403);
	call("triage-reader", "support", nullptr, 403, "staff=1");
	call("triage-reader", "support", {{"before",json::object()}}, 403);
	for (const auto* path : {"expansion-stats", "evolution-options", "next-string-id", "emote-groups", "emote-ids",
	                         "npc-search", "npc-loot", "npc-choices", "recipes", "recipe", "tasks", "task", "task-choices", "factions", "faction", "loot-tables", "loot-table", "loot-choices", "merchants", "merchant", "aura-directory", "bot-spell-lists", "npc-spell-lists", "npc-spell-users", "spawn-npcs", "spawn-groups"}) {
		call("", path, nullptr, 401);
		call("logs", path, nullptr, 403);
	}
	for (const auto* query : {"level=1&level=2", "q=%GG", "race%ZZ=1", "=bad",
	                          "zone=ridge&zone=ridge&version=0", "zone=ridge&version=-1&version=1"})
		call("reader", "npc-search", nullptr, 400, query);
	call("reader", "merchant", nullptr, 400, "id=1&id=2");
	call("reader", "merchants", nullptr, 400, "q=%GG");
	call("reader", "npc-choices", nullptr, 400, "field=merchant_id&field=loottable_id");
	call("reader", "npc-choices", nullptr, 400, "field=loottable_id&q=%GG");
	call("reader", "bot-spell-lists", nullptr, 400, "q=x&q=y");
	call("reader", "recipes", nullptr, 400, "skill=55&skill=57");
	call("reader", "recipe", nullptr, 400, "id=1&%69d=2");
	call("reader", "tasks", nullptr, 400, "q=a&q=b");
	call("reader", "task", nullptr, 400, "id=1&id=2");
	call("reader", "task-choices", nullptr, 400, "kind=npc&kind=item");
	call("reader", "factions", nullptr, 400, "kind=player&kind=npc");
	call("reader", "faction", nullptr, 400, "kind=player&id=%GG");
	call("reader", "loot-tables", nullptr, 400, "item=%GG");
	call("reader", "loot-choices", nullptr, 400, "kind=item&kind=drop");
	call("reader", "loot-table", nullptr, 400, "id=1&id=2");
	call("reader", "npc-loot", nullptr, 400, "id=1&id=2");
	call("reader", "npc-loot", nullptr, 400, "id=%GG");
	call("reader", "npc-spell-lists", nullptr, 400, "q=%GG");
	call("reader", "npc-spell-users", nullptr, 400, "id=1&id=2");
	call("reader", "spawn-npcs", nullptr, 400, "zones=%GG");
	call("reader", "spawn-groups", nullptr, 400, "npc=1&npc=2");
	call("reader", "player-events", nullptr, 403);
	call("writer", "player-events", nullptr, 400, "action=save");
	call("gm", "rules", json::object(), 403);
	call("", "rule-catalog", nullptr, 401);
	call("logs", "rule-catalog", nullptr, 403);
	call("", "rule-zones", nullptr, 401);
	call("logs", "rule-zones", nullptr, 403);
	call("rule-reader", "rule-zones", nullptr, 503);
	for (const auto* query : {"set=256", "set=-1", "set=1&set=2", "set=02", "q=abc%00def", "q=%GG",
		"offset=1000001", "offset=-1", "value=changed", "q=abc%0Adef"})
		call("rule-reader", "rule-catalog", nullptr, 400, query);
	call("rule-reader", "rule-catalog", nullptr, 400, "q=" + std::string(81, 'x'));
	json rule = {{"id",1},{"name","Character:MaxLevel"},{"before",nullptr},{"value","65"},{"reason","fixture"}};
	call("writer", "rules", rule, 503);
	rule["confirm"] = false;
	call("writer", "rules", rule, 400);
	rule.erase("confirm");
	rule["value"] = "65x";
	call("writer", "rules", rule, 400);
	rule["name"] = "World:MOTD";
	// Compiled string rules accept this value; the disconnected World is the
	// next boundary and must report unavailable rather than invalid input.
	call("writer", "rules", rule, 503);
	json data = {{"values", {{"Character:MaxLevel",65},{"World:MOTD","omit"}}}};
	api::DescribeRules(data);
	if (data.at("values").size() != 1 || data.at("types").at("Character:MaxLevel") != "int" ||
	    data.dump().find("World:MOTD") != std::string::npos) throw std::runtime_error("rule filtering");
	call("reader", "titles", nullptr, 403, "action=grants");
	call("reader", "titles", nullptr, 403, "action=characters");
	call("writer", "titles", nullptr, 400, "action=grant");
	call("writer", "flags", nullptr, 400, "action=delete");
	call("reader", "motd", nullptr, 403);
	call("reader", "reloads", nullptr, 403);
	call("reader", "reloads/status", nullptr, 403, "generation=42");
	auto offered = json::parse(call("gm", "reloads", nullptr, 200).body);
	if (offered.at("available") != false || offered.at("types").empty()) throw std::runtime_error("offline reload inventory");
	call("gm", "reloads/status", nullptr, 400);
	call("gm", "reloads/status", nullptr, 400, "generation=0");
	call("gm", "reloads/status", nullptr, 400, "generation=42x");
	call("gm", "reloads/status", nullptr, 503, "generation=42");
	for (const auto& t : offered.at("types")) {
		if (!OfferedReload(t.at("id"))) throw std::runtime_error("invalid reload type");
	}
	for (int id : {0, 1, int(ServerReload::PerlExportSettings), int(ServerReload::Max), -1})
		call("writer", "reloads", {{"id", id}, {"reason","fixture"}}, 400);
	call("writer", "reloads", {{"id", int(ServerReload::Titles)}, {"reason","fixture"}}, 503);
	call("writer", "flags", {{"action","reload"}, {"reason","fixture"}}, 503);
	return 0;
} catch (const std::exception& e) {
	std::cerr << "FAIL " << e.what() << '\n';
	return 1;
}
