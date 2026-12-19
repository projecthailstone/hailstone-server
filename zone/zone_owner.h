#pragma once

// The zone's ownership of its zone: epoch, lease and self-stop (docs/server/zone-state.md 9.2; slice S5-13).
//
// The rules and the statements are common/hs_zone_owner.{h,cpp}; this file gives them the zone's hooks. Per zone
// thread (class Z, thread_local): the zone's key, its epoch and its entry in the process's renewer. Process-wide: the
// renewer (one thread and one DB connection for every zone of the process), made by the first zone that takes its
// zone and never destroyed (as the lease worker).
//
// The zone's life:
//   Zone::Bootup     TakeAtBoot (before the uid era is set: the take gives the era), SendClaim before world's SetZone
//                    (world registers the zone at its real epoch, S5-14), Booted at the end
//   each tick        Process, on a running tick: true when the zone must stop now (lost its epoch, or its lease
//                    expired, at Hailstorm:UnitMode 2 or more); below 2 it logs "would stop" and the zone runs on
//   the unit fence   CheckZone (ZoneFence's zone participant check)
//   Zone::Shutdown   Release (after the last saves)
// A frozen zone (H5-4b's pause or hold) never stops itself here: a paused zone's deadline reads the owner (the
// OwnerCheck this sets on its runner) and turns a moved epoch into a hold.

#include "common/hs_db_unit.h"
#include "common/types.h"

#include <string>

namespace ZoneOwner {

// Takes the zone (hs::zone_owner::Take) on the zone's connection, outside any unit. The zone's new uid era in
// uid_era (0: none taken). False when the zone must not boot: the take failed with Hailstorm:UnitMode 2 or more (a
// zone that cannot take its epoch never runs unclaimed). Below 2 a failed take is logged and the zone boots without
// an epoch (unfenced, registered with world unclaimed, as before S5-13).
bool TakeAtBoot(uint32 zone_id, uint32 instance_id, uint32 &uid_era);
// The boot ended: the lease is renewed from now on only while the zone's ticks end.
void Booted();
// zone.owner with this zone's epoch to world (before SetZone). Nothing without an epoch.
void SendClaim();
// A shadow zone's boot (S5-17): no take; the runner's owner check never reads an owner, so its pause holds on.
void BootAsShadow();
// A planned move's step 5 (zone-state.md 7.2, S5-17), on the target's zone thread: epoch expected -> expected + 1
// only WHERE epoch = expected (hs::zone_owner::TakeExact), then the zone holds it as a boot's take does (the renewer,
// the runner's epoch and owner check). False with `why` when the epoch moved or the DB failed: the move aborts.
bool TakeForMove(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, uint64 &epoch, uint32 &uid_era,
	std::string &why);
// A crash takeover (zone-state.md 9.2, slice S5-20), on the backup's zone thread: epoch expected -> expected + 1 only
// WHERE epoch = expected (and, with require_expired, only once the old owner's lease has passed), then the zone holds
// it as a boot's take does. False with `why` when the epoch moved, the old owner's lease is live, or the DB failed.
bool TakeForTakeover(uint32 zone_id, uint32 instance_id, uint64 expected_epoch, bool require_expired, uint64 &epoch,
	uint32 &uid_era, std::string &why);
// A planned move's source (S5-17), from step 0 until the move ends: a pause's deadline does not only read the owner,
// it fences (hs::zone_owner::Fence): the zone takes epoch + 1 itself only WHERE the row is still its own, and resumes
// at that epoch (claimed to world); when the target took the zone first the fence fails and the zone holds. So the
// source never resumes while the target may still commit. Cleared by a successful fence, a hold, or the move's end.
void FenceOnResume(bool on);
bool FencingOnResume();
// Each running tick (zone thread). True: stop the zone now (StopKind abandon); the reason is logged.
bool Process();
// Zone::Shutdown, after the last saves: the lease ends (the epoch stays) and the renewer forgets the zone.
void Release();

// The zone's epoch (0: none).
uint64 Epoch();
// The fence's zone participant check (zone-state.md 9.2): another zone, or no epoch held, passes.
bool CheckZone(hs::db::FenceConnection &conn, uint32 zone_id, uint32 instance_id, std::string &why);
// The entity uid counter wrapped into `era` (zone-state.md 4 rule 1): the row's era follows at the next renewal.
void NewEra(uint32 era);
// A test's fault (#zonestate owner hold, ZoneState:AllowFaultCommands): no renewal for `seconds`, so the lease
// expires as if the DB did not answer. False without an epoch.
bool HoldRenewals(uint32 seconds);
// One line for #zonestate owner: the epoch, the host, the lease's verdict and age.
std::string Describe();

} // namespace ZoneOwner
