#pragma once

#include "hs-control/api/common.h"
#include "common/hs_audit.h"

namespace hs::control::api {
// Usage, reviewed reference rewrites, and unreferenced rename/delete.
http::Response FlagReferences(WorkerContext& ctx, const json& input, hs::audit::Entry entry);
}
