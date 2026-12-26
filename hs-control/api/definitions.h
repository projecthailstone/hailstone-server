#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

#include <cstdint>

namespace hs::control::api {
void RegisterPlayerEvents(http::Router& router, Services& services);
http::Response LogSettings(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response PlayerEvents(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
void RegisterRuleWrites(http::Router& router, Services& services);
http::Response RuleCatalog(WorkerContext& ctx, const json& input);
void DescribeRules(json& body);
http::Response SaveRule(WorkerContext& ctx, const json& body, const std::string& active, int active_id, hs::audit::Entry entry);
void RegisterDefinitions(http::Router& router, Services& services, const EQEmuConfig* config = nullptr);
http::Response SpawnStatus(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
// online_in_world: world holds the character of a grant or revoke in a zone (op players.online). The lease row is
// checked as well; with Hailstorm:LeaseMode 0 there are no leases and world's answer is the only one.
http::Response Titles(WorkerContext& ctx, const json& input, hs::audit::Entry entry, uint32_t holder_dead_s = 15,
	bool online_in_world = false);
http::Response Flags(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response Motd(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
}
