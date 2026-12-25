#pragma once

// Reload generations on the zone side (docs/server/hot-patch-ops.md 9.2, slice D5-8). The rules are
// common/hs_reload_generation.{h,cpp}; this file gives them the zone's hooks. Per zone thread (thread_local).
//
//   Zone::Bootup                 OnBoot: the table's MAX, read before the zone loads its data
//   ServerOP_HsReloadGeneration  OnNumbered: a duplicate is dropped, a new one is queued as a stock reload or a content
//                                invalidation; a drop checks whether the table went back (Regressed): the zone rebases
//   WorldServer::ProcessReload   OnProcessed: the generations whose queued type this run covers (RunInvalidate: with
//                                hs::reload_gen::kContentInvalidate)
//   a zone state load            OnStateLoaded (zone_state.cpp LoadImpl): the zone's entities are as of the state's
//                                generation; a catch-up is due
//   world.hello                  OnWorldHello: a new world link; a catch-up is due (reloads sent while it was down)
//   WorldServer::Process         Tick: runs a due catch-up once the zone is loaded, not frozen and not a move's shadow
//                                (a target catches up at its commit, after the final state): the rows above the zone's
//                                generation from the runtime DB, queued as reloads (and content invalidations) that
//                                run in the next ticks

#include "common/server_reload_types.h"
#include "common/types.h"

#include "common/hs_content_invalidate.h"

#include <optional>
#include <string>
#include <vector>

namespace hs::reload_gen_z {

void OnBoot();
// The payload of ServerOP_HsReloadGeneration. True to queue: `invalidate` set for a content invalidation, else
// `out`. False for a duplicate or a bad payload.
bool OnNumbered(const void *data, size_t size, ServerReload::Request &out,
                std::optional<hs::content::invalidate::Invalidate> &invalidate);
std::vector<uint64> OnProcessed(int kind, bool succeeded = true);
void OnStateLoaded(const std::optional<uint64> &generation, const std::vector<uint64> &done);
void OnWorldHello();
void Tick();

// What the zone state carries (nullopt while the zone does not know its generation).
std::optional<uint64> StateGeneration();
std::vector<uint64>   StateDone();
std::string           Describe();

} // namespace hs::reload_gen_z
