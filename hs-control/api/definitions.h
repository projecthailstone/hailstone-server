#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {
void RegisterPlayerEvents(http::Router& router, Services& services);
http::Response LogSettings(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response PlayerEvents(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
void RegisterRuleWrites(http::Router& router, Services& services);
http::Response RuleCatalog(WorkerContext& ctx, const json& input);
void DescribeRules(json& body);
http::Response SaveRule(WorkerContext& ctx, const json& body, const std::string& active, int active_id, hs::audit::Entry entry);
void RegisterDefinitions(http::Router& router, Services& services);
http::Response SpawnStatus(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response Titles(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response Flags(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response Motd(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
}
