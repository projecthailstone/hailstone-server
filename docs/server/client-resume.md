# Client resume: seamless moves on the wire

Phase two step 5, area C: the client and protocol side of "Zone hosts, seamless moves and failover" (phase two
plan, step 5, "Client changes (hailstone-client)"). Slice ids are prefixed `C5-`.

The plan asks for three things on the client side:

1. At zone-in the server gives the client a resume token and the backup's address.
2. After about 2 s of silence, or when told to move, the client reconnects to the new host without unloading the
   zone. The new host resends spawns and the client merges them. The UDP session lives in the old host, so a
   floating IP is not enough.
3. The same resend-and-merge is used when a player returns from AFK.

This document designs the wire format (two Hailstone opcodes and one capability bit), the token, the reconnect
handshake on the new host, the resend-and-merge ("resync"), what the player sees, and how stock EQEmu servers and
stock clients stay unaffected. It also covers a fourth use that comes for free and can ship before zone hosts
exist: **reconnecting to the same zone after a dropped link** (Wi-Fi change, NAT rebinding, a short outage), which
today ends in a link death.

**Every client change in this document needs the owner's approval before it is made.** They are numbered CR1 to
CR6 and marked **[client, needs approval]** wherever they appear. None of them changes anything the client does
against a stock EQEmu server (section 14), and every client slice is checked on the stock test server (section 18).

