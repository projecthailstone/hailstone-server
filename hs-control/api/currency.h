#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {

void RegisterCurrency(http::Router& router, Services& services);
http::Response CurrencyAccount(WorkerContext& ctx, const json& input);
http::Response CurrencyHistory(WorkerContext& ctx, const json& input);
http::Response QueueCurrency(WorkerContext& ctx, const json& input, hs::audit::Entry entry);

} // namespace hs::control::api
