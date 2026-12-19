# Contracts to preserve

| Boundary | Review question | Evidence to seek |
| --- | --- | --- |
| Client and server | What happens when a capability is absent? | A stock RoF2 path and a negotiated extension path. Check opcode mappings and packet lengths. |
| World and zone | Can an old owner still route a player or commit a save? | A stale epoch is refused and the new owner can proceed. Include a reconnect between those steps. |
| Zone and worker | Who owns each object during shutdown? | No borrowed zone pointers outlive the tick. Check concurrent zones and worker teardown. |
| Trade or loot and storage | Can an interruption duplicate or lose value? | Compare both inventories and balances before and after a retry and relog. Inspect persisted rows. |
| Draft and published content | Can a stale edit overwrite a newer row? | Check the original row hash, independent approval, publish version and rollback. |
| Dashboard and API | Can a caller bypass a hidden control? | Send a denied request directly and check the resulting state and audit event. |

Consult the [database roles](../server/databases.md), [zone state model](../server/zone-state.md) and [management guide](../server/management.md) for the affected subsystem. Document assumptions whenever the intended invariant differs from the current implementation.
