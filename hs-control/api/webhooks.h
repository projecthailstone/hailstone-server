#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

#include <cstdint>

namespace hs::control::api {

void RegisterWebhooks(http::Router& router, Services& services);
http::Response Webhooks(WorkerContext& ctx);
http::Response CreateWebhook(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response UpdateWebhook(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry);
http::Response DeleteWebhook(WorkerContext& ctx, uint32_t id, const json& input, hs::audit::Entry entry);

} // namespace hs::control::api
