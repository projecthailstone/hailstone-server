#pragma once

#include "hs-control/api/common.h"

namespace hs::control::api {

void RegisterItemIcons(http::Router& router, Services& services);
http::Response ItemIcons(WorkerContext& ctx, const json& input);

} // namespace hs::control::api
