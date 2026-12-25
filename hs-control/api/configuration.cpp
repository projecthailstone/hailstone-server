#include "hs-control/api/configuration.h"
#include "hs-control/api/common.h"
#include "hs-control/crash_webhook_destination.h"
#include "common/eqemu_config.h"
#include "common/hs_audit.h"

#include <mutex>

namespace hs::control::api {
namespace {

using http::Response;

Response Unavailable()
{
	return Response::Error(503, "unavailable", "The request did not complete cleanly. The destination may have changed; check its status.");
}

Response NotChanged()
{
	return Response::Error(503, "unavailable", "Crash alert configuration is unavailable; the destination was not changed.");
}

json AuditDestination(const std::optional<std::string>& fingerprint)
{
	if (!fingerprint) return {{"configured", nullptr}, {"fingerprint", nullptr}};
	return {{"configured", !fingerprint->empty()},
	        {"fingerprint", fingerprint->empty() ? json(nullptr) : json(*fingerprint)}};
}

Response ChangeCrashWebhook(WorkerContext& ctx, const std::string& path, const std::string& url,
	                         bool clear, hs::audit::Entry entry)
{
	static std::mutex change_mutex;
	std::unique_lock lock(change_mutex, std::try_to_lock);
	if (!lock.owns_lock()) return Response::Error(409, "busy", "Another crash alert destination update is in progress.");
	if (path.empty()) return Response::Error(503, "disabled", "Crash alert destination management is disabled.");
#ifdef _WIN32
	(void) ctx; (void) url; (void) clear; (void) entry;
	return Response::Error(503, "disabled", "Crash alert destination management is unsupported on Windows.");
#else
	if (!ctx.connected || !ctx.store) return NotChanged();
	const bool path_usable = IsDiscordCrashWebhookDestinationPathUsable(path);
	if (!path_usable) {
		entry.before = Dump(AuditDestination(std::nullopt));
		entry.after = entry.before;
		entry.result = "failed";
		entry.message = "Destination path is unavailable or unsafe; no change was attempted.";
		if (!ctx.store->WriteAudit(entry)) return NotChanged();
		return Response::Error(503, "unchanged", "Crash alert destination path is unavailable or unsafe; it was not changed.");
	}
	const auto before = DiscordCrashWebhookDestinationFingerprint(path);
	entry.before = Dump(AuditDestination(before));
	const auto desired = clear ? std::string{} : DiscordCrashWebhookUrlFingerprint(url);
	if (!clear && desired.empty()) return Response::Error(400, "invalid", "Enter a valid Discord crash webhook URL.");
	const std::optional<std::string> planned_after = desired.empty() ? std::optional<std::string>(std::string{})
	                                                               : std::optional<std::string>(desired);
	entry.after = Dump(AuditDestination(planned_after));
	entry.result = "requested";
	if (!ctx.store->WriteAudit(entry)) return NotChanged();

	const auto result = clear ? ClearDiscordCrashWebhookDestination(path)
	                          : SetDiscordCrashWebhookDestination(path, url);
	const auto after = DiscordCrashWebhookDestinationFingerprint(path);
	entry.after = Dump(AuditDestination(after));
	const bool matches_requested = after && planned_after && *after == *planned_after;
	entry.result = result == DestinationWriteResult::Unchanged ? "failed"
	             : result == DestinationWriteResult::Applied && matches_requested ? "ok" : "unknown";
	entry.message = result == DestinationWriteResult::Applied && matches_requested ? ""
	             : result == DestinationWriteResult::Unchanged ? "Destination was not changed."
	             : "Destination update durability or final state is uncertain; verify the destination before retrying.";
	if (!ctx.store->WriteAudit(entry)) return Unavailable();
	if (result == DestinationWriteResult::Unchanged)
		return Response::Error(503, "unchanged", "Crash alert destination was not changed.");
	if (result == DestinationWriteResult::Uncertain || !matches_requested) return Unavailable();
	return Ok({{"message", clear ? "Crash alert destination cleared." : "Crash alert destination saved."}});
#endif
}

hs::audit::Entry CallerAudit(const http::Request& request, const std::string& action)
{
	hs::audit::Entry entry;
	entry.source = request.caller->AuditSource();
	entry.admin_id = request.caller->admin_id;
	entry.admin_name = request.caller->name;
	entry.role = auth::RoleName(request.caller->role);
	entry.request_id = request.request_id;
	entry.action = action;
	entry.target_type = "crash_alert_webhook";
	entry.target_key = "destination";
	return entry;
}

} // namespace

void RegisterConfiguration(http::Router& router, Services& services, const EQEmuConfig* config)
{
	// Copy only startup settings used by the dashboard. Never serialize the
	// configuration tree, which also contains credentials and private addresses.
	json values;
	if (config) {
		const auto configured = [](const std::string& address) {
			return address.find_first_not_of(" \t\r\n") != std::string::npos;
		};
		values = {
			{"worldAddressSet", configured(config->WorldAddress)}, {"localAddressSet", configured(config->LocalAddress)},
			{"locked", config->Locked}, {"maxClients", config->MaxClients},
			{"telnet", config->TelnetEnabled}, {"worldHttp", config->WorldHTTPEnabled},
			{"zoneLow", config->ZonePortLow}, {"zoneHigh", config->ZonePortHigh},
			{"defaultStatus", config->DefaultStatus}, {"autoUpdates", config->auto_database_updates},
			{"migrateAtBoot", config->MigrateAtBoot()}, {"migrationBatch", config->DeployMigrationBatchRows},
			{"reloadHistory", config->ReloadHistory}
		};
	}
	const auto path = services.crash_alert_destination_file;
	if (!path.empty()) CleanupDiscordCrashWebhookTemporaryFiles(path);
	const auto access = auth::kAdminsManage | auth::kLogsRead;
	router.AddSession("GET", "configuration", access,
		[&services, values, path](http::Request&, http::Reply reply) {
			if (values.is_null()) return reply(Response::Error(503, "unavailable", "No startup configuration available."));
			services.workers.Then<json>(services.loop,
				[values, path](WorkerContext&) {
					const bool management_enabled = !path.empty() && IsDiscordCrashWebhookDestinationPathUsable(path);
					const auto fingerprint = management_enabled ? DiscordCrashWebhookDestinationFingerprint(path) : std::nullopt;
					json result = values;
					result["crashWebhookManagementEnabled"] = management_enabled;
					result["crashWebhookConfigured"] = fingerprint && !fingerprint->empty();
					return result;
				},
				[reply = std::move(reply)](json result) mutable { reply(Ok(std::move(result))); });
		});
	router.AddSession("PUT", "configuration/crash-webhook", access,
		[&services, path](http::Request& request, http::Reply reply) {
			auto body = BodyObject(request, reply);
			if (!body) return;
			const auto url = StringField(*body, "url");
			if (body->size() != 1 || !url || !IsValidDiscordCrashWebhookUrl(*url))
				return reply(Response::Error(400, "invalid", "Enter a valid Discord crash webhook URL."));
			auto entry = CallerAudit(request, "configuration.crash_webhook.set");
			services.workers.Then<Response>(services.loop,
			[path, url = *url, entry = std::move(entry)](WorkerContext& ctx) mutable {
					return ChangeCrashWebhook(ctx, path, url, false, std::move(entry));
				}, reply);
		});
	router.AddSession("DELETE", "configuration/crash-webhook", access,
		[&services, path](http::Request& request, http::Reply reply) {
			auto entry = CallerAudit(request, "configuration.crash_webhook.clear");
			services.workers.Then<Response>(services.loop,
			[path, entry = std::move(entry)](WorkerContext& ctx) mutable {
					return ChangeCrashWebhook(ctx, path, {}, true, std::move(entry));
				}, reply);
		});
}

} // namespace hs::control::api
