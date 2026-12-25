#pragma once

#include "hs-control/api/api.h"

namespace hs::control::api {

void RegisterConfiguration(http::Router& router, Services& services, const EQEmuConfig* config);

} // namespace hs::control::api
