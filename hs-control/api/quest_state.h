#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {

void RegisterQuestState(http::Router& router, Services& services);
http::Response QuestState(WorkerContext& ctx, const json& input);

http::Response SpireBucketHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before);
http::Response BucketHistory(WorkerContext& ctx, const std::string& mode, const std::string& id, const std::string& before);
http::Response CreateBucket(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response UpdateBucket(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
http::Response QuestValue(WorkerContext& ctx, const json& input, hs::audit::Entry entry, bool includeUsage = false);

} // namespace hs::control::api
