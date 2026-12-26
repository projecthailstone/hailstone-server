// Player support repairs from HS Control. A write to data a zone keeps in memory goes through
// offline_character.h; every write needs a reason, one transaction and an audit row.
#pragma once

#include "hs-control/api/common.h"
#include "hs-control/api/offline_character.h"

namespace hs::control::api {

void RegisterRepairCharacter(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairDelivery(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairItems(http::Router& router, Services& services, const EQEmuConfig* config);
void RegisterRepairPetitions(http::Router& router, Services& services, const EQEmuConfig* config);

} // namespace hs::control::api
