#pragma once

#include "hs-control/api/common.h"

namespace hs::control::api {

void RegisterStorage(http::Router& router, Services& services);
http::Response CurrencyReplacement(WorkerContext& ctx, const json& input);
http::Response ReadCurrencyBalances(WorkerContext& ctx, const json& input);
http::Response Storage(WorkerContext& ctx, const json& input);

} // namespace hs::control::api
