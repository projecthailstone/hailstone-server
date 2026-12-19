# Source map

Follow one request from the point it enters a process to the point that owns the decision. Start with these paths from the repository root.

| Area | Source entry points | Reference |
| --- | --- | --- |
| Login and character selection | `loginserver/client.cpp`, `world/client.cpp`, `common/hailstone_protocol.h` | [Client extensions](../server/hailstone-native.md) |
| World ownership and routing | `world/`, `common/hs_lease.cpp`, `common/hs_zone_routing.cpp` | [World leadership](../server/world-ha.md) |
| Zone lifecycle | `zone/zone_host.cpp`, `zone/zone_host_cluster.cpp`, `common/hs_zone_owner.cpp` | [Zone hosts](../server/zone-hosts.md) |
| Handover and reconnect | `zone/zone_state.cpp`, `common/hs_zone_copy.cpp`, `zone/hailstone_resume_attach.cpp` | [Snapshots](../server/zone-state.md) and [resume](../server/client-resume.md) |
| Quests | `zone/questmgr.cpp`, `zone/lua_quest_api.cpp`, `common/quest_data_compile.cpp` | [Lua](../server/quests.md) and [quest data](../server/quest-data.md) |
| Storage and publication | `common/database/db_roles.cpp`, `common/content_publish.cpp`, `common/content_feed.cpp` | [Roles](../server/databases.md) and [feed](../server/content-feed.md) |
| Management | `hs-control/auth/`, `hs-control/web/src/`, `hsctl/` | [API and dashboard](../server/management.md) |
| Supervision and releases | `hs-node/`, `hs-control/deploy_plan.cpp`, `utils/release/` | [Deployment](../server/hot-patch-ops.md) |

Search [tests](../../tests) for the owning type and check registration in `tests/main.cpp`. The [utilities](../../utils) include both isolated tests and scripts that operate on a running installation.