**Status:** C5-1 built (branch `phase2/s5-c5-1`): `common/hailstone_resume.h` (the wire structs),
`common/hailstone/resume.{h,cpp}` (encoders, decoders, the session id, `resume.key`, token sign and verify), bit 3
behind `World:HailstoneResume`, opcodes 0x1443/0x1445, the C5-1 rules, `hailstone_session` and `hailstone_local` in
`ServerZoneIncomingClient_Struct`, the seven step 5 permissions, `POST resume/rotate` and `hsctl resume rotate`; unit
`tests/hailstone_resume_test.h` with the shared fixtures `tests/fixtures/hailstone_resume.txt`; live scripts in
`utils/hailstone_resume/smoke/`. Deviations: see section 18, C5-1 notes. **C5-2 built** (branch `phase2/s5-c5-2`): `common/hailstone/resync.{h,cpp}`
(scope per reason, precondition, request limit, record order, the bracket), `Client::SendResync` / `AskResync` and the
request handler in `zone/hailstone_resync.cpp`, `#resync`, the idle exit for bit-3 clients; unit
`tests/hailstone_resync_test.h`, zone test `zone tests:client-resync`, live `utils/hailstone_resume/smoke/resync.sh`.
See section 18, C5-2 notes. **C5-3 built** (branch `phase2/s5-c5-3`): `common/hailstone/resume_offer.{h,cpp}` (the
offer's numbers from the rules, the owner target, building and signing an offer, the refresh schedule and the
generation), `zone/hailstone_resume_offer.{h,cpp}` (the offer after `CompleteConnect`, the refresh from
`Client::Process`, `ReofferAll` for a backup change, `#resync offer [all]`), rule `Network:ZoneKeepaliveMS` as a
per-stream keepalive (`EQStreamInterface::SetKeepaliveDelay`); unit `tests/hailstone_resume_offer_test.h`, zone test
`zone tests:client-resume-offer`, live `utils/hailstone_resume/smoke/offers.sh`. See section 18, C5-3 notes.
**C5-7 built** (branch `phase2/s5-c5-7`): the ask reasons named in the log and all
answered, the client's trigger thresholds as shared numbers (`HAILSTONE_RESUME_ASK_MINIMIZED_MS`, `_STALL_MS`,
`hs::resume::ResyncAskFor`), an ask of reason 1 or 2 ending auto-idle, the idle filter lifted for the bracket of a
resync sent to a client that stays idle, and `HsResync::AfkReturn`, the hook for the
performance work's AFK filter; live `utils/hailstone_resume/smoke/afk_stall.sh`. See section 18, C5-7 notes. **C5-4a built** (branch
`phase2/s5-c5-4a`): `RoF2::RegisterResume` (`RoF2_resume`, zone only, `RegisterResumePatches`) and world's close-by-name
guard, `common/hailstone/resume_hello.{h,cpp}` (`HelloGate`: the checks of 5.4 in order, the generation floor),
`zone/hailstone_resume_hello.{h,cpp}` (`HsResumeAcceptor`, the main loop's branch: no `Client` is made); unit
`tests/hailstone_resume_hello_test.h`, live `utils/hailstone_resume/smoke/hello.sh`. See section 18, C5-4a notes.
**C5-4b built** (branch `phase2/s5-c5-4b`): `common/hailstone/resume_attach.{h,cpp}` (`DecideHold`, `HoldWindowMs`,
`PlanAttach`, `player.resume`'s kinds), `zone/hailstone_resume_attach.cpp` (`Client::HoldLinkDeadForResume`,
`ProcessResumeHold`, `AttachResume`), the acceptor's attach (`HsResumeAcceptor::Answer`), the event-bus hook
`player.resume`, `#resync hold`; unit `tests/hailstone_resume_attach_test.h`, zone test `zone tests:client-resume-attach`,
live `utils/hailstone_resume/smoke/reconnect.sh`. See section 18, C5-4b notes. **C5-8 built** (branch
`phase2/s5-c5-8`): `common/hailstone/resume_metrics.{h,cpp}` (the counters, a fixed-bound latency histogram, their
JSON, a zone's report, `GET cluster/resume`'s answer), `zone/hailstone_resume_metrics.{h,cpp}` (one set per zone
thread) and its call sites, the zone's report to world (HsCluster op `resume.metrics`), world's answer to hs-control
(HsControl op `resume.metrics`), `GET cluster/resume` (cluster.read), `hsctl cluster resume` and a Resume table on the
GUI's Status page; unit `tests/hailstone_resume_metrics_test.h`, live `utils/hailstone_resume/smoke/metrics.sh`. See
section 18, C5-8 notes. **C5-5 built** (branch `phase2/s5-c5-5`; it carries zone-state's former S5-18):
`common/hailstone/resume_move.{h,cpp}` (the session blob format 2 with the move slot, which way a player leaves,
`move`, the queued input, session chunks, the fence, the arrival gate, case B's plan), `zone/hailstone_resume_move.cpp`
(the Client's part: `move`, the old stream read up to the fence, the placeholder built through the stock zone-in), the
move's zone side in `zone/zone_move.cpp`, the state link's frame kind 6 (`zone/zone_move_host.cpp`), held hellos and
the case B attach (`zone/hailstone_resume_hello.cpp`, `AttachResume`), `ServerOP_HailstoneResumed`; unit
`tests/hailstone_resume_move_test.h` (and `UndoTest`, `AnsweredTest`, `ZoneMoveTest` additions), live
`utils/hailstone_resume/smoke/move.sh`. See section 18, C5-5 notes. C5-4c is the client's (CR3); C5-6 is not built.

What this design needs from the sibling step 5 designs (zone hosts, zone state save/load, world and control) is
listed in section 16. Numbers marked "assigned in the step 5 shared-numbers file" may move when the designs are
merged, as step4-plan.md did for step 4.

## 1. What the code does today

Everything below was read in the step 5 worktree (server, branch `phase2/step5-zone-hosts`) and the client branch
`content-feed`.

### 1.1 Client

| Fact | Where |
|---|---|
| One SOE ("daybreak") UDP session per server. Its identity is a random connect code chosen at `connect()`; the encode key, CRC length and encode passes come from the server's SessionResponse; both reliable streams count their own sequence numbers | `src/net/session.cpp:87`, `src/net/session_codec.h:48-57`, `:141-173` |
| No-data timeout 180 s for world and zone, keepalive after 15 s of not sending, SessionRequest resent every 1000 ms, connect timeout 10 s | `src/net/session.h:35-47`, `src/net/session.cpp:271-273` |
| A server KeepAlive (00 06) refreshes the last-receive time | `src/net/session.cpp:691-694` |
| `OP_OutOfSession` (the server does not know this session) ends the session at once; EQEmu sends it with a zero code, so it cannot be matched to ours | `src/net/session.cpp:696-705` |
| While in a zone there is **no world connection**: world drops the link after `OP_ZoneServerInfo` / `OP_WorldComplete` and only the zone session (and the chat server) remain | `src/net/game_connection.cpp:537-546`, `:1280-1282` |
| A dropped zone session in game is a link death: `fail("lost the connection to the zone server")`, then the camp path | `src/net/game_connection.cpp:660-681` |
| A zone change resets the client's zone state in the `OP_ZoneServerInfo` handler: `world_.spawns.clear()`, target, doors, objects, auras, casting, loot, trade, windows. 109 lines in that handler match `reset\|clear()\|= {}\|= 0;\|= false;` (`awk 'NR>=1240 && NR<=1418' \| grep -c -E ...`) | `src/net/game_connection.cpp:1248-1418` |
| The zone load (the loading screen) is driven by `zone_to_load_`, set when `OP_NewZone` arrives | `src/net/game_connection.cpp:2777-2790`, `src/app/zone_entry.h:14-17`, `src/app/client_app_login.cpp:1193`, `:1327` |
| A spawn record (`OP_ZoneEntry` / `OP_NewSpawn`) always replaces the spawn: a new `incarnation`, `actor_made = false` (the actor is rebuilt), and the per-spawn side state (casting, target buffs, group vitals, leadership) is dropped | `src/net/game_connection.cpp:2669-2675`, `:1802-1835` |
| `remove_zone_spawn` clears about 17 per-spawn side tables (trade partner, target, pets, find lists, splines) | `src/net/game_connection.cpp:2254-2283` |
| Doors are upserted by id; ground objects replaced by drop id; the bulk inventory packet replaces the whole inventory | `src/net/game_connection_doors.cpp:385-397`, `:416-431`; `src/net/game_connection_items.cpp:187-217` |
| Hailstone opcodes on the zone stream are acted on only when world's handshake granted the matching bit | `src/net/game_connection.cpp:2465`, `:2520` |
| Capability bits 0-2 are used; the client sets `kClientCaps` in its hello | `src/net/handshake_packets.h:34-43` |
| The client keeps a local AFK keepalive (60 s) against the zone's auto AFK | `src/game/social.h:329-338`, `src/net/game_connection_social.cpp:1377-1393` |
| Test hooks exist: `droplink` makes the links go silent | `src/app/input_script.h:22`, `src/net/session.h:142-147` |

### 1.2 Server

| Fact | Where |
|---|---|
| A zone process listens on one UDP port (`Config->ZonePort`) and makes a `Client` for every new stream the identifier recognises | `zone/main.cpp:538`, `:563-570` |
| The stream identifier recognises a zone stream only if its **first** application packet is `OP_ZoneEntry` of exactly `sizeof(ClientZoneEntry_Struct)` bytes. Any other first packet fails | `common/patches/rof2.cpp:109-113`, `common/net/eqstream.cpp:212-231` |
| Zone authentication (`Zone::GetAuth`) matches the pending entry **by character name only**: the IP it is passed and the `lskey` are not compared | `zone/zone.cpp:1516-1547`, called at `zone/client_packet.cpp:1390` |
| A second zone entry under a playing character's name disconnects the first ("antighost") | `zone/client_packet.cpp:1399-1414` |
| `Handle_Connect_OP_ZoneEntry` spans lines 1374-2002; 36 of its lines call the database (`grep -c -E "database\.\|Repository::\|QueryDatabase"`). `CompleteConnect` spans 653-1188 and fires `EVENT_ENTER_ZONE` and `EVENT_CONNECT` | `zone/client_packet.cpp:1374-2002`, `:653-1188`, `:939-945`, `:969` |
| Zone-in content: doors, objects, zone points (`OP_ReqClientSpawn`); the own spawn, all spawns and corpses, time, inventory, weather (`OP_ZoneEntry`) | `zone/client_packet.cpp:1219-1254`, `:1878-1990` |
| Server stream defaults: keepalive after 9 s of not sending, a connection with nothing received for 60 s is dropped, `OP_OutOfSession` for unknown sessions | `common/net/reliable_stream_connection.h:279-286`, `common/net/reliable_stream_connection.cpp:164-167`, `:181-186`, `:272`, `:299` |
| A dropped client stays link dead for `Zone:ClientLinkdeadMS` (90 s), then is saved and removed | `common/ruletypes.h:390`, `zone/client_process.cpp:173`, `:603-609` |
| Stock idle handling: while idle, `OP_ClientUpdate` is not sent (`Character:AutoIdleFilterPackets`); leaving idle resends positions only (`SyncWorldPositionsToClient`), never spawns or despawns | `zone/client.cpp:1185`, `zone/client_packet.cpp:20039-20046`, `:20130-20136`, `:20140-20190` |
| World reads the client's Hailstone hello and answers with the handshake; it passes protocol, caps, content version and "zoning" to the zone in `ServerZoneIncomingClient_Struct` | `world/client.cpp:2380-2445`, `world/zoneserver.cpp:1913-1936`, `common/servertalk.h:490-506` |
| World picks a local or public zone address per client | `world/client.cpp:1622-1650` |
| Capability bits 0-2 are used, 3-31 free | `common/hailstone_protocol.h:42-48` |
| Opcodes 0x1430-0x1442 are Hailstone's; **0x1444 is stock `OP_GuildRemove`** | `utils/patches/patch_RoF2.conf:136`, `:1077-1127`; client `src/net/opcodes_rof2.inc:102` |
| `common` already links libsodium and OpenSSL | `common/CMakeLists.txt:865` |
| A server stream with nothing received for 60 s is dropped (`stale_connection_ms`); after that `Client::Process` takes the lost-link branch at once: `OnDisconnect(true)` (leave group, merc saved and depopped, raid `MemberZoned`, auras removed, trade finished, `SetIngame(0)`, `WENT_OFFLINE`, `EVENT_DISCONNECT`, `Disconnect()`), then the link-dead timer, `CLIENT_LINKDEAD`, LD AI and the `Linkdead` appearance | `common/net/reliable_stream_connection.h:285`, `.cpp:162-168`; `zone/client_process.cpp:586-609`, `:697-760` |
| `Client::LinkDead` tells the group "has gone linkdead" and removes the member | `zone/client.cpp:4076-4099` |
| A zone change to the zone the player is in never re-zones: the server turns it into a local move (`zoning.cpp:697-711`, comment "Client wont generate a zone change packet to the server in this case", `:1052-1054`) and cancels an unsolicited one (`:133-135`); the Hailstone client teleports locally (`DoTeleportB`) | `zone/zoning.cpp`; client `src/net/game_connection.cpp:3471-3487` |
| The stream identifier registers the world and the zone signature in one function used by both world and zone; both programs make a `Client` for every identified stream; the zone's `AddClient` gives it a fresh entity id | `common/patches/rof2.cpp:100-113`; `zone/main.cpp:563-570`, `world/main.cpp:530-556`; `zone/entity.cpp:315` |
| `SendZoneSpawnsBulk` iterates `mob_list` in map order, includes the own spawn (`Client::ShouldISpawnFor` is `!GMHideMe(c) && !IsHoveringForRespawn()`), and queues far (> 600 units) and illusion spawns with `required_state CLIENT_CONNECTED`; on a `Client` that is not yet connected those go to the `AddPacket` backlog | `zone/entity.cpp:1389-1413`, `zone/client.h:654`, `zone/client.cpp:1189-1190` |
| A `Client` talks through `EQStreamInterface* eqs`, an abstract interface (`QueuePacket`, `PopPacket`, `CheckState`, `Close`...) | `zone/client.h:2332`, `common/eq_stream_intf.h:81-125` |
| The server answers a datagram from an unknown endpoint with `OP_OutOfSession` only when such a datagram arrives; the Hailstone client sends its own keepalive only after 15 s of not sending | `common/net/reliable_stream_connection.cpp:258-274`; client `src/net/session.h:46` |

### 1.3 Why a floating IP is not enough

A zone's UDP session is process state: the connect code, the encode key and CRC parameters, both sequence counters,
the unacknowledged resend window and any half-reassembled fragment. A new process at the same address does not have
them. It answers the client's next datagram with `OP_OutOfSession` (server `reliable_stream_connection.cpp:299`), and
the client ends the session (`session.cpp:705`). Moving the SOE state with a planned move is possible in theory, but
not for a crash (the counters change with every packet), and hosts on different machines have different addresses
anyway. So the client opens a **new** SOE session to the new host and proves who it is with a token; the game state
is put back by a resync. A keepalived floating IP stays for world and login only.

## 2. The design in one page

```
zone-in ── OP_ClientReady ──> host P (primary of zone Z)
         <── RESUME offer {token, targets: P (owner), B (backup), silence 2 s, window 90 s}
         <── offer again every 30 s (fresh token), and when B changes
         <── KeepAlive at least every 500 ms

planned move (zone-state.md 7.2; the zone moves first, the clients follow):
             P freezes Z (client input queued, not run), ships the final delta with every player's record,
             T verifies it and takes ownership (epoch E+1); T builds a placeholder Client per player and
             starts ticking; the placeholders buffer what the zone sends them
         <── RESUME move {move_id, token, targets T, T's backup}   (sent by P only after T owns Z)
         ──> RESUME_REQ fence {move_id}  on the old session        (last thing the client sends to P)
             P forwards the player's queued input, then its input up to the fence, to T (session blob)
         ==> new SOE session to T, RESUME_REQ hello {token, position, move_id}
         <== RESUME accepted {flags, player id, resync id}   (once that player's input up to the fence is applied)
         <== the placeholder's buffered packets, in order
         <== RESYNC begin ... spawn records, doors, objects, vitals ... RESYNC end
         <== RESUME offer (new token, new targets)
             client closes the old session

crash of P:
             2 s of silence (or OP_OutOfSession, or a socket error) -> "resuming"
         ==> new SOE session to B, hello        <== refused loading {retry 500 ms}   (B misses P's heartbeats,
                                                                                    not yet promoted)
         ==> hello again                        <== accepted {failover}, buffered packets, resync, offer

same-host reconnect (link dropped, P alive):
         ==> new SOE session to P, hello        <== accepted, resync incl. inventory, offer
             P moves its Client for the character onto the new stream (7.3 cases A1, A2)

AFK return (same session, nothing reconnects):
         <== RESYNC begin ... end   (server-initiated when AFK ends, or asked by the client after a long stall)
```

The client never unloads the zone, never clears its spawn table, never sees `OP_NewZone`, and keeps its target,
windows, chat and UI. The new host never runs the zone-in packet sequence or the zone-in quest events.

This design follows the zone state design (zone-state.md 7.2, 9.4, 12) for everything on the server side of a move or
a takeover: the target holds each player as a placeholder `Client` built from the carried record (or, after a crash,
from the DB plus the copy's volatile record), with the old entity id, from the moment the zone loads. Area C adds the
wire, the token, attaching a new stream to that placeholder, and the contents of zone-state's per-player session blob
(section 8.2).

## 3. Shared numbers

### 3.1 Capability bit

| Bit | Name | World sets it | Client |
|---|---|---|---|
| 3 | `HAILSTONE_CAP_RESUME` | when rule `World:HailstoneResume` is true | `kCapResume`, set in `kClientCaps` by CR1 |

Bit 3 is the next free bit (`common/hailstone_protocol.h:42-48`; step4-plan.md section 1 lists 3-31 free and says
management.md's step 6 tools take "the next free bit", which becomes 4). World passes it to the zone cut to what it
offered, as it does for bits 0-2 (`Client::HasHailstoneCap`, `zone/client.h:1901`). A zone sends resume packets only
to a client with the bit.

### 3.2 Client opcodes

| Opcode | Name | Direction | Checked free |
|---|---|---|---|
| 0x1443 | `OP_HailstoneResume` | S→C, zone stream | not in `patch_RoF2.conf`, not in the client's `opcodes_rof2.inc` or any `kOp` constant |
| 0x1445 | `OP_HailstoneResumeRequest` | C→S, zone stream | same |

0x1444 is skipped: it is stock `OP_GuildRemove` on both sides. Checked with
`grep -n -i -E "=0x14[4-5][0-9a-f]\b" utils/patches/patch_RoF2.conf` and
`grep -rn "0x1443\|0x1445\|0x1446" src server` in the client.

### 3.3 Server-side numbers

| What | Value | Note |
|---|---|---|
| `ServerOP_HailstoneResumed` | 0x47A9 (step5-plan.md) | zone→world: a character resumed on this zone server (section 7.6) |
| `ServerZoneIncomingClient_Struct` | + `uint64 hailstone_session`, + `uint8 hailstone_local` | world and zones restart together, as content-feed.md already requires for grown structs. `hailstone_session` is world-ha.md's `hs_character_online.session_id` (5.2) |
| Rule `World:HailstoneResume` | bool, default false | offers bit 3. When it becomes true is the owner's call (question 8) |
| Rule `Zone:ResumeHoldLinkDead` | bool, default true | hold the lost-link branch for a resumable client (7.3 case A2, question 9) |
| Rule `Zone:ResumeBufferKB` | 256 | cap on what a placeholder buffers before its client attaches (7.3) |
| Rule `Zone:ResumeHelloPerIPPerS` | 500 | flood guard before the MAC check (5.4 step 2) |
| Rule `Zone:ResumeHelloPerCharPerS` | 4 | after the MAC check (5.4 step 4) |
| Rule `Zone:ResumeSilenceMS` | 2000 (1000-10000) | sent to the client in the offer |
| Rule `Zone:ResumeTokenLifetimeS` | 120 | |
| Rule `Zone:ResumeRefreshS` | 30 | a token always has at least 90 s left |
| Rule `Network:ZoneKeepaliveMS` | 9000 stock default; Hailstone Server's config 500 | the keepalive of each stream the zone has sent an offer (kept until the stream ends), capped at half `Zone:ResumeSilenceMS` (C5-3 notes); every other stream keeps the manager's 9000 |
| Rule `Zone:ResumeRequestMinIntervalS` | 30 | client-asked resyncs |
| Key file | `resume.key` beside hs-control's `secret.key` (management.md) | section 5.3 |

### 3.4 Timing

| Number | Value | Why |
|---|---|---|
| Server keepalive when silent | 500 ms | four chances inside the 2 s silence window. An idle client costs 2 datagrams/s of 4 bytes + 28 bytes of IP/UDP: 64 B/s; 300 idle clients 19 KB/s. Busy zones send data anyway, so keepalives fire only in quiet spells |
| Silence before resuming | 2000 ms (from the offer) | plan: "after about 2 s of silence". The server's 500 ms keepalive makes silence the detector also for an idle client after a NAT rebind: the keepalives stop arriving. The client's own keepalive (15 s, `session.h:46`) is far too slow to draw an `OP_OutOfSession` in time |
| Resume window | 90 s (`Zone:ClientLinkdeadMS`) | the longest a character waits for its client; the client gives up after it and takes the stock link-death path |
| Token lifetime / refresh | 120 s / 30 s | short-lived, always ≥ 90 s left = the resume window |
| SOE connect for a resume attempt | SessionRequest every 250 ms, 2 s timeout | a resume must not wait out the 1000 ms / 10 s login defaults |
| Hello answer wait | 2 s, then the next attempt | |
| Hello answer wait in a planned move's resume | 4 s (the fence wait + 1 s) | the target may hold the hello until the fence is applied or 3 s pass (section 8, attach case B); a 2 s wait sent a second hello to the backup or the target meanwhile (C5-5c review). A refusal with reason 6 during a move also waits 4 s |
| Retry backoff between attempts | 0.5, 1, 2, 2, 2... s | |
| Planned move: fence wait on the old host | 3 s | after `move`; then the player's input is forwarded without the fence |
| Attach wait on the target (move and takeover) | `ZoneState:ResumeWaitSeconds`, 30 s | zone-state.md 12 and 14; one value for both designs. A placeholder whose client has not said hello by then goes link dead as today |
| Placeholder buffer | `Zone:ResumeBufferKB`, 256 KB | 7.3 |
| Resync bracket timeout on the client | 30 s | an unclosed bracket ends without a sweep |
| Chat lines queued during a gap | 16 | everything else is refused (section 12) |

## 4. Wire format

All fields little-endian, packed. Every packet starts with an 8-byte header. A reader ignores bytes past the fields
it knows, so later formats append. An unknown `format` or `kind` is ignored (client) or refused with reason 8
(server), except on a hello: a hello that is not format 1 at exactly 136 bytes gets no answer at all (5.4 step 1).

### 4.1 `OP_HailstoneResume` (0x1443, server to client)

Header:

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x53525348` ("HSRS" on the wire) |
| 4 | `u16 format` | 1 |
| 6 | `u16 kind` | 1 offer, 2 move, 3 accepted, 4 refused, 5 resync begin, 6 resync end |

**Target** (used by offer, move, refused), 4 + n bytes:

| Offset | Field | |
|---|---|---|
| 0 | `u8 role` | 1 owner (the host running the zone now), 2 backup |
| 1 | `u8 host_len` | 1-63 |
| 2 | `u16 port` | |
| 4 | `char host[host_len]` | a name or an IPv4/IPv6 literal, no NUL; local or public per client, as world chooses (`world/client.cpp:1622-1650`) |

**Kind 1, offer** (≤ 250 bytes). Sent after `CompleteConnect`, every `Zone:ResumeRefreshS`, when the backup changes,
and right after `accepted`.

| Offset | Field | |
|---|---|---|
| 8 | `u32 flags` | 0 |
| 12 | `u16 silence_ms` | `Zone:ResumeSilenceMS` |
| 14 | `u16 window_s` | the resume window (90) |
| 16 | `u16 refresh_s` | 30 |
| 18 | `u8 target_count` | 1 or 2 |
| 19 | `u8 reserved` | 0 |
| 20 | `u8 token[96]` | opaque to the client (section 5) |
| 116 | targets | owner first |

**Kind 2, move** (≤ 250 bytes). The last packet the old host sends for this client in a planned move, sent only
after the target has taken ownership (section 8).

| Offset | Field | |
|---|---|---|
| 8 | `u32 move_id` | unique per move of this zone |
| 12 | `u32 flags` | bit 0 hot patch, bit 1 rebalance, bit 2 maintenance |
| 16 | `u16 deadline_s` | how long the target's placeholder waits for this client (`ZoneState:ResumeWaitSeconds`, 30) |
| 18 | `u8 target_count` | 1 or 2 |
| 19 | `u8 reserved` | |
| 20 | `u8 token[96]` | fresh |
| 116 | targets | the target T (role 1) first, then the host that would take Z over if T failed now (role 2), if any |

**Kind 3, accepted** (24 bytes).

| Offset | Field | |
|---|---|---|
| 8 | `u32 flags` | bit 0 failover (state may be up to ~200 ms behind: section 9), bit 1 fresh zone (the zone was loaded fresh; NPCs differ), bit 2 placed (the server placed the player: take the own position from the resync), bit 3 same host |
| 12 | `u32 player_id` | the own spawn id; can change when the player is placed again |
| 16 | `u32 resync_id` | the resync that follows at once |
| 20 | `u32 reserved` | |

**Kind 4, refused** (≤ 83 bytes: 16 fixed + a target of 4 + 63).

| Offset | Field | |
|---|---|---|
| 8 | `u16 reason` | 1 bad token (signature, key, format), 2 expired, 3 not owner, 4 loading (the zone is being built here: wait), 5 character not here (no slot and no fresh load possible), 6 superseded (a newer token generation was used), 7 rate limited, 8 unknown format or kind |
| 10 | `u16 retry_ms` | for 3, 4, 7; 0 = do not retry this host |
| 12 | `u8 has_target` | 1: the owner's endpoint follows (reason 3) |
| 13 | `u8 reserved[3]` | |
| 16 | target | if `has_target` |

**Kind 5, resync begin** (24 bytes).

| Offset | Field | |
|---|---|---|
| 8 | `u32 resync_id` | |
| 12 | `u32 scope` | bit 0 spawns, 1 doors, 2 ground objects, 3 own vitals and buffs, 4 inventory and money, 5 time and weather, 6 extended target, 7 group and raid, 8 tasks, 9 pet window (10.1) |
| 16 | `u32 reason` | 1 planned move, 2 failover, 3 same-host reconnect, 4 AFK return, 5 client asked, 6 GM |
| 20 | `u32 spawn_count` | spawn records that follow before the end (a hint for progress) |

**Kind 6, resync end** (20 bytes).

| Offset | Field | |
|---|---|---|
| 8 | `u32 resync_id` | |
| 12 | `u32 spawns_sent` | records sent inside the bracket, `OP_NewSpawn` included |
| 16 | `u32 id_hash` | FNV-1a of the sorted spawn ids alive for this client at the end, for a debug check (exact form below) |

`id_hash` (pinned by C5-0's probe, `tools/resume_probe_checks.h`): every spawn id in the client's table at the end of
the bracket, **the client's own spawn included** (even when omitted from the wire), NPC and player corpses
included, pets, mercenaries and bots included; sorted ascending, each id counted once, each as 4 little-endian bytes;
hashed with 32-bit FNV-1a (offset basis 2166136261, prime 16777619). C5-2's server side computes the same set from
what it sent plus the client's own spawn id. The probe's `spawn-dump` prints the hash with and without the own spawn,
to tell a server that left it out.

### 4.2 `OP_HailstoneResumeRequest` (0x1445, client to server)

Header: `u32 magic` `0x51525348` ("HSRQ"), `u16 format` 1, `u16 kind`: 1 hello, 2 fence, 3 resync request.

**Kind 1, hello** (exactly 136 bytes: the stream identifier checks the length, section 7.1). The first application
packet on a new session.

| Offset | Field | |
|---|---|---|
| 8 | `u32 flags` | why: bit 0 answering a move, bit 1 silence, bit 2 `OP_OutOfSession`, bit 3 socket error |
| 12 | `u16 attempt` | 1, 2, ... for logs |
| 14 | `u16 reserved` | |
| 16 | `u32 move_id` | from the move, else 0 |
| 20 | `f32 x, y, z, heading` | the client's own position now (server coordinates) |
| 36 | `u32 target_id` | the client's target, for logs and to keep it |
| 40 | `u8 token[96]` | the newest token the client holds |

**Kind 2, fence** (12 bytes): `u32 move_id`. Sent on the old session after a move; nothing else follows on it.

**Kind 3, resync request** (12 bytes): `u32 reason`: 1 the window came back after being minimized ≥ 5 min, 2 the
frame stalled ≥ 10 s (sleep, debugger), 3 the client found an inconsistency. At most one per
`Zone:ResumeRequestMinIntervalS`; more are dropped.

## 5. The token

### 5.1 Contents (96 bytes, opaque to the client)

| Offset | Field | |
|---|---|---|
| 0 | `u32 magic` | `0x54525348` ("HSRT") |
| 4 | `u8 format` | 1 |
| 5 | `u8 key_id` | which resume key signed it |
| 6 | `u16 flags` | bit 0 issued for a move |
| 8 | `u64 session` | world's play-session id (section 5.2) |
| 16 | `u32 character_id` | |
| 20 | `u32 account_id` | |
| 24 | `u32 zone_id` | |
| 28 | `u16 instance_id` | |
| 30 | `u16 entity_id` | the player's spawn id |
| 32 | `u32 generation` | counts up per issued token for this character in this session |
| 36 | `u32 issued_at` | unix seconds |
| 40 | `u32 expires_at` | issued + `Zone:ResumeTokenLifetimeS` |
| 44 | `u32 caps` | the Hailstone caps world granted, so a host without a saved slot knows them |
| 48 | `u16 protocol` | the client's Hailstone protocol |
| 50 | `u16 reserved` | |
| 52 | `u32 issuer` | the host id that issued it (logs) |
| 56 | `u64 reserved` | 0. Ownership is checked live against the host's own epoch for the zone (5.4 step 5), not from the token: a token issued before a move or a takeover must still work on the new owner |
| 64 | `u8 mac[32]` | HMAC-SHA256 over bytes 0-63 |

### 5.2 Bound to character and session

The token's `session` is world-ha.md's `hs_character_online.session_id` ("random per world login, kept across
zoning", world-ha.md 5.2): one value, made once by world (libsodium `randombytes_buf`) when the character enters the
world from character select and passed to the zone in the grown `ServerZoneIncomingClient_Struct` as
`hailstone_session`; the zone writes it into the online lock when it acquires the lease (world-ha.md 5.4). There is
no second id. A camp and a new login make a new
one, so every token of the old play session stops working, and case D's "the online lock names this session"
(5.4 step 6) compares the same number.

A host accepts a token only if `character_id`, `session` and `zone_id/instance_id` all match what it holds for that
character (the placeholder's resume slot, its live `Client`, or, after a fresh load, the online lock).

### 5.3 Signing and keys

- HMAC-SHA256 with libsodium `crypto_auth_hmacsha256` and `crypto_auth_hmacsha256_verify` (constant time); libsodium
  is already linked into `common` (`common/CMakeLists.txt:865`).
- Keys: 32 random bytes each, in `resume.key` (mode 0600): a current and a previous key with their ids. hs-control
  makes the file at first start, like `secret.key`, and rotates it (new current, old current becomes previous) on
  `hsctl resume rotate` or every 7 days. Zone hosts get the file from hs-node, or on one machine by the shared
  config directory, and reload it on a control message. A token signed with a key that is neither current nor
  previous is refused (reason 1). The 120 s lifetime makes rotation harmless.
- The client never reads the token. It stores it and sends it back.

### 5.4 Checks on a hello, in order

1. Size 136, magic, format (else close the stream, no answer: it was not a client).
2. Flood guard per source IP: `Zone:ResumeHelloPerIPPerS` (500/s, reason 7). It is set high on purpose: a household,
   a CGNAT address or the owner's LAN can put a whole zone's clients behind one address, and they all say hello in
   the same second after a takeover. The HMAC check (one SHA-256 over 64 bytes) is cheap enough that this guard only
   protects against floods.
3. Token magic, format, key id known, MAC valid (reason 1). No database or zone work happens before this.
4. Per character: `Zone:ResumeHelloPerCharPerS` (4/s, reason 7, retry 500 ms); `expires_at` not passed (reason 2).
5. The zone and instance run on this host and this host owns them at its current epoch (reason 3, with the owner's
   endpoint if known), or the zone is being loaded here (reason 4, retry 500 ms). A designated backup that has
   missed the primary's heartbeats and deltas for `ZoneState:LinkTimeoutMS` answers reason 4 without a target, not
   reason 3 (section 9).
6. A placeholder, or a live or link-dead `Client`, for `character_id` with the same `session`; or a fresh-loaded zone
   and the online lock names this session (reason 5).
7. `generation` ≥ the newest generation this host has accepted for the character (reason 6). Accepting raises the
   floor to `generation + 1`; the client gets a newer token with `accepted`.

### 5.5 What the token does not protect

SOE has no encryption. Someone who can read the client's traffic can read the token, as they can read `lskey` and
everything else today. Against an off-path attacker the token is far stronger than today's zone admission, which
matches a pending entry by character name only (`zone/zone.cpp:1522`). That weakness is pre-existing and outside
this design, but the resume path does not reuse `GetAuth`. The token is not bound to the client's IP, so NAT
rebinding and a Wi-Fi change still resume (question 6).

## 6. Liveness: when the client moves

The client arms resume only after it has an offer (CR3). Until then, and on any server that never sends one,
nothing changes.

| Signal | Meaning | Action |
|---|---|---|
| `move` | planned move | section 8 |
| No datagram of any kind on the zone session for `silence_ms` | host dead, link dead, or host stalled | start resuming (6.1) |
| `OP_OutOfSession` on the zone session | the address answers but the process does not know us (host restarted, or a zone moved under a floating address) | start resuming at once |
| Socket error on the zone session (ICMP port unreachable, a closed handle) | | start resuming at once |

The server keeps the session from looking silent with a KeepAlive at most every 500 ms when it has nothing else to
send (`Network:ZoneKeepaliveMS`). The client already counts a KeepAlive as received (`session.cpp:691-694`). The
client's own 180 s idle timeout stays as it is.

### 6.1 Resuming

1. The client enters the `resuming` sub-state. The old session is **kept open**: a host that only stalled may wake up.
   On entering it the client sends one KeepAlive on the old session. A restarted process or a rebound NAT answers it
   with `OP_OutOfSession` at once (server `reliable_stream_connection.cpp:272-274`), which tells the client the old
   session is gone for good; without it the client would only learn that at its next own send.
2. Attempt order, from the newest offer (or `move`): the backup first when there is one, then the owner. With a
   single target (no backup: before zone hosts, on a one-host setup, or a zone without a backup) the owner is tried
   at once. Each attempt is a new SOE session (250 ms SessionRequest interval, 2 s timeout) and a hello.
3. Answers:
   - `accepted`: the attempt wins (6.2).
   - `refused` 3 (not owner) with an owner endpoint: try that endpoint next. This is how a client whose own address
     changed comes back to a primary that is alive (same-host reconnect). A named endpoint that then does not answer
     at all drops out of the rotation for the rest of this resume (it is a dead primary; section 9).
   - `refused` 4 (loading) or 7: wait `retry_ms`, same host.
   - `refused` 1, 2, 5, 6: this token is dead; stop resuming and take the stock link-death path.
   - No answer: next target, with the backoff in 3.4. The overdue attempt is not closed: the client keeps it as the
     "late" attempt (one at a time) while the next attempts run. A late `accepted` switches to that session (6.2); a
     `refused` 6 while a late attempt is kept waits up to 2 s for the late one's answer before it ends the resume
     (C5-4c, hailstone-client 01f8321cb).
4. If the old session receives anything before any attempt is accepted, the host only stalled. Attempts that have not
   sent their hello yet are dropped. An attempt that has sent its hello waits for its answer (at most 2 s): on
   `accepted` the client switches anyway (6.2), because the server has already moved its `Client` to the new stream
   (case A1 closes the old one); on a refusal or no answer it is dropped and the client carries on on the old session.
   A stalled primary can therefore receive a hello on a second stream; case A1 (7.3) is exactly that case and keeps
   one stream per character.
5. The resume window (90 s from the first silence) runs out: the stock link-death path (`game_connection.cpp:660-681`)
   runs as today.

### 6.2 Switching sessions

On `accepted` the client makes the attempt session its zone session, sends a `SessionDisconnect` on the old one
(best effort) and drops it, then applies the resync (section 10). The connection state stays `InZone` (or
`Camping`) throughout; nothing in the `OP_ZoneServerInfo` reset path runs, `zone_to_load_` is never set, and the
loading screen never shows.

## 7. The handshake on the new host

### 7.1 Recognising the stream

The zone stream identifier only accepts a first packet of `OP_ZoneEntry` with the zone-entry length
(`common/patches/rof2.cpp:109-113`, `common/net/eqstream.cpp:212-231`). C5-4a registers a third RoF2 signature,
`RoF2_resume`: same opcodes and struct strategy, `first_eq_opcode = OP_HailstoneResumeRequest`,
`first_length = 136`, `ignore_eq_opcode = OP_AckPacket`. The identifier already tries every registered signature.

World must not accept it. Today `RoF2::Register` registers the world and the zone signature together and both
programs call it (`common/patches/rof2.cpp:100-113`), and world makes a world `Client` for every identified stream
(`world/main.cpp:530-556`). So `RoF2_resume` is registered by a separate `RoF2::RegisterResume`, called only by the
zone (or zone host) main; and world, as a second guard, closes any identified stream whose patch name ends in
`_resume` before it makes a `Client`. C5-4a tests both: a hello sent to world's port gets no answer and no world
`Client` is logged.

### 7.2 One endpoint per host

A backup host does not run the zone until it takes over, so it cannot have opened that zone's port yet. The target
in an offer is therefore a **host resume endpoint** that accepts a hello for any zone the host owns or is building,
and the network thread routes it by the token's zone and instance. Whether normal zone-ins also use one port per host
is the zone host design's choice; this design works with either. Before zone hosts exist (C5-3, C5-4a-c), the
endpoint is the zone process's own address and port, the one world gave the client. Built in H5-5d (zone-hosts.md
4.11): a zone host's endpoint is the first port of its block; it runs steps 1-5 of 5.4 and relays the stream to the
zone thread, whose acceptor runs all seven. The offers still name the zone's port until placement (H5-7) names hosts.

### 7.3 Attaching the client

**No temporary `Client`.** The zone main loop's `PopIdentified` branch (`zone/main.cpp:563-570`) looks at the
identified patch name. A `RoF2_resume` stream goes to a `ResumeAcceptor`, not to `new Client(eqsi)`. The acceptor
reads the first packet, runs the checks in 5.4, and either sends `refused` and closes the stream, or attaches the
stream to a `Client` that already exists. No `Client` is created for the hello, so `AddClient` never hands out a fresh
entity id (`zone/entity.cpp:315`) and no destructor closes the new stream. The player keeps its old entity id in every
case except D.

**Swappable stream.** `Client::AttachStream(EQStreamInterface*)` replaces `eqs` (`zone/client.h:2332`), closes and
releases what was there (the old stream, or a buffer), and runs the answer (7.5).

**Placeholder.** For a planned move (zone-state.md 7.2 steps 4 and 7) and a takeover (zone-state.md 9.4 step 2) the
loaded zone holds each player as a full `Client` with its old entity id, built **when the zone loads, not when the
client attaches**: from the carried `player_full` record when its save sequence matches (zone-state.md 7.5), else from
the DB; after a takeover from the DB plus the copy's volatile record. The placeholder is `CLIENT_CONNECTED` and its
`eqs` is a `BufferedStream`, a small `EQStreamInterface` (`common/eq_stream_intf.h:81`) that reports `ESTABLISHED`,
never yields input, and keeps a copy of every packet queued to it, in order, up to `Zone:ResumeBufferKB` (256 KB).
Over the cap it first drops what the resync will replace anyway (other mobs' position and HP updates, spawns and
despawns); if it still overflows it drops everything, marks itself "overflowed", and the attach then uses the full
resync scope (10.1) and logs the loss (built in S5-15: `common/net/buffered_stream.h`, `zone/client_placeholder.cpp`;
zone-state.md 12 "As built in S5-15"). Because the placeholder is a real, connected `Client` from the load on:

- the zone unpauses as soon as its state is live (zone-state.md 7.2 step 7), independent of attaches; one slow client
  holds nobody;
- NPC hate lists, group and raid membership, other players' spawn lists and world's character messages all find the
  player; nobody "pops in" later;
- whatever the zone sends the player before it attaches (tells, group, raid and task updates, loot and merchant
  replies, buff fades) is kept and delivered at attach;
- a placeholder whose client does not attach within `ZoneState:ResumeWaitSeconds` (30 s) goes link dead as today
  (zone-state.md 12).

Then one of these cases:

| Case | When | What the host does |
|---|---|---|
| A1. Same host, stream alive | a `Client` for the character with the same session, still `CLIENT_CONNECTED` on its old stream (the server has not noticed the loss: less than 60 s without data, `reliable_stream_connection.h:285`, `.cpp:162-168`) | `AttachStream(new)`; the old stream is closed. What was sent to the old stream and never acknowledged is lost; the resync scope covers it (10.1). No database work |
| A2. Same host, stream already dead | the old stream went stale (60 s without data) and `Process` reached the lost-link branch (`client_process.cpp:586-609`) | with `Zone:ResumeHoldLinkDead` (default on, question 9): the lost-link branch was **held** for this client (below), so `AttachStream(new)`, `AI_Stop`, `Linkdead` appearance 0, `linkdead_timer` cancelled. With the rule off the stock branch ran `OnDisconnect(true)` and cannot be undone cleanly: refuse reason 5, the client takes the stock link-death path |
| B. Planned move | a placeholder from the move, and that player's forwarded input up to the fence applied (section 8), or 3 s passed since `move` | `AttachStream(new)` on the placeholder |
| C. Failover | a placeholder from the takeover load | `AttachStream(new)` on the placeholder |
| D. Fresh load | the zone was loaded fresh (crash-loop protection: no players in it) and the online lock names this session | builds a `Client` the zone-in way **at attach**, following the "D" column of 7.4 (database load, pet, bots and merc made, because nothing was carried), with a `BufferedStream` until its resync is ready; the position is the DB's unless the hello's position is within the movement budget of it (question 5); `accepted` bit 1 and bit 2 set |

**The held lost-link branch (A2).** For a client with bit 3 that has received an offer, when `Process` finds the
stream not `ESTABLISHED` (`client_process.cpp:586`) and `Zone:ResumeHoldLinkDead` is on, it does only what other
players see of a link death today: `linkdead_timer` (the rest of the 90 s window), the LD AI and the `Linkdead`
appearance (`:602-609`), and it swaps the dead stream for a `BufferedStream` (the character stays `CLIENT_CONNECTED`
for packet purposes). It does **not** run `OnDisconnect(true)` (`:697-760`) or `LinkDead()`'s group part
(`client.cpp:4076-4099`). If the timer runs out without a hello, the held parts run then, in the stock order
(`LinkDead()` group part, `OnDisconnect(true)`), followed by the stock link-dead logout (`client_process.cpp:173`).
So the group hears "has gone linkdead" only when the resume has failed, the merc stays, and quests see
`EVENT_DISCONNECT` only for a real disconnect. This is visible to other players, so it is question 9.

### 7.4 What runs on attach: inventory of today's zone-in

`Handle_Connect_OP_ZoneEntry` (`client_packet.cpp:1374-2002`) is not split into a "database half" that can run
quietly: its first part also sends packets (the fly-mode appearance at 1538, the group leadership update at 1777,
`SendMembership` at 1833, `OP_PlayerProfile` at 1835-1841) and creates entities (bots at 1767-1771, the pet at
1847-1870). `CompleteConnect` (653-1188) mixes state with packets too. The table says for each block what happens.
"Build" = runs when the placeholder (B, C) or the fresh `Client` (D) is built, with its packets suppressed. "Carried"
= taken from zone-state's record, not run. "Resync" = its packets are sent by the resync (10.1) instead. This table is
a deliverable of C5-5 (B), C5-6 (C, D) and C5-4b (A): each row gets a test or a reason.

| Lines | What | A1 / A2 | B (move) | C (failover) | D (fresh) |
|---|---|---|---|---|---|
| 1383-1414 | conn state, client version, `GetAuth`, antighost | skip | skip (token) | skip (token) | client version only; token replaces auth |
| 1416-1540 | profile, factions, account, inventory, bandolier, bind, skills, spell book, languages, tribute, titles (32 of the 36 DB lines) | skip | carried (`player_full`), else build | build (DB wins, zone-state.md 9.4) | build |
| 1538 | fly mode appearance packet | skip | state carried, packet skip | state build, packet skip | state build, packet skip |
| 1540-1706 | data buckets cache, max level, guild flags, shroud, bot settings, buffs (`LoadBuffs` 1677), key ring | skip | carried (buffs from the record) | build, buffs from the volatile record | build |
| 1709-1762 | group object, group leadership, XTarget join | skip | carried (zone-state S5-16 carries groups) | carried | build |
| 1767-1771 | bot owner options, `Bot::LoadAndSpawnAllZonedBots` | skip | **skip**: bots carried as records (zone-state S5-5) | **skip**: carried | build |
| 1777 | `SendLeadershipAAUpdate` to the group | skip | skip | skip | run |
| 1792-1828 | vitals, spell and ability recast timers, time played | skip | carried | volatile record | build |
| 1833-1841 | `SendMembership`, `OP_PlayerProfile` | skip | skip | skip | skip (the client keeps its profile; the resync's vitals, XP and inventory correct what the DB lost) |
| 1847-1870 | pet info load, `MakePoweredPet`, pet state | skip | **skip**: the pet is carried as an NPC record with its owner | **skip**: carried | build |
| 1874-1882 | own `OP_ZoneEntry` | skip | skip | skip | skip |
| 1885-1887 | spawns, corpses, PVP bulk | resync | resync | resync | resync |
| 1890-1894 | time of day | resync | resync | resync | resync |
| 1898-1903 | tribute timer, trophy tribute load and send | skip | timer carried, load build, send skip | build, send skip | build, send skip |
| 1905-1925 | inventory and cursor packets | resync scope 4 | skip | resync scope 4 | resync scope 4 |
| 1930-1960 | dynamic zone members, safe returns (DB) | skip | skip (same zone) | skip | build |
| 1971-1993 | XTarget response, weather | resync | resync | resync | resync |
| 1998-2000 | attack timer, conn state, zone-in packet timer | skip | build: conn state straight to `ClientConnectFinished` | same | same |
| 1219-1254 | doors, objects, zone points (`OP_ReqClientSpawn`) | resync (doors, objects); zone points skip | same | same | same |
| CC 655 | `UpdateWho` (world's who entry) | skip | run at attach | run at attach | run at attach |
| CC 656-657 | `CLIENT_CONNECTED`, `SendAllPackets` | skip | build (placeholder is connected); flush is 7.5 | same | same |
| CC 658-660 | Housing, NeighborhoodPoll, Fellowships `OnZoneIn` | skip | not read for this design: C5-5 reads each and splits state (build) from packets (skip) | same | same |
| CC 661-664 | hp update and autosave timers, duel reset | skip | build (timers); duel as zone-state carries it | build | build |
| CC 666-669 | entering messages; PEQ, zone and account flags | skip | messages skip; flags build | same | same |
| CC 677-690 | petition checkouts, `UpdateAdmin`, chat block, petition reminder | skip | `UpdateAdmin` state build; the rest skip | same | same |
| CC 694-695 | `LoadClientTaskState`, `LoadAchievements` | skip | build | build | build |
| CC 732-790 | raid object, `LearnMembers`, raid bots, raid packets | resync scope 7 | object carried; packets skip (buffered) | object carried; packets resync scope 7 | object build; packets resync scope 7 |
| CC 797 | group HP/mana/endurance | resync scope 7 | skip | resync scope 7 | resync scope 7 |
| CC 800-916 | own appearance (nimbus, invisibility, fly), zone appearance, nimbus, untargetable, illusions, wear change | resync scope 0 | resync scope 0 | resync scope 0 | resync scope 0 |
| CC 924-937 | `RefreshGroupFromDB`, task timer, conn state, karma, discipline timers | skip | task timer, karma build; the rest skip | same | all build; packets skip |
| CC 939-945 | `EVENT_ENTER_ZONE` | skip | skip | skip | skip |
| CC 954 | `SendMobPositions` | resync | resync | resync | resync |
| CC 958-997 | first-login block: `WENT_ONLINE`, `EVENT_CONNECT`, trader/buyer cleanup, pet rename | skip | skip | skip | skip |
| CC 1009-1038 | parcels, instance timer, rewards, alternate currency (`LoadAltCurrencyValues`), achievements | skip | currency carried or build; packets skip | currency build; packets skip | same as C |
| CC 1041 | `DoItemEnterZone` (item zone-in scripts) | skip | skip | skip | skip |
| CC 1043-1098 | guild bank, findable NPCs, guild packets and world update, dynamic zone updates, adventure members | skip | skip | skip | findable NPCs and adventure request run; rest skip |
| CC 1102 | own buff refresh | resync scope 3 | resync scope 3 | resync scope 3 | resync scope 3 |
| CC 1106-1117 | pet command button states | resync scope 9 | skip (pet carried) | resync scope 9 | build; resync scope 9 |
| CC 1120-1121 | `LoadAuras` (spawns auras), disciplines | skip | **skip auras** (carried, zone-state S5-6); disciplines carried | auras carried; disciplines build | build |
| CC 1129-1153 | zone-in parity data, shared task member list request | skip | skip | skip | run the request |

("CC" = `CompleteConnect`, `client_packet.cpp`.) Events: no `EVENT_ENTER_ZONE` (939-945), no `EVENT_CONNECT` (969), no
`player.enter_zone` on the event bus; quests and add-ons that count entries or hand out zone-in effects would act
twice. A new event-bus event `player.resume` `{kind: move|failover|reconnect|fresh}` is raised instead. No world
`ServerOP_ZoneIncClient` / `GetAuth`: the token replaces it. The antighost disconnect (`client_packet.cpp:1402-1414`)
does not run; case A1 is its replacement for a valid token.

### 7.5 The answer

In one burst, in this order: `accepted`; the placeholder's buffered packets in order (B, C, D); `resync begin`, the
resync packets (section 10), `resync end`; a fresh `offer`. The buffered packets go **before** the bracket because they
are older than the state the resync reads: chat, tells, group, raid and task updates and replies are delivered, and
any spawn or position they carry is corrected by the bracket that follows. The client's first `OP_ClientUpdate` after
it is taken as the position (movement validation applies, with the gap's length as extra budget).

### 7.6 Telling world

World routes a zone, not a character: on an ownership change (zone-state.md 7.2 step 5, 9.2) world is told the zone's
new zone server (zone host and world designs) and from then sends zone-ins and character-targeted messages for Z
there. During a planned move it also **holds** character-targeted messages for Z from the freeze to the ownership
change, as it holds zone-ins (section 8 step 0), then releases them to T, where the placeholders receive them. A
message that reached P after the freeze (in flight before the hold) is queued by P with the client input and
forwarded to T in that player's session blob (8.2); on an abort P runs it itself. After a crash, world holds Z's
messages from P's link loss to the takeover and releases them to the new owner; a message P had received but not yet
handled when it died is lost, as it is today.

| Affected world→zone messages (`zone/worldserver.cpp`) | Lines |
|---|---|
| `ServerOP_ChannelMessage` (tells, group and guild chat) | 272 |
| `ServerOP_DropClient`, `ServerOP_KickPlayer` | 707, 776 |
| guild updates (`ServerOP_Guild*`, `OnlineGuildMembersResponse`, `RefreshGuild`) | 852-869 |
| group (`GroupInvite`, `GroupFollow`, `GroupJoin`, `GroupLeave`, `ForceGroupUpdate`, `OOZGroupMessage`, `DisbandGroup`...) | 1129-1395 |
| raid (`RaidAdd`, `RaidRemove`, `RaidDisband`, `RaidChangeGroup`, `UpdateGroup`, `RaidLeader`...) | 1407-1558 |
| `ServerOP_Consent`, `ServerOP_Consent_Response` | 1714, 1754 |
| cross-zone and world-wide by character (`CZ*`, `WW*`: signal, message, move, spell, task update, dialogue) | 2113-3437, 3526 |
| dynamic zones (`Dz*`) | 3537- |
| `ServerOP_ParcelDelivery` (`common/servertalk.h:134`) | |

`ServerOP_HailstoneResumed` `{character_id, session, zone_id, instance_id, kind}` is still sent at each attach (B, C,
D): it marks the character attached in the online lock and ends world's "resume window open" state for it. World must
not log a character out when its zone server disconnects while that zone has a backup and the window is open
(section 16).

Group, raid, guild and expedition membership do not change in B and C (the placeholder keeps them), and no "left the
zone" message is sent. Whether group members hear "has gone linkdead" during a same-host resume is question 9.

## 8. Planned moves

The steps are zone-state.md 7.2's; this table adds what area C does in each. The zone moves first; clients are told
only after the target owns it.

| Step (zone-state 7.2) | Old host (P) | Client | Target (T) |
|---|---|---|---|
| 0 | refuses to start while a zone-in or zone-out is in flight (waits up to 10 s); world holds zone-ins and character-targeted messages for Z (7.6). A zone with a client without resume is handled by 8.3 first | | prepared (zone-state 7.1) |
| 1 | freezes Z at a tick boundary: client input is queued, not run; only keepalives go out | sees the world stop | |
| 2-4 | final delta with every player's record and resume slot | | applies, verifies, builds placeholders (7.3), answers "ready" |
| 5 | | | takes ownership: epoch E → E+1. World re-points Z to T and releases held messages. From here P's saves would fail the epoch check (zone-state 9.2), and P makes none |
| 6 | to each resume client sends `move` (targets: T, then the host that would take over if T failed now); ships each player's session blob (8.2) with the input queued since step 1; then forwards that player's further input to T until its `fence` arrives, or 3 s pass | | |
| 7 | | | starts ticking at S+1; placeholders buffer (7.3) |
| 8 | | handles everything before `move` (the stream is ordered), sends `fence` on the old session, stops sending game packets to P, opens a session to T and says hello | holds the hello until that player's input up to the fence (or the 3 s mark) has been applied through the normal handlers (position updates skipped); then case B and the answer (7.5) |
| 9 | keeps the frozen copy `ZoneState:SourceHoldSeconds` (10); closes each old session when the client disconnects it or after 30 s | merges the resync, closes the old session | |

Forwarding the input is what makes a planned move lose nothing: an item move, a cast or a chat line the client sent
before it saw `move` reaches the zone that now owns the character, in order, before anything the client sends on the
new session. The fence costs one round trip, which overlaps the new session's connect.

### 8.1 Abort

- **Before step 5** (target refuses the format, `Verify` fails, the link drops, step 4 is over
  `ZoneState:MoveFreezeBudgetMS`; zone-state.md 7.4): no `move` has been sent. P unfreezes, runs the queued input and
  the queued world messages, and goes on saving as before; world releases its held messages to P. Players saw a short
  stop and nothing else. No client-side abort path is needed.
- **After step 5** T owns Z. If T fails, it is a crash on T (section 9), with P's held copy as the freshest snapshot
  (zone-state.md 7.4). The second target in `move` names the host that would take over, so a client that cannot reach
  T resumes there by the normal rotation (6.1).

### 8.2 The session blob

Zone-state.md 12 carries an opaque per-player session blob (at most `ZoneState:SessionBlobMax`, 4 KB). Area C defines
its contents:

| Field | |
|---|---|
| resume slot | `character_id`, `session`, generation floor, caps, protocol |
| `move_id`, fence state | none yet / received / timed out |
| queued input | the client packets P queued after the freeze, in order (emu opcode + bytes), position updates left out |
| queued world messages | character-targeted world messages P received after the freeze (7.6) |

Input that P receives after step 6 is sent after the blob as appended chunks for the same player over the state link,
with a last chunk marking the fence. If the blob would pass 4 KB, the oldest queued chat lines are dropped first and
logged; item and cast packets are never dropped (the client refuses those during a gap anyway, section 12, so only
what it sent before seeing the freeze can be queued).

### 8.3 Clients without resume

A plain zone change to the zone the player is already in cannot move a client without bit 3: the server turns it
into a local move (`zone/zoning.cpp:697-711`, `:1052-1054`) or cancels it (`:133-135`), and the Hailstone client
teleports locally (`DoTeleportB`, client `game_connection.cpp:3471-3487`). **But zone-state.md 7.6 does not use a
plain zone change.** It uses the evacuation path's decoy: the server asks the client to zone to zone 1 (or 2) and
keeps the real target in `zonesummon_id` (`zone/zoning.cpp:996-1024`). The client only teleports locally for the
zone it is in; a request for another zone id goes to `MoveToZone` and sends `OP_ZoneChange` (client
`game_connection.cpp:3471-3476`, the comment on `DoTeleportB`), which the server routes to the real zone
(`zoning.cpp:123-124`). So a client without bit 3 can be moved with a loading screen. (Corrected in
step5-plan.md; an earlier draft of this section said it could not.) What can be done:

| Option | Effect |
|---|---|
| a. Require resume | once CR3 and CR4 have shipped, raise `HAILSTONE_MIN_CLIENT_PROTOCOL` (`common/hailstone_protocol.h:38`) so every Hailstone client that can enter Hailstone Server has bit 3; only `World:HailstoneResume` off is left |
| b. Wait | hs-control does not start a planned move of a zone with a non-resume client in it; a rebalancing move simply waits or picks another zone |
| c. Disconnect at a deadline | for a hot patch or maintenance with a deadline, such clients get a system message, then a server kick (`Client::WorldKick`, `zone/client.cpp:3356`; the client shows "disconnected by staff" today) before the freeze; they log in again and world sends them to T |
| d. Loading-screen move | zone-state.md 7.6: the zone moves seamlessly; the non-resume clients in it are sent through the decoy zone change to T and arrive with a loading screen, same place, new entity id, NPC fights kept (re-keyed by character id). S5-17 tests it on RoF2 |

Recommendation (question 10): d for every planned move with non-resume clients in the zone (rebalancing included),
and a once CR3 and CR4 have shipped. b and c are not needed. With the rule off, every planned move is a d move.

A hot patch whose build raises `HAILSTONE_MIN_CLIENT_PROTOCOL` cannot move clients seamlessly (the client's protocol
is world's handshake's); such a build is released with a world restart, as the plan already says for protocol
changes.

Expected hitch: from the freeze to the end of the resync, zone-state's ~150 ms for steps 1-7, plus `move` to the
client (half a round trip), the fence and connect overlapping (one round trip), and the resync transfer (section 17).
The plan's target is under a second; C5-5 measures it.

## 9. Crash takeover

| Time | Backup (B) | Client |
|---|---|---|
| X | P dies. B holds a snapshot ≤ ~200 ms old | |
| X + 1 s | misses P's heartbeats for `ZoneState:LinkTimeoutMS` (1,000; zone-state.md 9.1); from now on answers hellos for Z with reason 4 (loading, retry 500 ms) and **no** target | |
| X + ~1 s | hs-control fences P and promotes B; B takes the epoch and builds Z with placeholders (about 1 s) | |
| X + 2 s | | silence: resuming; hello to B, refused 4 |
| X + ~2-2.5 s | accepts (case C), `accepted` bit 0 | retries every 500 ms; merges the resync |

Why reason 4 and not 3: while B still gets P's heartbeats, P is alive and a hello reaching B comes from a client whose
own path changed, so B answers reason 3 and names P (6.1 step 3). Once B misses them, naming P would send every client
to a dead host for a full 2 s connect timeout before it cycled back to B, so each B→P cycle would add up to 2 s and
the freeze could reach 4-5 s. The client also drops a named owner that did not answer from its rotation (6.1 step 3),
so even a misjudged reason 3 costs at most one 2 s attempt.

With `accepted` bit 0 (failover) the client also:

- clears a cast in progress and the recast it predicted for it (zone-state's volatile record has no cast in progress,
  zone-state.md 9.4 step 2);
- closes the loot and trade windows, which the server cancels on takeover (zone-state.md 9.4 step 3), and drops items
  it was moving between slots (the cursor is put back from the inventory resync). A merchant window stays open
  unless the server ends it with its normal shop-end packet; zone-state carries the merchant session
  (zone-state.md 3.7), so client and server stay in step;
- takes the full inventory and money from the resync (`OP_CharInventory` replaces the inventory,
  `game_connection_items.cpp:213`).

The server side of the same rule: trades and hand-ins are all or nothing in the DB, and loot is saved when it
happens (plan, "Saves"), so the ~200 ms that can repeat never repeats an item. The resync shows the client what the
server really has.

Freeze seen by the player: 2 s of silence plus whatever detection and load take beyond that; the plan's target is
"2-3 s". C5-6 measures silence-start to `resync end` on every probe and fails above 3 s after the crash.

## 10. Resync and merge

### 10.1 What the server sends

Inside the bracket the server sends **existing packets** that the client already decodes, so the new client code is
the bracket and the merge, not new decoders.

| Scope bit | Packets (existing) | Planned move | Failover | Same-host reconnect | Fresh load | AFK return |
|---|---|---|---|---|---|---|
| 0 spawns | spawn records through a resync spawn sender (below), `SendZoneCorpsesBulk` (`client_packet.cpp:1886`), then the appearance helpers `SendZoneAppearance`, `SendNimbusEffects`, `SendUntargetable`, `SendAppearanceEffects`, `SendIllusionWearChange` (`:906-914`) | yes | yes | yes | yes | yes |
| 1 doors | `OP_SpawnDoor` (`MakeDoorSpawnPacket`, `:1226`) | yes | yes | yes | yes | no |
| 2 ground objects | `SendZoneObjects` (`:1233`) | yes | yes | yes | yes | yes |
| 3 own vitals and buffs | `OP_HPUpdate`, `OP_ManaUpdate`, `OP_EnduranceUpdate`, `OP_ExpUpdate`, `OP_RefreshBuffs` (`zone/client_version.cpp:101`) | yes | yes | yes | yes | no |
| 4 inventory and money | `OP_CharInventory` (`SendCharInventoryPacket`, the send-only part of `BulkSendInventoryItems`), cursor items, `OP_MoneyUpdate` | no | yes | yes | yes | no |
| 5 time and weather | `OP_TimeOfDay`, `OP_Weather` | yes | yes | yes | yes | no |
| 6 extended target | `OP_XTargetResponse` and the list | yes | yes | yes | yes | yes |
| 7 group and raid | the raid packets of `CompleteConnect` (`:759-790`: create, add, bulk, group update, MOTD, leadership, lock, HP/mana/endurance, assist and mark targets) and the group's HP/mana/endurance (`:797`) | no (buffered) | yes | yes | yes | no |
| 8 tasks | `TaskManager::SendActiveTasksToClient` (`zone/task_manager.h:52`) | no (buffered) | yes | yes | yes | no |
| 9 pet window | the pet's buff refresh (`:917-920`) and command button states (`:1106-1117`) | no | yes | yes | yes | no |

A placeholder's buffer (7.3) already delivers group, raid and task updates made during a planned move, so a move
leaves 7-9 out unless the buffer overflowed. Same-host reconnects and failovers include them, and inventory, because
whatever the server sent to the dead stream during the gap was lost (A1, A2), or was never made (C: the new host
started from a copy).

Planned moves resend spawns although nothing was lost. It costs one burst and turns any field the save/load missed
into a visible correction instead of a silent desync.

**Precondition.** `Client::SendResync` requires `client_state == CLIENT_CONNECTED` and a real stream (after
`AttachStream`), and asserts it. `QueuePacket` sends packets marked `required_state CLIENT_CONNECTED` to the `AddPacket`
backlog on a client that is not connected (`zone/client.cpp:1189-1190`); they would come out after `end`, be swept
as ghosts and pop back.

**Resync spawn sender.** `SendZoneSpawnsBulk` is not reused as is: it includes the own spawn, walks `mob_list` in map
order, and queues far (> 600 units) and illusion spawns separately with `required_state CLIENT_CONNECTED`
(`zone/entity.cpp:1389-1413`). `EntityList::SendResyncSpawns(Client*)` collects the same set (`ShouldISpawnFor`,
`Spawned`), leaves out the own spawn from that list, sorts by distance, and sends every record straight to the stream inside the
bracket, far and illusion spawns included. In case D the server sends the player's own spawn first, separately.
This also handles a rollback into a copy that predates the player. A carried player whose old id is occupied gets
bit 2 and the same own record, without bit 1. The hash counts the own id exactly once. It may spread the records over several ticks (the plan's "spread out
zone-in bursts"). A spawn that appears or goes during the bracket is sent as the normal `OP_NewSpawn` /
`OP_DeleteSpawn` inside it. The server guarantees: every spawn alive and in this client's interest set at `end` was
sent inside the bracket.

Not resent: the profile, `OP_NewZone`, zone points, the AA table, the spell book, guild (world's), chat channels, the
content feed and the policy. A planned move does not resend group, raid or tasks (the buffer has them). Lost in a
same-host gap and not resent: chat and tells the server sent to the dead stream (A1). With A2's hold, what was sent
after the stream was found dead is in the buffer and is delivered.

### 10.2 How the client merges (CR2)

At `begin` the client starts a set of seen spawn ids, door ids and object drop ids (a `begin` while a bracket is open
closes the old one without a sweep).

| Inside the bracket | Client does |
|---|---|
| Spawn record, id known, **same identity** (same name, race, and NPC / player / corpse kind) | update in place: level, appearance, HP, flags, position as a movement update (smoothed). Keep `incarnation`, the actor, target, casting and buffs. No new-spawn side effects. Mark seen |
| Spawn record, id known, different identity | the old one is removed (`remove_zone_spawn`) and the new one added (`apply_spawn`). Mark seen |
| Spawn record, id unknown | `apply_spawn`, mark seen |
| `OP_DeleteSpawn` | removed as today, unmarked |
| Door / ground object | upsert (already the behaviour), mark seen |
| Anything else | handled as today |

At `end`, for the scopes in `begin`: every spawn not seen is removed, except the own spawn and the own eye; every door
and ground object not seen is removed. That is the ghost sweep. A mismatch between `spawns_sent` or `id_hash` and
what the client counted is logged, never acted on. A bracket not closed within 30 s ends without a sweep (deleting on
partial information would be worse than keeping a ghost).

The in-place path matters: today `apply_spawn` gives every record a new incarnation and rebuilds the actor
(`game_connection.cpp:1820`, `:1835`), so a resync through it would make every NPC pop.

For a fresh or placed acceptance, the client matches the bracket id, accepted player id and live character name.
It adopts that spawn once and applies its position and heading through the respawn placement path, clearing velocity.
Ordinary resyncs preserve the local position.

### 10.3 Duplicates and ghosts on the server

| Risk | Prevented by |
|---|---|
| Two `Client`s for one character on one host | the hello never makes a `Client` (7.3); it attaches to the existing one |
| The character in two zones | only the zone's owner accepts (5.4 step 5); the online lock names one session (section 16) |
| An old host writing stale data after a move | after the ownership change (section 8 step 5) P makes no saves, and any it tried would fail the epoch check (zone-state.md 9.2). Before step 5 P is still the owner and saves normally, so an abort loses nothing |
| A fenced (partitioned, not dead) primary writing after failover | saves are conditional on the owner epoch (section 16) |
| An old token replayed | generation floor (5.4 step 7) and 120 s expiry |

## 11. AFK return

The plan's AFK players get minimal traffic and are hidden; on return they get "a resync of everything nearby,
merged by the client; the same mechanism as seamless zone moves". The resync of section 10 needs no new session, so:

- **Server-initiated.** `Client::SendResync(reason 4, scope spawns|objects|xtarget)` when AFK or idle ends. If the
  owner agrees (question 3), the first user in step 5 is the stock idle exit: for a client with bit 3 it replaces the
  position-only `SyncWorldPositionsToClient` (`client_packet.cpp:20130-20136`), so spawns that came and went while
  idle appear and vanish too. The interest-level AFK filtering from the performance work calls the same function
  when it lands.
- **Client-asked** (CR5). After the window comes back from ≥ 5 min minimized, or after a frame stall ≥ 10 s (the
  machine slept; `SessionStats::longest_stall_ms`, `session.h:102`), the client sends a resync request. The server
  allows one per 30 s.

## 12. What the player sees

| Situation | Player sees |
|---|---|
| Planned move | NPCs and other players pause for under a second; the own character keeps moving; no loading screen, no message. If the gap passes 1.5 s, the small banner below |
| Crash takeover | Everything around freezes for 2-3 s; after 2 s a small banner over the HUD: "Reconnecting to the zone..." (not a loading screen). Then the world catches up; at most ~200 ms of NPC actions repeat. Loot and trade windows close; a merchant window stays unless the server ends it; a cast in progress is cancelled (question 3) |
| Same-host reconnect | The same banner; then everything catches up. No camp to character select. Group members see the `Linkdead` appearance during the gap but hear "has gone linkdead" only if the resume fails (question 9) |
| Resume fails (window passes, token refused) | Today's link death, unchanged |
| AFK return | Spawns that appeared while away pop in, ones that left vanish, the rest slide to where they are now |
| Client without bit 3 during a planned move | No seamless path: a loading screen into the same zone at the same place on the new host (8.3 option d, zone-state.md 7.6; question 10) |

During a gap the client keeps the player's own movement local, queues up to 16 chat lines for the new session, and
refuses actions that change state (inventory moves, loot, trade, merchant, casting, zoning; `/camp` is held until the
gap ends) with a system line "You cannot do that while reconnecting." (questions 3 and 4). Movement packets are not
queued: the first position after `accepted` carries the result.

## 13. Client changes

All of them are **[client, needs approval]**. Proposed branch: `zone-resume`, from `content-feed`.

| Change | Files (client) | What |
|---|---|---|
| **CR1** packets and bit | new `src/net/resume_packets.h/.cpp`; `src/net/handshake_packets.h` (`kCapResume`, in `kClientCaps`); `GameConnection` stores the offer | decode/encode for both opcodes; keep the newest offer (token, targets, timings) only while bit 3 was granted. No behaviour change |
| **CR2** resync bracket and merge | `src/net/game_connection.cpp` (`apply_spawn` gains an in-place path), `game_connection_doors.cpp`, a small `ResyncState` | section 10.2. Used by AFK return on the same session, so it is useful without CR3 |
| **CR3** resume engine | `src/net/session.h/.cpp` (`last_received()`, a resume connect profile with 250 ms / 2 s), `src/net/game_connection.cpp` (`resuming` sub-state, the KeepAlive on entry, attempt sessions and rotation, session switch, gap rules in `send_zone`), `src/app` (the banner) | sections 6 and 12 |
| **CR4** planned move | `src/net/game_connection.cpp` | `move` → `fence` → hello to the named targets |
| **CR5** client-asked resync | `src/net/game_connection.cpp`, `src/app` (window minimized time) | section 11 |
| **CR6** failover clean-up | `src/net/game_connection.cpp`, `game_connection_items.cpp` | `accepted` bit 0: clear the cast, close loot and trade, drop slot moves (section 9) |
| Tools (C5-0) | `tools/playprobe.cpp` and its probe headers | verbs for the live tests (section 18), including a probe-only hello for C5-4a |

## 14. Stock servers and stock clients stay unaffected

| Case | Why nothing changes |
|---|---|
| Hailstone client on a stock EQEmu server | A stock world never sends the handshake, so bit 3 is never granted. The client acts on 0x1443 only when bit 3 was granted, and silence detection is armed only by an offer. With no offer: the 180 s timeout, link death and every zone change behave as today. Proved per client slice on the stock test server (section 18) |
| A stock server that happens to send 0x1443 for something else | Ignored without the bit; with the bit, the magic `HSRS` must match too |
| Stock RoF2 client on Hailstone Server | Turned away at character select (`World:RequireHailstoneClient`, `common/ruletypes.h:369`) |
| Older Hailstone build on Hailstone Server | It does not set bit 3, so world does not grant it and the zone sends no offers. Crash: today's link death. Planned move: 8.3 option d (a loading-screen move into the same zone), until `HAILSTONE_MIN_CLIENT_PROTOCOL` is raised (question 10) |
| Hailstone Server with `World:HailstoneResume` off | No offers; everything as today; the new signature only matters to a client that sends a hello |
| Login, world and chat streams | untouched; resume is zone stream only, and world neither registers nor accepts the resume signature (7.1) |

## 15. Abuse

- Hellos are refused before any database or zone work unless the MAC checks out (5.4). Before the MAC check only a
  high per-IP flood guard applies; after it, a per-character limit, so many players behind one address resume
  together without throttling each other.
- A forged `OP_OutOfSession` (it carries no secret, `session.cpp:696-705`) today ends a client's session; with
  resume it costs the client a resume instead. That is an improvement, not a new hole.
- A resync request is capped at one per 30 s; a resync to a 300-player zone is bounded by the interest set, as a
  zone-in is.
- A gap does not open an exploit window: state-changing actions are refused client-side and, for planned moves, the
  forwarded input is applied through the normal handlers with their normal checks. The movement validator sees the
  gap as time, not as a teleport, and still bounds the distance.
- AFK hidden players are never hidden in combat or on a hate list (plan); the resync does not change that.

## 16. What area C needs from the other step 5 designs

| From | Needs |
|---|---|
| Zone host design | a host resume endpoint (7.2); hellos routed by token zone/instance; the host id and ownership epoch per zone; "loading" known per zone so reason 4 can be answered; a watchdog that turns a wedged zone thread into a host restart or a takeover (a stalled thread with a live network thread would otherwise keep sessions looking alive) |
| Zone state design (zone-state.md) | adopted as the server side of moves and takeovers: placeholders with old entity ids built at load (7.3), `player_full` and the volatile record, `ZoneState:ResumeWaitSeconds` (30) as the one attach wait, `move` sent at its step 6 after the epoch change, the session blob carrying area C's contents (8.2). Needed in addition: placeholders get a `BufferedStream` and are `CLIENT_CONNECTED`; the backup answers reason 4 once it misses heartbeats (section 9); entity, door and object ids preserved; NPC hate entries resolve to placeholders. `BufferedStream`, `Client::AttachStream` and the placeholders are built once, in zone-state's S5-15 (step5-plan.md), and used by C5-4b and C5-5. zone-state.md 7.6's decoy-zone move is the path for clients without bit 3 (8.3 option d) |
| Move orchestration (control) | step 0; the abort before step 5 (8.1); forwarding input after `move` until the fence over the state link; 8.3's wait / disconnect policy |
| World and failover (world-ha.md) | `hailstone_session` is `hs_character_online.session_id`; routing by zone, re-pointed at the ownership change; holding character-targeted messages for a moving or crashed zone and releasing them to the new owner (7.6); `ServerOP_HailstoneResumed`; no logout of a resumable character while the resume window is open; saves fenced by the owner epoch; world never accepts the resume signature (7.1) |
| hs-control | `resume.key` creation, distribution and rotation; dashboard counters (C5-8) |

## 17. Numbers worked out from the code

- **Spawn record size.** `SerializeSpawnEntry` sizes a record as 206 bytes + name + surname + 60 (non-player-race
  NPC) or 216 (player race) + title/suffix (`common/patches/rof2.cpp:4884-4935`). A typical NPC is about 280-300 bytes,
  a player 450-500. 1,000 NPCs and 50 players: about 0.3 MB before compression; the zone stream is compressed
  (`Network:CompressZoneStream`, default true, `ruletypes.h:1059`) and has no rate cap (`Network:ClientDataRate` 0,
  `:1058`). A zone-in sends the same records today, so a resync costs no more than a zone-in's spawn burst.
- **Keepalive cost.** 4-byte KeepAlive + 28 bytes IP/UDP at 2/s = 64 B/s per silent client (3.4).
- **Zone-in work skipped by a resume.** `Handle_Connect_OP_ZoneEntry` has 36 database lines (`awk 'NR>=1374 &&
  NR<=2002' zone/client_packet.cpp | grep -c -E "database\.|Repository::|QueryDatabase"` = 36), 32 of them in
  1416-1872. A1, A2 and C run none of them at attach; B runs none when the save sequence matches (zone-state.md 7.5);
  C runs the character load once per player while the zone loads, not at attach; only D runs them at attach.
- **Client reset work skipped.** The 109 reset-type lines of the `OP_ZoneServerInfo` handler (1.1) never run.

These are from reading the code and counting with grep. Hitch and freeze times have to be measured live (C5-4b,
C5-5, C5-6 tests), not assumed.

## 18. Slices

`Client` names the client change a slice needs ([client, needs approval]). Live tests run on the test server
192.0.2.10 with `playprobe` scripts under `utils/control/smoke/` (as `delivery.sh` / `.quest` do), driven from this
machine. **Every slice with a client change also runs a stock check on the stock test server hts-server
(192.0.2.11):** the client of that slice logs in, zones, idles past 2 s and past 60 s, and runs `droplink` and
`rebind`; its behaviour must equal the `content-feed` baseline: no hello is sent, the same link death at the same
time, and a 0x1443 sent by a test hook is ignored. Each client slice also has client unit tests that no resume state
is armed without both a granted bit 3 and an offer.

| # | Slice | Needs | Client |
|---|---|---|---|
| C5-0 | Probe verbs on the client tools branch, tools only: `resume status` (offer, token generation, targets, state), `rebind` (the zone session moves to a new local UDP port: NAT/Wi-Fi change), `silence N` (drop incoming datagrams on the zone session only for N s), `blackout N` (drop all zone traffic both ways, attempt sessions included, for N s), `stall N` (block the frame N s), `nocap resume` (leave bit 3 out of the hello), `hello` (send a raw resume hello: probe-only resume for C5-4a), `expect-no-zone-load`, spawn table dump with incarnations | - | tools |
| C5-1 | Numbers and packets: `common/hailstone_resume.h` (structs, `static_assert` sizes: hello 136, offer ≤ 250, move ≤ 250, accepted 24, refused ≤ 83, begin 24, end 20, token 96; kinds, reasons), bit 3, opcodes in `patch_RoF2.conf` / `emu_oplist.h`, rules, `hailstone_session` in `ServerZoneIncomingClient_Struct` (world draws it per world login, 5.2; world-ha.md W5-4a later stores it as the lease's `session_id`), the seven new hs-control permissions and their role grants (step5-plan.md 1.10; first user `POST resume/rotate`), `resume.key` load, token sign/verify | - | CR1 |
| C5-2 | Same-session resync: `Client::SendResync(reason, scope)` with its `CLIENT_CONNECTED` precondition, `SendResyncSpawns` (no own spawn, nearest first, all records inside the bracket), scopes 0-9, `#resync` GM command, the client request handler with its rate limit; the stock idle exit for bit-3 clients if the owner agrees (question 3; step5-plan.md 4.13) | C5-1 | CR2 |
| C5-3 | Offers and keepalive: offer after `CompleteConnect`, refresh, re-offer on backup change (one target until zone hosts), `Network:ZoneKeepaliveMS` | C5-1 | CR1 |
| C5-4a | Hello path, no attach: `RoF2::RegisterResume` (zone only) and world's close-by-name guard, the `ResumeAcceptor` branch in the zone main loop (no `Client` made), checks 5.4 in order with every refusal | C5-1, C5-3 | tools only (probe `hello`) |
| C5-4b | Same-host attach: case A1 with S5-15's `Client::AttachStream`, the held lost-link branch and case A2 (`Zone:ResumeHoldLinkDead`, the dead stream swapped for S5-15's `BufferedStream`), events skipped, `player.resume`, the answer burst; the A rows of the 7.4 inventory tested | C5-4a, C5-2, S5-15 | tools only (probe resumes) |
| C5-4c | Client resume engine and banner: CR3 against C5-4b's server | C5-4b | CR3 |
| C5-5 | Planned moves: `move` after the epoch change, fence, input forwarding and the session blob (8.2), held hellos, placeholders (S5-15) bound by case B, the B column of 7.4, abort before step 5, world's message hold and release, `ServerOP_HailstoneResumed`; this slice also carries zone-state's former S5-18 (the move signal and session blob wired to S5-17's move) | C5-4c; H5-5d, S5-16, S5-17 | CR4 |
| C5-6 | Crash takeover: reason 4 once heartbeats are missed, reason 3 with owner while they are not, case C and D, the C and D columns of 7.4, failover flag and scopes, resume-window expiry → link-dead logout | C5-5; S5-20 (takeover) | CR6 |
| C5-7 | AFK return: client-asked resync; hook for the performance work's AFK filter | C5-2 | CR5 |
| C5-8 | Metrics: per-zone counters (offers, hellos by flag, accepted by case, refused by reason, time from silence to `resync end` p50/p99, resync bytes, buffer overflows) to hs-control's dashboard; `hsctl cluster resume` (`GET cluster/resume`) | C5-4b | - |

In step5-plan.md each slice above that names a client change is split in two: the server slice keeps its id (C5-1,
C5-2, C5-3, C5-5, C5-6, C5-7) and the client change is its own slice with a `c` suffix (C5-1c = CR1, C5-2c = CR2,
C5-4c = CR3 already, C5-5c = CR4, C5-6c = CR6, C5-7c = CR5), built on hailstone-client branch `zone-resume` after
the owner's approval. The live tests above run when both halves are in.

### Tests per slice

| # | Unit (server `tests/`, client `tests/`) | Live on 192.0.2.10 (and the stock check on 192.0.2.11 for client slices) |
|---|---|---|
| C5-0 | client unit tests for each verb's parsing | each verb against today's server: `rebind`, `silence 200` and `blackout 200` end in today's link death (proves the tests detect it) |
| C5-1 | `tests/hailstone_resume_test.h`: every struct's size and offsets (refused ≤ 83 included); token sign/verify; a flipped bit, a wrong key id, an expired token, the previous key accepted, an unknown key refused; shared hex fixtures that the client's `resume_packets_test.cpp` decodes identically; client: no offer stored without bit 3 | `hailstone_session` is non-zero, the same across a zone change and new after a camp and login (its equality with the online lock's `session_id` is world-ha.md W5-4a's test, wave 2); `POST resume/rotate` is refused without `cluster.manage`; a probe with bit 3 sees it granted, a `nocap` probe does not; nothing else changes. Stock check on the stock host |
| C5-2 | bracket builder: begin/end order, scope bits per reason, rate limit, `SendResync` refuses a non-connected client; `SendResyncSpawns`: own spawn absent, nearest first, a far (> 600) and an illusion spawn sent before `end`; client: merge cases of 10.2 (same identity keeps incarnation and actor, different identity replaces, unseen removed at end, open bracket times out without sweep, nested begin) | `resync.quest`: a GM spawns an NPC while the probe is under `silence 10`, despawns another, moves a third, and one NPC stands 800 units away; `#resync` on the probe: the first appears, the second is gone, the third is at its new place, the far one is present and was never swept, the incarnations of untouched spawns are unchanged; a second client request within 30 s is dropped. Stock check on the stock host |
| C5-3 | offer encode; refresh timer; key reload | probe records an offer at zone-in and every 30 s with a rising generation; an idle probe receives a datagram at least every 500 ms (`resume status` shows the longest gap); idle bandwidth per client measured and written into this doc. Stock check on the stock host |
| C5-4a | checks 5.4 in order, table-driven (each reason); signature recognises a 136-byte hello and rejects 135; world registers no resume signature | probe `hello` with a valid, an expired, a tampered and a replayed token: accepted-ready / 2 / 1 / 6; a hello to world's port: no answer, no world `Client` in the log; 50 probes from this machine's one address say hello in the same second: none refused 7 |
| C5-4b | `AttachStream` swaps and closes; case A1 on a live `Client`; held branch: no `OnDisconnect`, no group removal, merc present; A2 attach; timer expiry runs the held parts in stock order; rule off: A2 refused 5; `EVENT_ENTER_ZONE` and `EVENT_CONNECT` not fired | `reconnect.sh` with a probe in a group with a merc, in combat with an NPC: `rebind` while idle → resumed within 3 s; `silence 5` → resumed (attempt at 2 s, case A1); `blackout 65`, `blackout 85` → resumed through A2: still in the group, merc present, no "has gone linkdead" line on the other group member, no `EVENT_DISCONNECT`; `blackout 95` → stock link death and the group message then; with the rule off, `blackout 70` → stock link death. Every resume: same spawn ids, `expect-no-zone-load`, NPC HP continuous, a quest counter on `EVENT_ENTER_ZONE` unchanged, `player.resume` once; a `nocap` probe gets today's behaviour; also re-runs zone-state.md S5-15's live part (a placeholder binds the probe and the player sees the resync) |
| C5-4c | client: rotation (one target → owner at once; backup first; a silent named owner dropped), the entry KeepAlive, an attempt with a hello sent waits for its answer, gap rules, window expiry | the C5-4b script with the real client instead of probe verbs; banner shown after 2 s. Stock check on the stock host |
| C5-5 | move ordering (move only after the epoch); forwarded input applied before new-session packets; blob encode within 4 KB; abort before step 5 resumes saving; buffered packets flushed before `begin` | two zone hosts on the test server; `move.sh`: two probes in a zone fighting, one moving an item between bags at the moment of the move, a tell and a parcel sent to it during the freeze: the move takes under 1 s (measured silence-to-end), the item move survives, the tell arrives once, the parcel exists once, no loading screen; **abort**: kill T during its load (before step 5): no `move` reaches the probes, P runs on, and a save made after the abort is in the DB; a `nocap` probe in the zone goes through a loading screen into the same zone on T at the same place (8.3 option d); repeat 50 moves back and forth with no desync (spawn dump equal on both probes and the server's `#resync` hash). Stock check on the stock host |
| C5-6 | B's answer by heartbeat age (3 with owner / 4 without); failover flag; case D position rule; D builds pet and bots, C does not duplicate them | `kill -9` the primary with ten probes from this machine's one address and three in combat, one looting at the kill: every probe's silence-start to `resync end` ≤ 3 s after the kill (measured), none refused 7, one pet per pet owner, the looted item exists exactly once (DB check), the loot window was closed; kill the new primary again within a minute (crash-loop path): fresh load, probes resume with `accepted` bit 1. Stock check on the stock host |
| C5-7 | request reasons and rate limit; client trigger thresholds | `stall 15` on the probe while a GM spawns and despawns NPCs: a request goes out and the spawn table matches the server's afterwards. Stock check on the stock host |
| C5-8 | counter increments per path | counters on the dashboard match the probe runs above |

Order: C5-0 and C5-1 first; C5-2, C5-3 and C5-4a-c need nothing from zone hosts and give same-host reconnects and the
AFK resync early. C5-5 follows the zone host and zone-state slices; C5-6 follows the takeover. step5-plan.md section 3
is the landing order.

### C5-1 notes (as built)

- **Where the session lives in world.** Each zone change is a new world connection (a new world `Client`), so world
  keeps `hailstone_session` in the account's `ClientListEntry` with the character id. `OP_EnterWorld` from character
  select draws a new one; a zoning `OP_EnterWorld` takes the CLE's when it was drawn for the same character. A zoning
  login whose CLE has none (world restarted since the login) draws a new one and logs "new (zoning, none kept)":
  its old tokens stop working; one whose CLE holds another character's logs "new (zoning, another character's kept)".
  The choice is the pure `hs::resume::DecideSession`, unit-tested in `hailstone_resume_test`. Keeping it over a world restart is W5-3/W5-4a's (the lease holds `session_id`).
  World logs `Hailstone session [S] for [name] character [id]: new|kept; caps [..]` and each zone logs
  `Hailstone session [S] for [name] at zone-in; caps [..], local [0|1]`: the live test reads these.
- **`hailstone_local`** is 1 when world gave the client the zone's local address (`ClientListEntry::IsLocalClient`,
  the rule of `world/client.cpp` around `GetCLocalAddress`). The zone keeps it (`Client::HailstoneLocal`) for C5-3's
  offer targets.
- **resume.key** is text, not binary: `format 1`, then `current <id> <created> <64 hex>` and `previous ...` lines
  (`common/hailstone/resume.h`). Key ids are 1-255 and count up, wrapping to 1. It sits at
  `<dir of control.secret_key_file>/resume.key`, written through a 0600 temporary file renamed into place; a broken
  file is never overwritten (hs-control refuses to start). hs-control makes it at start, checks its age at start and
  every hour and rotates it at 7 days (`kKeyRotateSeconds`), and on `POST resume/rotate` / `hsctl resume rotate`.
  Every rotation, the automatic one too (source `system`, admin name `hs-control`), writes a `resume.rotate` audit row.
  No control message tells the zones: `KeyRingFile::Refresh` (for C5-3) re-reads the file when its time, size or
  inode changed. Distribution to other machines is hs-node's (D5-4a).
- **The rules** are in `common/ruletypes.h` with the defaults of 3.3. `Network:ZoneKeepaliveMS` is C5-3's, not here.
- **Request classification** (`ClassifyRequest`): another magic or a wrong size is "not ours" (dropped). A hello
  (kind 1) is "not ours" unless it is format 1 at exactly 136 bytes: 5.4 step 1 wins over section 4 for hellos, since a
  hello comes from a sender not yet known and the zone must not answer strangers. A fence or resync request of another
  format, or an unknown kind, is "unknown" (reason 8, section 4).
- **`VerifyToken`** hands the token back only when its MAC verified (status Ok or Expired); for any other status the
  output is untouched, so the 5.4 step 4 per-character limit can only ever key on a genuine `character_id`.
- **Shared fixtures**: `tests/fixtures/hailstone_resume.txt` (hex per packet and a signed token, with the key bytes
  named in its header) is what the client's `resume_packets_test.cpp` (C5-1c) decodes. The token's MAC in it was
  computed independently (Python `hmac`) and the server test checks libsodium matches it.

### C5-3 notes (as built)

- **The keepalive is per stream, not the zone stream manager's** (a deviation from 3.3). `ReliableStreamConnection`
  has its own `keepalive_delay_ms` (0 = the manager's), reached through `EQStreamInterface::SetKeepaliveDelay` (the
  socket stream and the proxy act on it; a `BufferedStream` and test streams ignore it). The zone sets it to
  `Network:ZoneKeepaliveMS` with every offer it sends and never puts it back while the stream lives, also not when
  `World:HailstoneResume` is turned off: the client arms silence detection from the newest offer it holds (6) and
  nothing tells it to disarm, so with the stock 9 s keepalive an idle client would start resuming after 2 s. Turning
  the rule off therefore stops the offers at once, while each stream already offered keeps its short keepalive until
  it ends (the next zone change or logout); the first new stream is stock. CR3 must match: an offer arms detection
  only for the zone session it arrived on, and a new zone session starts unarmed. So only clients that hold an offer
  get the short keepalive (step5-plan.md 3.3, wave 5: "the 500 ms keepalive for bit-3 clients"); stock RoF2 clients
  and clients without bit 3 keep the stock 9 s; and a change of `Network:ZoneKeepaliveMS` reaches each client at its
  next offer (30 s at most) without rebuilding the stream manager.
  A connection's own delay is a ceiling on the gap: it sends on the last 16 ms tick that keeps the gap within the
  delay (`EQ::Net::KeepAliveDue`), where the manager's stays strictly past it as stock.
- **The keepalive is capped at half the silence.** With `World:HailstoneResume` on and `Network:ZoneKeepaliveMS` left
  at its stock 9000, a client holding an offer (2 s silence) would resume every time it idled. The zone uses
  `min(rule, Zone:ResumeSilenceMS / 2)` and logs a warning once; the range is 100-9000.
- **Generation**: counts up per offer and is seeded from the clock (`max(last + 1, unix seconds)`), so it keeps rising
  across zone changes in one play session (each zone-in is a new `Client`): a host's generation floor (5.4 step 7)
  never refuses a newer token. The token's `issuer` is the zone's port until zone hosts have ids.
- **Target** (one, role owner, until zone hosts): the zone's `localaddress` for a client world sees as local
  (`hailstone_local`), its `address` otherwise, each falling back to the other; the zone's port. No address: no offer,
  logged as an error.
- **When**: `HsResumeOffer::OnConnected` at the end of `CompleteConnect` arms a bit-3 client and sends the zone-in
  offer; `Client::Process` sends what is due (every `Zone:ResumeRefreshS`, counted from the last offer whatever its
  reason; a request at once). `HsResumeOffer::ReofferAll` (no caller until zone hosts change backups) and
  `#resync offer all` make one due at once for every armed client; `#resync offer` sends one now (reason gm), and is
  the path C5-4b's offer after `accepted` will take (`HsResumeOffer::Send(..., Accepted)`). Only `CompleteConnect`
  arms, and `Send` refuses a client not armed ("offers not armed"), so no offer goes out that would never be
  refreshed; the exception is reason `accepted`, whose offer arms the schedule (a resumed client stays on the refresh
  cycle). An offer that cannot be made (no key, rule off, not connected, a placeholder) is tried again after 5 s.
- **Key**: the zone reads `resume.key` beside hailstorm.json's `control.secret_key_file` (`EQEmuConfig::
  ControlSecretKeyFile`, default `hs-control/secret.key`), relative to the server folder, and looks at the file at
  most once a second (`KeyRingFile::Refresh`); a rotation by hs-control is picked up at the next offer and logged.
- **Logs**: one Info line per offer, `Resume offer to [name] (why): generation [G] key [K] expires [E] target
  [host:port] silence [..] window [..] refresh [..] keepalive [..] bytes [..]`; the live test reads the reasons from it.
- **Live test** `utils/hailstone_resume/smoke/offers.sh` changes both rules for the run and restores the values it read
  before (`MARIADB`) or was given (`RESTORE_RESUME`, `RESTORE_KEEPALIVE`), never the stock defaults; it refuses to
  run with neither.
- **Idle bandwidth** (measured by `offers.sh` on the test host at the wave 5 merge, qrg, 20 s idle): the longest gap between the
  zone's datagrams was 494-504 ms with the 500 ms keepalive (stock 9000 ms: 474-1684 ms in the same quiet zone, which
  sends other packets anyway); 7.8-9.4 datagrams/s reached the idle client, about 250-301 B/s counted at 32 bytes each.
  The keepalive's own share is the design's 64 B/s per idle client (3.4); the rest is the zone's ordinary traffic.

### C5-2 notes (as built)

- **Scopes** (`hs::resume::ResyncScopeFor`): planned move 0x6f (0-3, 5, 6; everything, 0x3ff, when the placeholder's
  buffer overflowed); failover, same-host reconnect and GM 0x3ff; AFK return and client asked 0x45 (spawns, objects,
  xtarget). Bits 7-9 were only in 10.1's table; they are now in 4.1 and `common/hailstone_resume.h`.
- **Precondition.** `SendResync` refuses (and logs; an error for a placeholder or an unconnected client) instead of
  asserting, so a caller's bug cannot take a live zone down. It also refuses a client without bit 3 and an empty scope.
- **One tick.** The bracket is sent whole in one call, not spread over ticks, so no spawn appears or goes inside it
  and the "every spawn alive at `end` was sent" guarantee holds without tracking. Spreading is left for when a burst
  measures too large.
- **Record order.** Spawns (`ShouldISpawnFor`, `Spawned`, not the own) and corpses, nearest first, ties by id; far
  (> 600) and illusion-race players as their own `OP_NewSpawn`, the rest in `OP_ZoneSpawns` (100 a packet; corpses
  always bulk). Worn armor follows all records (a zone-in interleaves it before its bulk packet goes out). Inside
  scope 0 the zone also sends `SendZonePVPUpdates` and `CheckSendBulkNpcPositions(true)` (the stock idle exit's NPC
  movement: a record places an NPC but does not walk it).
- **Inventory (4)** sends `Client::SendCharInventoryPacket`, the send-only part of `BulkSendInventoryItems`: the
  zone-in clean-up before it (trade-slot items moved into the bags and saved, no-rent removal, lore duplicates, slots
  not allowed) changes server state and would empty a trade or hand-in in progress, so a resync never runs it. The
  cursor's other items go as limbo packets as at zone-in: Hailstone's `OP_CharInventory` replaces the whole inventory
  (`Inventory::load`) and drops a limbo packet for an occupied cursor slot, so the client's cursor is not doubled.
- **Group and raid (7)** sends only the `CompleteConnect` packets addressed to this client (nothing broadcast). For a
  group that is the HP/mana/endurance of the in-zone members only (`:797`), never `Group::SendUpdate`: that builds a
  full window from the in-zone members and would drop members and a leader in other zones. The raid's group update
  is built from the raid's member names (every zone), so it stays;
  **pet (9)** sets the buttons from the pet's current state (order, stop, regroup, hold, greater hold, focus, spell
  hold, taunt) instead of the zone-in's reset.
- **Request handler.** Only for clients with bit 3. Kind 3 goes to `AskResync` (bit 3, then one per
  `Zone:ResumeRequestMinIntervalS`, the first always allowed; a drop is logged once per interval); an unknown kind or
  format gets refused reason 8; a hello or a fence on the live stream is dropped and logged (C5-4a, C5-5 own them).
- **`#resync [scope] [verbose] | ask [reason]`** (status 100): the GM's player target or the GM; `verbose` logs every
  record; `ask` runs the client-request path with its limit (the probe cannot send kind 3 before CR5). Answers start
  with "resync".
- **Idle exit** (owner answer 4.13): `HsResync::IdleExit` in `CheckAutoIdleAFK` sends reason 4 to a bit-3 client in
  place of `SyncWorldPositionsToClient`; any other client, or a refused resync, keeps the stock position sync. Only the
  idle exit changed; the trade-request syncs stay stock.
- **Live test** `utils/hailstone_resume/smoke/resync.sh` turns `World:HailstoneResume` on and off again around it.
  Without the client's merge (CR2, C5-2c) every record replaces its spawn, so the "untouched incarnations unchanged"
  check runs only with `CR2=1` (C5-2c re-runs the script). The design's `silence 10` cannot lose packets on a reliable
  stream (they are resent afterwards), so the script checks the server side directly: the zone's record lines
  (`#resync verbose`), the end's count and hash against the zone's, and the probe's table hash against `end`.

### C5-7 notes (as built)

- **Reasons.** Kind 3's `reason` (1 window back from minimized, 2 frame stalled, 3 inconsistency found) is for the
  log only: `hs::resume::ResyncAskReasonName`. Every reason is answered the same way, an unknown one too (logged as
  "unknown"), so a later client can add a reason without a server change; the rate limit is what protects the zone.
  The zone's lines are `Resync request from [NAME] (reason [N] <name>) allowed[ (idle: ended, the player is back) |
  (idle: stays idle until it moves)]` and `... dropped: one per [30] s, the next in [S] s`. `#resync ask [reason]`
  takes any number.
- **Client trigger** (CR5's, the record the client mirrors): `HAILSTONE_RESUME_ASK_MINIMIZED_MS` 300000 and
  `HAILSTONE_RESUME_ASK_STALL_MS` 10000 in `common/hailstone_resume.h`; `hs::resume::ResyncAskFor(minimized_ms,
  frame_ms)` gives the reason or 0, minimized first (a minimized window also draws slow frames). The server never
  checks them.
- **Idle.** An auto-idle client (`Character:EnableAutoAFK`) is sent no NPC movement (`MobMovementManager` skips idle
  clients) and no `OP_ClientUpdate` (`Client::QueuePacket` filters it), so a resync's position walk
  (`CheckSendBulkNpcPositions(true)`) sent nothing to a client that asked while idle, the usual case for a window back
  from minimized. Two parts, both new to 10.1 (a fix to C5-2):
  - An allowed ask of reason 1 (window back from minimized) or 2 (frame stalled) says the player is back
    (`hs::resume::AskEndsIdle`): before the bracket the zone ends idle as the stock idle exit does (`m_is_idle` off,
    "You are no longer idle.", `ResetAFKTimer`, which also ends auto AFK at the next position update as any action
    does). NPC movement then flows after the bracket as well, and the player's first step sends no second, reason-4
    resync (the idle exit fires only for an idle client). Idle comes back the stock way, after the idle time without
    moving.
  - Any other resync sent to a client that is still idle (reason 3, an unknown reason, `#resync` of an idle player):
    `SendResync` lifts the idle filter for its bracket only, so the bracket carries the NPCs' movement, and puts it
    back after. Such a client stays idle until it moves, and the stock idle exit then sends reason 4: the movement
    withheld since the bracket makes that second resync worth its cost. (Stock `SyncWorldPositionsToClient(true)`
    ends idle; reason 3 is the client's own check, not a sign the player is back, so it does not.)
- **AFK return hook.** `HsResync::AfkReturn(client, AfkReturnFrom)` is the one server-initiated AFK return (reason 4,
  scope 0x45): `IdleExit` is `AfkReturn(c, IdleExit)`, and the performance work's interest filter calls
  `AfkReturn(c, InterestFilter)` when it stops filtering a client (false: no bit 3 or refused, the caller keeps its
  stock fallback). It logs `AFK return for [NAME] (<from>): resync [N] sent`. No other AFK path needed it: `/afk` and
  auto AFK filter nothing (only idle does), so their end sends nothing new.
- **Live test** `utils/hailstone_resume/smoke/afk_stall.sh` (`afk_stall.quest`, `afk_idle_ask.quest`). The GM's
  despawn and spawn leave in the frame just before `stall 15`, so the zone makes them while the probe's frame is
  blocked (a second login is not needed). playprobe's `stall` blocks the frame, not the session, so the GM's own spawn
  and despawn packets also arrive and are applied after the stall: the table after the stall only shows agreement with
  the zone. The repair check needs the client's merge (`CR2=1`, after C5-2c): once the request interval has passed,
  `resume inject-resync swept` empties the probe's table, `#resync ask 3` asks again, and StallNew must come back
  from the zone's records alone (StallGone must not), with the merge agreeing with `end`. The probe sends kind 3 only
  once CR5 is in (C5-7c): until then (`CR5=0`, the default) `#resync ask 2` right after each stall stands in and takes
  the same zone path; C5-7c re-runs it with `CR5=1`. The minimized trigger cannot be driven by the probe; the idle
  login uses `#resync ask 1` (ends idle) and then `#resync ask 3` (stays idle, then the idle exit).

### C5-4a notes (as built)

- **"Accepted-ready".** C5-4a attaches nothing. A hello that passes all seven checks is answered with `accepted`
  (flags: bit 3 same host for cases A1/A2; `player_id` the Client's entity id; `resync_id` 0, and no resync follows),
  the generation floor is raised as on a real accept, and the new stream is closed. No client acts on `accepted` before
  CR3 (C5-4c, after C5-4b), so this is only seen by the probe's `hello`. C5-4b replaces the answer with the attach and
  the burst of 7.5 at the one place it is sent (`HsResumeAcceptor::Answer`).
- **Steps 5 and 6 are callbacks** (`HelloGate::ZoneFn`, `CharFn`), so the order stays in one place while later slices
  widen them. Before zone hosts the zone booted in this process is the owner (no epoch until S5-13, no background
  load, so never reason 4, and reason 3 without an endpoint). Step 6 finds the character's `Client` with the token's
  session: a live one is case A1; a placeholder (S5-15) is accepted as "placeholder" (B and C are C5-5's and C5-6's);
  one that went link dead the stock way, or a placeholder whose wait ran out, is reason 5 until C5-4b holds the
  lost-link branch (A2). No fresh-load case yet (D is C5-6's).
- **Rate limits** are fixed one-second windows (per source address before the MAC, per character after it). A dropped
  stranger (step 1) is not counted. The per-address refusal asks for a retry after 1000 ms (its window), the
  per-character one after 500 ms (5.4).
- **The floor** is per character in the acceptor (one per zone process, so one per host later). A floor is forgotten
  `kFloorSlackS` (60 s) after the latest expiry of any token it could refuse (`max(token expiry, now + lifetime)`), since
  generations rise with issue time.
- **Streams.** The identifier now says which signature a stream matched (`PopIdentified(&patch_name)`). The acceptor
  holds a resume stream until its hello comes (2 s at most), answers, keeps it 1 s for the reliable layer's resends,
  then closes it; at process exit it deletes held streams without closing them (the stream manager may already be
  gone). That lifecycle and the main loop's branch (`Route`: only a resume patch is taken, every other stream gets
  its `Client` as before) are `hs::resume::HelloStreams` in `common/hailstone/resume_hello.h`, which
  `HsResumeAcceptor` wraps, so the unit test `StreamsTest` drives it with a fake stream: no hello closed after 2 s,
  one answer queued before the close and the close 1 s after it, nothing answered twice, a gone far end closed at once,
  each stream closed and deleted exactly once, held streams deleted unclosed at exit. The signature's length test is `EQStreamInterface::MatchFirstPacket`, the stock rule factored out (a packet
  with no payload still matches any length, as stock), so the 136/135 test needs no socket.
- **Logs.** The zone logs `Resume stream from [ip]:[port]` when one is identified and one line per hello:
  `Resume hello from [ip:port] attempt [n] flags [..]: refused [R] (name) at step [S] retry [..]: detail; character ..
  generation .. ip count [..]`, or `... accepted-ready case [A1] ..., floor now [G+1] ...`; world logs `Closed a resume
  stream` if one were ever identified there. `hello.sh` reads these.
- **Live test** `utils/hailstone_resume/smoke/hello.sh` (rules changed and restored as `offers.sh` does). The 50-probe
  check needs LOAD's accounts (`BOTS_FILE`, 50 of them: `LOAD_COUNT=50 utils/world_ha/load_setup.sh all`); the probes
  cannot wait for a shared moment, so their hellos are spread by their logins, and the script prints the most hellos
  the zone counted from the address in one second. The per-address guard at 500 is covered by the unit test (50 from
  one address in one second pass).

### C5-4b notes (as built)

- **The hold** (`Client::HoldLinkDeadForResume`, called by `Client::Process` where the stock lost-link branch would
  run, and after the packet loop for a stream that died during it). `hs::resume::DecideHold` decides, in this order:
  `Zone:ResumeHoldLinkDead`, bit 3, at least one offer sent (the client is armed), a play session, `CLIENT_CONNECTED`,
  not already on a buffer (a placeholder's wait governs it), not zoning (`bZoning`), not logging out (`instalog`: a
  finished camp), and at least 1 s of window left. The window is `Zone:ClientLinkdeadMS` counted from the client's last
  datagram (`EQStreamInterface::MsSinceLastRecv`, new: the connection's `m_last_recv`), so a stream that went stale
  after 60 s is held 30 s and the whole resume window stays 90 s from the first silence; a stream the client closed is
  held the full 90 s. Held: the stream is swapped for S5-15's `BufferedStream` (`HoldOnBuffer`, no placeholder wait:
  the link-dead timer governs), the link-dead timer runs the window, `AI_Start(CLIENT_LD_TIMEOUT)` (the LD AI), the
  `Linkdead` appearance, the expedition's link-dead status. The client stays `CLIENT_CONNECTED` so what the zone sends it
  is buffered; **`Client::IsLD()` is true while held** (a deviation in form: the design says only "LD AI"), so the LD
  AI fights, the who list and quests (`IsLD`) see a link-dead player, and new aggro skips it, as for a stock link death.
  Refusals of a client with bit 3 are logged (`Resume hold for [NAME] (stream lost): not held, <why>`); a client
  without bit 3 logs nothing new.
- **The hold runs out** (`Client::ProcessResumeHold`, before the link-dead timer's stock logout in `Process`): when the
  window ends, or the player finishes a camp or zones while held, the held parts run in the stock order:
  `LinkDeadGroupPart()` (LinkDead's first part, split out: the group's "has gone linkdead", out of group and raid), then
  `OnDisconnect(true)` (merc, raid, trade, auras, `EVENT_DISCONNECT`, `Disconnect()`); then the timer is triggered and
  the stock link-dead logout runs in the same tick. Stock fires `EVENT_DISCONNECT` twice over a link death (in
  `OnDisconnect`, then in the logout); so does a hold that runs out, at its end instead of at the stream's death. A GM
  above `GMAdmin`, whom stock removes at once on a lost link, is held like anyone else and removed when the hold runs out.
- **The attach** (`HsResumeAcceptor::Answer` → `Client::AttachResume`). For a hello that passes every check as A1 or
  A2 the acceptor attaches its stream (`HelloStreams`' answer callback now returns whether it took the stream: a taken
  stream is never closed or deleted by the acceptor, and the packets after the hello stay in it for the `Client`). The
  burst of 7.5: `accepted` (same host, the entity id, and the resync id that follows, `hs::resume::NextResyncId`, which
  `SendResync` now uses too), queued as `AttachStream`'s `before_flush`; the buffer (A2); for A2 the hold undone
  (`IsLD` false first, then `AI_Stop`, which sends the `Linkdead` appearance 0, the timer disabled, the expedition
  status online); `SendResync` reason 3 with every scope (0x3ff); `HsResumeOffer::Send(..., Accepted)`; then the hook
  `player.resume` (extra_data the kind, 3; data "reconnect"). A1 closes the old stream (`AttachStream`). An attach whose
  case changed between the gate and the attach (the stock branch ran in between) is answered `refused` 5, and the
  floor the gate raised stays (the token is spent; the client takes the stock path). A placeholder (B, C) is still
  answered "accepted-ready" (resync 0, nothing attached) until C5-5 and C5-6.
- **7.4's A column** (each row a test or a reason): nothing of `Handle_Connect_OP_ZoneEntry` or `CompleteConnect` runs
  at an attach, because the attach is not a zone-in: the Client is already `CLIENT_CONNECTED`, and `CompleteConnect` is
  reached only from the connecting opcodes; it now also refuses (logs an error) for a Client that has attached, so its
  events can never fire twice. The "resync" rows are scope 0x3ff (`tests:client-resume-attach` checks the scope and the
  order); the "skip" rows are checked live by `reconnect_player.lua`'s counts (no `EVENT_ENTER_ZONE`, `EVENT_CONNECT`
  or `EVENT_DISCONNECT` for a resumed player) and by the zone's log (no "New client" for a resume stream, no database
  work on the attach path: `AttachResume` makes no query). World is not told (7.6: `ServerOP_HailstoneResumed` is for B,
  C and D).
- **`#resync hold`** (status 100, test servers only: `ZoneState:AllowFaultCommands`): holds the player (the GM's player
  target, or the GM) as a lost link would, but parks its live stream instead of closing it (`HoldOnBuffer(..., keep_old)`;
  the parked stream is closed at the attach, when the hold runs out, or with the Client). It is how a probe without
  the resume engine (before CR3) reaches case A2 and S5-15's buffer: its own answer is the first packet the buffer keeps.
- **Live test** `utils/hailstone_resume/smoke/reconnect.sh` (with `reconnect_*.quest`, `reconnect_player.lua` and
  `reconnect_script{,_off}.sql`). C5-0's probe has no resume engine: an accepted hello moves its Client to the hello's
  session and the zone closes its game session, which ends the probe's run. So the design's table (rebind, silence 5,
  blackout 65/85/95 resumed) needs CR3 and runs as part `engine` with `ENGINE=1` after C5-4c; until then the parts are
  A1 by `hello` in a group (the other member watches the hold and its end), A2 by `#resync hold` then `hello`
  (S5-15's live part), a 70 s blackout (the hold's window from the last datagram), the rule off, and a `nocap` probe.
  The merc check needs a merc hired by hand (the hold and attach lines say `merc [yes|no]`). `hello.sh` (C5-4a) is
  changed to match: its valid hello now attaches, so it comes last, and the replay refusal (6), which needs a second
  hello after an accepted one, is left to the unit test and C5-4c.
- **Review fixes.** (1) The short keepalive belongs to the Client, not to an offer: `SetStreamKeepalive` keeps its
  value and `AttachStream` gives it to the new stream, so an attach that sends no fresh offer (`World:HailstoneResume`
  off, no key) still leaves the armed client on the 500 ms keepalive (C5-3's rule). (2) The A2 attach stops the AI only
  when no Fear or Charm is on, as the spell fades do; otherwise that spell's fade hands control back. (3) Two stock
  paths would end a hold early because `IsLD()` is true while held: the fear fade's `AI_Stop` (Save and Disconnect for
  an `IsLD` client) and the LD AI's idle drop in `Mob::AI_Process` (`Disconnect()` `CLIENT_LD_TIMEOUT`, 30 s, after
  `AI_Start` when not fighting, which would have cut a closed stream's 90 s hold to 30 s). Both skip a held client; the
  hold's link-dead timer governs. (4) `tests:client-resume-attach` now also covers the keepalive with the rule off (A1,
  A2), fear at the attach and a fear fade while held, and the run-out path (`ProcessResumeHold` once, the parked stream
  closed, the timer due), with a test seam in place of `OnDisconnect(true)`, which writes the ingame flag.
  `Client::Process`'s order (the hold before the stock branch, the logout after the run-out) stays `reconnect.sh`'s.

### C5-8 notes (as built)

- **What is counted** (`hs::resume::Metrics`, one set per zone thread, `HsResumeMetrics::Get()`; counted from the
  zone's boot and never reset while it runs: `Zone::Bootup` zeroes them and sets `since`, and `Zone::Shutdown` sends
  world an unloaded report (`{"op": "resume.metrics", "unloaded": true}`, world drops that zone server's entry) and
  zeroes them, so a thread that boots another zone (the old process mode with `Zone:KillProcessOnDynamicShutdown`
  false) never reports the previous zone's counts under the new zone's name): offers by reason (zone-in, refresh, backup changed, accepted, gm) when queued; hellos
  that passed step 1, per flag bit and "none", and the step-1 drops apart (`dropped`, not in the total); accepted by
  case (A1, A2, placeholder, D: an attach, or a placeholder's accepted-ready until C5-5); every `refused` packet by
  reason (a hello's, an attach that lost its case, and reason 8 on a live stream); resync brackets by reason, with
  their spawn records and bytes; holds started and holds that ran out; BufferedStream overflows and trims; and the
  time from silence to `resync end` for each attach. Values outside the known ranges count under "other".
  Beyond the design's list: hellos dropped at step 1, holds, buffer trims and resync records (cheap, and the live test
  needs the holds).
- **Resync bytes** are the application bytes (payload and the 2-byte opcode, before the stream's encoding and
  compression) that `Client::QueuePacket` and `FastQueuePacket` hand the stream between `begin` and `end`, both
  included. A packet the idle or channel filters drop is not counted.
- **Silence to resync end** runs from the client's last datagram on the old stream (A1: `MsSinceLastRecv` at the
  attach; A2: kept when the hold started) to the bracket's `end`. When the hello says it was sent on silence (flag bit
  1), the start is moved to at least `Zone:ResumeSilenceMS` before the attach (`hs::resume::SilenceStartMs`): with
  only the server-to-client direction lost the client keeps sending on the old stream, so the inbound time alone
  would show the bracket's time and leave out the outage the player saw. The hello carries no silence duration of
  its own (4.2); the offer's silence is the floor the client waited. Beyond that floor the sample is inbound silence. It is a histogram with fixed upper bounds (25 ms
  ... 90 s, and past 90 s), so zones add up; p50 and p99 are the bound of the bucket where the rank falls, cut to the
  largest sample and raised to the smallest, so one sample reads back exactly. The report also carries count, min,
  max, mean and the buckets.
- **Transport (a deviation in form).** Zone hosts' `metrics` op to hs-control (zone-hosts.md 6.1) is H5-6's, not built
  yet. Until then each zone reports to world over the HsCluster link (op `resume.metrics`, zone to world): after a
  change, at most every 5 s (`kMetricsIntervalMs`), at least every 30 s without one (`kMetricsHeartbeatMs`), and
  again after each accepted `world.hello` (a new world keeps nothing). A zone sends them only to a world whose
  `world.hello` carries `"resume_metrics": true`, so a zone of a newer build under an older world (a hot patch) sends
  nothing that world would warn about. World keeps the last report per zone server (`hs::resume::ReportStore`;
  dropped when the zone server goes or its zone unloads) and answers hs-control's `resume.metrics` request
  (HsControl link) with all of them. hs-control's `GET cluster/resume[?zone=Z]` (cluster.read) asks world and answers
  each zone's counters with `since`, `at`, `received`, `age_s`, and their sum (`hs::resume::ClusterResume`). `age_s`
  is world's time since it received the report, on world's clock alone (no zone host's clock in it); with the 30 s
  heartbeat an age past about 35 s means the zone's reports stopped. 400 for a zone that is not a short name, 503
  without world or when it does not answer, 502 when world refuses (a world built before C5-8 answers unknown op);
  the mapping is `ClusterResumePrecheck`/`ClusterResumeReply`, unit-tested. H5-6 sends the same block per zone in the host's `metrics`, and
  `GET cluster/resume` then reads the hosts' reports instead of world's.
- **Shown** by `hsctl cluster resume [--zone Z] [--json]` (a line per zone, the sum, and the sum by reason, flag and
  case) and a Resume table on the GUI's Status page for roles with cluster.read.
- **Live test** `utils/hailstone_resume/smoke/metrics.sh` (with `metrics.quest`): a GM probe walks offers, two refused
  hellos, a GM and a client-asked resync, `#resync hold` and an A2 attach, then its lost link is held until the hold
  runs out; each counter's increase between two `GET cluster/resume` must equal what the zones' log lines count over
  the same window, and reach the run's own minimums.

### C5-5 notes (as built)

- **Which way a player leaves** is decided once, while the source takes the final (`hs::resume::move::ChooseMoveOut`,
  in this order: bit 3, `World:HailstoneResume`, an offer went out, a play session, in the zone on a live stream, a
  resume key, the target's endpoint known). A seamless player's session blob is format 2: the format 1 fields (S5-16's
  17 bytes) and its move slot (the zone-in's authorisation, entity id, lease token, the move token's generation, the
  client's address and version). Every other player's blob stays format 1 and gets S5-17's decoy move (8.3 d).
- **`move`** goes at the move-out (after the target's commit) with a fresh token flagged for a move, signed with the
  ring's current key; its one target is the target host's resume endpoint (the state link's port, UDP) at the address
  hs-control's plan gives for clients (`client_address`, `client_local_address`; the hosts' own addresses when an
  older hs-control sends none). **Deviation:** no backup target yet (the "host that would take over" is C5-6's).
  `deadline_s` is `ZoneState:ResumeWaitSeconds`; flags `REBALANCE`. If `move` cannot be built after the slot went
  out, the player gets the decoy move and a cancel chunk (flag 16) lets the target's placeholder go.
- **Forwarding.** The held source reads each seamless player's old stream every frozen tick: position updates are
  left out, a fence naming the move ends it, other requests are left; the rest goes to the target as session chunks
  (frame kind 6: character, sequence, flags last/fence/timed out/gone/cancel, the chat lines left out, then the emu
  opcode's name and the bytes per packet), a chunk per pass with input, the last one at the fence, after 3 s, or when
  the client went. Over 4 KB queued the oldest chat goes first (logged); nothing else is dropped. **Deviation:** the
  queued input rides in chunks only (none in the blob: the zone is frozen from step 1, and the client sends nothing
  that runs until it sees `move`, so the final has none to carry). Opcodes travel **by name** (`OpcodeNames`), not by
  emu number: a release that inserts an opcode in `emu_oplist.h` shifts every later number, and the two hosts of a
  move may run different builds (a hot patch, wave 15's rolling restarts). A name the target's build does not know
  decodes to 0 and that packet is left out (counted in the chunk and the attach line, logged); the rest run. The
  packets are the emu structs after the client patch's decode, so a release that changes such a struct's layout for
  an opcode it keeps must not forward that opcode (none so far).
- **The old session** is let go (the lease retired, no save, no release; the stop's teardown hands the client off) when
  the client closes it or 30 s after its last chunk. The source counts a seamless player as gone at its last chunk, so
  its hold ends `SourceHoldSeconds` after the commit as for decoy players.
- **Placeholders** are built after the commit, on the target's first running ticks, not at the load (the freeze budget
  is the load's): `Client::MakePlaceholder`, the player's old entity id claimed from the free queue (the load cools it
  for exactly this), world's authorisation rebuilt from the slot (`Zone::AddAuth`), then the stock zone-in
  (`Handle_Connect_OP_ZoneEntry`, the lease acquired with the source's token as the one it replaces: a ghost
  hand-over across hosts, so no `MoveLeases` and no transit), quietly (`m_hs_move_build`; 7.4's column B, row by row
  below). When the load reaches `ZoneInfoSent` the connect completes at once (`UpdateWho` moves world's client list
  entry), the zone-in's packets are dropped from the buffer, and the player arrives as a resume (S5-16's record,
  session blob, companions; S5-17's parked hate and messages). Its spawn then goes to the zone's clients that lack it
  (`HsMoveSendSpawn`, `SpawnGoesTo`): every client that zoned in while it loaded (a loading-screen player of this move,
  a later zone-in), whose spawn list left it out because it was not spawned yet; not to a placeholder still waiting
  (its attach resyncs) nor to a seamless co-mover of the same move when the id was kept (its client has the spawn from
  the source). Its forwarded input then runs through `HandlePacket` in order, as chunks come.
- **7.4, column B, as built** (`client_packet.cpp`, gated on `m_hs_move_build`). Skipped: entering messages,
  `EVENT_ENTER_ZONE`, the first-login block, `CanEnterZone`, `DoItemEnterZone` (item zone-in and equip scripts),
  `LoadAuras` (auras are carried, S5-6), `Bot::LoadAndSpawnAllZonedBots` (bots are carried and made or updated at the
  arrival, `PlanArrival`), `MakePoweredPet` (the pet is carried; `m_petinfo.SpellID` cleared, the save rewrites it from
  the live pet; at the arrival it is made again with its saved entity id when that is free, with no spawn packet to
  the placeholder's own client, its spawn sent only where `SpawnGoesTo` says: wave 15), the group's `SendLeadershipAAUpdate`, the guild bank, findable NPCs, the guild block's world messages
  (`SendGuildMemberUpdateToWorld`, the tribute opt-in toggle, the trophy tribute request) and packets, the dynamic zone
  updates, the adventure request, the zone-in's own `PlayerArrived(kZoneIn)`/`Arrived` (the build arrives as a resume
  instead). Built (state, its packets dropped with the buffer): every DB load of `FinishZoneEntry` (a carried record
  applied at the arrival wins), bot owner options, `LoadPetInfo` (the suspended minion), `DoGuildTributeUpdate` (the
  guild tribute item is inventory state), `LoadCharacterDisciplines`, task state, flags, currencies. Kept on purpose:
  `RequestTellQueue` (world hands each queued tell out once; its answer comes after the build and reaches the client
  from the buffer, nothing doubles). The packet-only rows (resync rows, inventory packets, membership, profile) run
  into the buffer and are dropped by its `Reset`. Not checked by a unit test (the zone-in needs the DB): the live
  test's 50 moves with `expect-spawns-kept` cover the rows a player sees. **Deviation:** world's own hold of
  character messages (7.6) is S5-17's forward-and-park (a tell during the freeze is kept until the placeholder is
  built and reaches the client from its buffer); the placeholder's arrival ends the park.
- **The hello** for a placeholder (or for an arrival whose placeholder is not made yet) is held, its stream the
  acceptor's, until the placeholder is built and its input up to the fence has run (`ArrivalGate`: the last chunk, or
  the commit + 3 s + 1 s), at most 3 s; a built placeholder then attaches anyway (later chunks are dropped and logged),
  one not built is refused 4 (retry 500 ms) with the generation floor put back (`HelloGate::Undo`), so the client's
  next hello with the same token passes. A placeholder that failed for good (its build refused, its zone-in kicked or
  its lease refused) or was cancelled refuses at once with 5 (not here), no retry (`RefusalFor(Over)`), whether the
  hello is new or held, so the client takes its fallback now instead of retrying until the arrival is forgotten. The attach is `AttachResume` with case B's plan: `accepted` (no same-host
  flag, the placeholder's entity id), the buffer, the planned move's resync (reason 1, its scope; every scope after an
  overflow), a fresh offer, `player.resume {move}`; then `ServerOP_HailstoneResumed` to world, which logs where its
  client list entry is. A placeholder nobody attaches goes link dead after `ZoneState:ResumeWaitSeconds` (S5-15).
- **Abort before step 5** needs nothing new: the slots are only read after the commit, so no `move` goes out.
- **Not done here:** the backup target in `move`; a placeholder for a player whose client never had bit 3 (decoy as
  before); the design's two-probe fight, bag move and parcel checks in `move.sh` (one GM account may log in on the
  test server: the script runs one GM through 50 seamless moves with a tell in the first, an abort, and a `--nocap`
  client's loading-screen move); the silence-to-end measurement is in the zone's attach line and `GET cluster/resume`,
  not asserted by the script.
- **Live test** (integrator): `HSCTL=... PLAYPROBE=... EQ_GAME_DIR=... utils/hailstone_resume/smoke/move.sh
  HOST[:PORT] USER PASS CHAR` with optional `HOST_LOGS` (see the script's header); the zone hosts log "Resume move to
  [C]", "[C] sent its fence", "the placeholder of [C] is built", "attached case [B] seamless move" per move.

## 19. Questions for the owner

1. **Approve the client changes CR1-CR6 and the probe verbs (C5-0)** on a new client branch `zone-resume` from
   `content-feed`? All are gated on world granting bit 3, so stock EQEmu servers see no difference, and every client
   slice is checked on the stock test server (192.0.2.11). Recommendation: approve, in slice order (CR1 and CR2
   first; CR2 is useful on its own for AFK return).
2. **Use resume for ordinary dropped links on the same host (C5-4a-c), before zone hosts exist?** It changes Hailstone Server's
   behaviour for Hailstone clients: a Wi-Fi change or a few seconds' outage resumes instead of a link death and a camp
   to character select. Recommendation: yes; it is the cheapest slice that proves the whole client path, and players
   gain from it at once.
3. **What the player sees.** Recommendation: planned moves silent unless they pass 1.5 s; after 2 s of silence a
   small "Reconnecting to the zone..." banner over the HUD, no loading screen; a chat line only when the resume fails.
   On a failover: the cast in progress is cancelled, loot and trade windows close, a merchant window stays unless the
   server ends it (as zone-state carries it). `/camp` during a gap is held until the gap ends. For clients with
   resume, the stock idle exit sends a full spawn resync instead of positions only (spawns that came and went while
   idle appear and vanish).
4. **Actions during a gap: refuse or queue?** Recommendation: refuse state-changing actions (inventory, loot, trade,
   merchant, casting, zoning) with a system line and queue only chat. Queueing them would replay an action against a
   state the player never saw after a failover; the gap is under a second for planned moves, so refusing costs little.
5. **Position after a fresh load (the snapshot was thrown away after a second crash).** The DB position can be 30-60 s
   old. Recommendation: use the client's reported position only if it is within the movement budget of the DB
   position for the time since that save; otherwise the DB position. Taking the client's word always would be a
   teleport exploit.
6. **Bind the token to the client's IP?** Recommendation: no. Binding would break the NAT rebinding and Wi-Fi cases
   that the same-host reconnect is meant to fix, and the token is already short-lived, signed and bound to character,
   session and zone.
7. **Silence threshold and keepalive.** Recommendation: 2 s silence with a 500 ms server keepalive, both server rules
   sent in the offer, so they can be tuned without a client update. A lower threshold detects crashes sooner but
   turns more server stalls into resumes; with today's synchronous database calls on the zone thread (plan,
   "Threading model") stalls over 2 s are possible until the database queue lands; on the same host they end as a
   harmless case A1 stream swap (6.1 step 4).
8. **When to turn `World:HailstoneResume` on, and key rotation.** Recommendation: keep it off by default; turn it on
   for Hailstone Server once C5-4c has passed its live tests on the test host and its stock check on the stock host. Rotate `resume.key` every
   7 days and on `hsctl resume rotate` (tokens live 120 s, so rotation is invisible to players).
9. **Hold the link death while a resume is possible?** When a resumable client's stream dies (60 s without data) the
   server can either run today's link-death steps at once (the group hears "has gone linkdead", the player leaves the
   group, the merc is depopped, quests get `EVENT_DISCONNECT`), so a resume between 60 and 90 s is refused and ends in
   a link death; or hold those steps until the 90 s window passes, showing only the `Linkdead` appearance and LD AI
   meanwhile. Recommendation: hold (`Zone:ResumeHoldLinkDead` on). A resume then never leaves the player out of the
   group or without a merc, and other players hear "has gone linkdead" only when the player really is gone, up to
   90 s later than today.
10. **Clients without resume in a planned move.** A plain same-zone zone change cannot move them, but zone-state.md
    7.6's decoy-zone change can, with a loading screen (8.3 option d). Recommendation: use 7.6 for them in every
    planned move, and raise `HAILSTONE_MIN_CLIENT_PROTOCOL` once CR3 and CR4 ship so every client on Hailstone Server can
    resume seamlessly. (Merged into step5-plan.md section 4.)
