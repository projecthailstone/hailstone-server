#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {

void RegisterClientFiles(http::Router& router, Services& services);
http::Response ClientFile(WorkerContext& ctx, const std::string& type, hs::audit::Entry entry);

} // namespace hs::control::api
