#pragma once

#include "hs-control/api/common.h"

namespace hs::control::api {

void RegisterZoneMap(http::Router& router, Services& services);
http::Response ZonePaths(WorkerContext& ctx, const std::string& selection, const std::string& after = {});
http::Response ZoneMap(WorkerContext& ctx, const json& input);

} // namespace hs::control::api
