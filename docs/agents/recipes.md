# Common changes

## Diagnose a lost reconnect

Match the zone, instance and ownership epoch across world and zone events. Follow the offer, handshake and attach in `zone/hailstone_resume_*.cpp`. Compare a retry with the final player outcome. Multiple refused attempts can belong to one session. Add a case in the matching `tests/hailstone_resume_*_test.h` file and check [resume behavior](../server/client-resume.md).

## Change a quest reward

Trace the Lua call through the quest manager to the inventory or currency write. Use the [quest runner](../server/quest-tests.md) to compare dialogue, consumed items and returned items. Verify persistence and a repeated hand-in on disposable data when the change affects storage.

## Extend management

Trace the dashboard request from `hs-control/web/src/lib/api-types.ts` to the controller handler and permission check. Add allowed, denied and stale-target cases. Verify the audit outcome and refresh behavior after the action. Update the [management guide](../server/management.md).

## Change a content row format

Check the [registry](../server/content-registry.md), schema migration, serialization, feed and cache invalidation together. Run the layout and migration checks in [BUILD.md](../../BUILD.md). Exercise upgrade and rollback on disposable data before claiming compatibility.
