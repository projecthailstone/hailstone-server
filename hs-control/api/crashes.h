#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

#include <string_view>

namespace hs::control::api {

void RegisterCrashes(http::Router& router, Services& services);
http::Response CrashArchive(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response Crashes(WorkerContext& ctx, const json& input, hs::audit::Entry entry,
	std::string_view server_dir = {});

} // namespace hs::control::api
