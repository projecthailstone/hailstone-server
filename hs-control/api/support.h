#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {

void RegisterSupport(http::Router& router, Services& services);
http::Response Support(WorkerContext& ctx, const json& input, hs::audit::Entry entry);

} // namespace hs::control::api
