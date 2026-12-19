# Server glossary

| Term | Meaning |
| --- | --- |
| World | Coordinates character selection, connected players and zone routing. |
| Zone host | One process running multiple zones. A zone instance has its own simulation state. |
| Lease | Time-limited ownership that a service must renew. |
| Epoch | Ownership generation used to reject work from a previous owner. |
| Fencing | Preventing an old owner from continuing to act after losing authority. |
| Snapshot and delta | A captured state and the changes since a known base. |
| Resume | A compatible client reattaches to a session and receives the state it needs to continue. |
| Change set | Proposed edits collected for review before publication. |
| Content feed | Versioned updates delivered to compatible clients. |
| Hailstorm | Earlier project name retained in configuration, rules and build settings. |
| Spire | Separate administration software available during the management transition. |
