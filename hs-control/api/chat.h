#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {

http::Response ChatOwnerAccounts(WorkerContext& ctx, const json& input);
http::Response ChatValidate(WorkerContext& ctx, const json& input);
http::Response ChatHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before);
http::Response SpireChatHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before);
void RegisterChat(http::Router& router, Services& services);
http::Response Chat(WorkerContext& ctx, const json& input, hs::audit::Entry entry);

} // namespace hs::control::api
