# Runbook: the floating control address (keepalived) and the world leader

Slice W5-10 (world-ha.md 11.1, hot-patch-ops.md 10.3). For two or more control machines: one VRRP address for world,
login and UCS that follows whichever machine's world holds the leader lock. **Not live-tested yet**: it needs a second
machine (step5-plan.md section 5, item 11; the test is D5-15). On one machine (the test server today) none of this is
needed: both worlds run in the one control container and players use the machine's own address (world-ha.md 11.2).

## 1. How it works

- Each control machine runs world (leader or standby), login, UCS and hs-control under hs-node, and keepalived.
- keepalived runs the track script `hs-leader-check` every second. It runs `hs-node leader-check world`, which reads
  the `hs_holders` world rows from the player DB and exits:

  | Code | Meaning | What to look at |
  |---|---|---|
  | 0 | a world of this machine leads: role 1, heartbeat under 3 s old (DB clock), its process alive where `/proc` can see it | nothing |
  | 1 | this machine's worlds are standbys (or demoted, role 0) | normal on every machine but the leader's |
  | 2 | bad arguments | `HS_LEADER_CHECK_ARGS` in `leader-check.env` |
  | 3 | a world of this machine says leader, but its heartbeat is 3 s old or more, or its process is gone | a frozen or killed leader; the standby takes over within about 8 s (world-ha.md 3.4) |
  | 4 | no world row for this machine | `--machine` does not match what world writes (`hostname` inside the control container); world never started |
  | 5 | cannot check: no `eqemu_config.json`, the player DB unreachable (1 s timeouts), the query failed | the DB, the `--db` address, the `--server` folder |
  | 124 | the check took longer than `HS_LEADER_CHECK_TIMEOUT` (2 s) | a hung `docker exec` or DB |

- keepalived: `state BACKUP` and `nopreempt` everywhere, `interval 1`, `fall 2`, `rise 1`, `init_fail`. Two failed
  checks put the instance in FAULT and the address is released; the machine whose check passes becomes MASTER. A
  machine that boots or recovers never takes the address before its world leads.
- Expected timings with two machines (the only setup this runbook is for), counted from the failure:
  - **The standby on the other machine takes the lock after about 8-9 s, whatever failed** (a world crash, a frozen
    world, a dead or cut-off machine). It holds back while the old leader's row heartbeated within `kill_after_ms`
    (8 s): it can skip that wait only when `/proc` on its own machine shows the old process gone, and the old leader
    runs on the other machine (world-ha.md 3.4, `Watchdog::LiveLeaderBlocks`). World-ha.md 12 row 1's "within 1 s"
    holds only for a standby on the same machine.
  - Its check passes within about 1 s of that (the row says role 1 with a fresh heartbeat).
  - keepalived then moves the address after about 3.6 s more: the new machine was in FAULT (`init_fail`, failing
    checks), so the old machine's priority-0 advert, sent when its check failed (1-2 s after the crash), reached a
    machine that ignored it. Once the check passes, the machine goes FAULT -> BACKUP and waits the full
    `master_down_interval` (3 x `advert_int` plus the skew, about 3.6 s at `advert_int 1`) before it becomes MASTER.
  - So the address moves about **12-14 s** after the failure, and world answers on it once its warm boot ends (the
    takeover boot time, world-ha.md 13). The old machine releases the address 1-2 s after its check starts failing
    (`fall 2`), so for about 10-12 s no machine holds it. Clients and zones that reach a standby, or nothing, retry.
  - **D5-15's target (the address moves and login and world answer on it within 10 s) cannot be met as designed**:
    the 8 s wait alone takes most of it. Ways to get closer, to try in D5-15: a shorter `advert_int` (0.2-0.5 s,
    needs `vrrp_version 3` on every machine; `master_down_interval` falls to about 1 s), and a lower `kill_after_ms`
    (it must stay above `fence_ms`, world-ha.md 13).

## 2. Two ways to run keepalived

| | A: on the host (recommended to start with) | B: a container in the control stack |
|---|---|---|
| keepalived | the distribution's package (`apt-get install keepalived`) | `compose-keepalived.yml`: host network, `NET_ADMIN`; its own pid namespace |
| the check runs | inside the control container: `docker exec <container> /server/bin/hs-node leader-check world` | beside keepalived, with hs-node and `eqemu_config.json` mounted read-only |
| `leader-check.env` | `HS_CONTROL_CONTAINER=<control container>` | `HS_CONTROL_CONTAINER=` (empty), `HS_LEADER_CHECK_ARGS=--machine <control hostname> --proc off --db <DB LAN address:port>` |
| a leftover address | `hs-vip-cleanup.conf` (systemd drop-in) removes it before keepalived starts | the container's command removes it before keepalived starts |
| cost | one `docker exec` per second (tens of ms) | none extra; needs an image with keepalived and iproute2 (none exists yet) |
| not verified | - | everything: **do not use it before D5-15 has tried it** (host networking on Docker 29, the image) |

Way B must not share the control container's pid namespace (`pid: service:control`): when the control container stops
or is recreated (a crash, a deploy, the OOM killer), the kernel SIGKILLs every process in that namespace, keepalived
too. A SIGKILLed keepalived leaves the address on the interface and stops advertising, so once the other machine's
world leads, both machines hold the address. `restart: unless-stopped` cannot rejoin a recreated container's
namespace either. Without `/proc` of world's processes the check uses `--proc off`: a killed leader fails its check by
its heartbeat (3 s) instead of at once, which changes nothing with two machines (the standby's 8 s wait is longer).

A keepalived on the host that is SIGKILLed (OOM, kill -9) leaves the address behind the same way; the drop-in removes
it before systemd starts keepalived again.

Give the control container a fixed `hostname:` in compose (for example `control-a`): world writes it as its
`hs_holders.machine`, and way B names it with `--machine`.

## 3. Set up (each control machine)

1. Pick the address: free on the LAN, outside DHCP, the same on every control machine (`VIP=192.0.2.30/24`), and
   a `VRID` (1-255) no other VRRP group on the LAN uses.
2. Copy `utils/world_ha/keepalived/keepalived.env.example` to `control-a.env` and fill it in (`NODE_NAME`,
   `INTERFACE`, `VIP`, `VRID`, way A or B). An interface name over 12 characters (`enx<mac>`, `br-<id>`) gets the
   address without the `<interface>:hs` label (a label must fit 15 characters); render.sh says so. Networks that drop VRRP multicast: set `UNICAST_SRC` (this machine) and
   `UNICAST_PEERS` (the others).
3. Render: `utils/world_ha/keepalived/render.sh control-a.env out/control-a`. It checks every value and writes
   nothing when one is wrong.
4. Install (way A):

   ```sh
   sudo install -o root -g root -m 0644 out/control-a/keepalived.conf   /etc/keepalived/keepalived.conf
   sudo install -o root -g root -m 0644 out/control-a/leader-check.env  /etc/keepalived/leader-check.env
   sudo install -o root -g root -m 0755 out/control-a/hs-leader-check  /etc/keepalived/hs-leader-check
   sudo install -o root -g root -m 0755 out/control-a/hs-keepalived-notify /etc/keepalived/hs-keepalived-notify
   sudo install -o root -g root -m 0644 -D out/control-a/hs-vip-cleanup.conf \
        /etc/systemd/system/keepalived.service.d/hs-vip-cleanup.conf
   sudo systemctl daemon-reload
   sudo keepalived -t -f /etc/keepalived/keepalived.conf   # syntax check
   ```

   Way B (not before D5-15): put the rendered folder at `<control stack>/keepalived/` and merge
   `compose-keepalived.yml` into the control stack.
5. Try the check by hand before starting keepalived: `sudo /etc/keepalived/hs-leader-check; echo $?` gives 0 on the
   leader's machine and 1 on the others.
6. Ports and the address (hot-patch-ops.md 10.3): Docker publishes on a specific address only if it exists when the
   container starts. Either publish the control ports on `0.0.0.0` (and restrict them with the firewall), or set
   `net.ipv4.ip_nonlocal_bind=1` on the host. Which one works with Docker 29's UDP publishing is checked in D5-15.
7. Point clients, zones (`cluster.world`, `hailstorm.json`) and the login's world address at the floating address.
8. `sudo systemctl enable --now keepalived` (way A) or `docker compose up -d keepalived` (way B).

## 4. Check it

- Where the address is: `ip -brief addr show <interface>` (the label is `<interface>:hs`, none for names over 12
  characters), or `cat /run/hs-keepalived/state` on the host, both ways (written by the notify script:
  `MASTER|BACKUP|FAULT <unix time> hs_control`; way B mounts the host's `/run/hs-keepalived`).
- keepalived's view: `journalctl -u keepalived` (way A) or `docker logs <keepalived container>`; the notify script's
  lines carry the tag `hs-keepalived` in syslog.
- The check's answer and why: run `/etc/keepalived/hs-leader-check` by hand (one line, then the exit code).
- The DB's view: `SELECT holder_id, role, machine, pid, TIMESTAMPDIFF(MICROSECOND, heartbeat_at, NOW(3)) DIV 1000 AS
  age_ms FROM hs_holders WHERE kind = 1;`

## 5. Operations

- **Planned world move** (deploys): hs-control's world handover (`POST world/handover`, D5-5) moves the lock; the
  address follows by itself. Nothing to do in keepalived.
- **Take a control machine out**: stop its worlds with hs-node (`hs-node stop <world entry>`); the other machine's
  standby leads and the address follows. Then `systemctl stop keepalived` on it.
- **Turn the floating address off**: stop keepalived on every control machine and point clients at one machine's own
  address. The worlds keep their leader lock and standby without it.
- **The address is on no machine**: every check fails. Run the check by hand on each machine: 4 everywhere means
  `--machine` is wrong or no world runs; 5 everywhere means the DB is unreachable (the worlds fence as well); 3 on one
  machine means its leader is frozen and the takeover is under way.
- **The address on two machines** (split brain of VRRP, for example the network between them cut while both reach
  the DB): at most one passes the check (one world holds the lock), so the other is in FAULT and holds no address.
  If both show it, one of them is not running the check, or its keepalived was killed and left the address: compare
  `/run/hs-keepalived/state` and the logs, and on the machine that should not hold it run
  `sudo ip addr del <VIP> dev <interface>` (then restart keepalived there).

## 6. Tests

- Offline, no DB or keepalived: `utils/world_ha/keepalived/test-keepalived.sh` (rendering and its checks, the check
  script's exit codes through stubs, its timeout, the notify script; `keepalived -t` too when one is installed). Unit
  tests: `tests/leader_check_test.h`.
- On the test server (one machine, two worlds): `utils/world_ha/smoke/w5_10_leader_check.sh` (the answers while A
  leads, after kill -9, after kill -STOP, with the DB paused, and through `hs-leader-check` from the host).
- With two machines (D5-15): pull the network of the leader's machine, and kill -9 the leader's world; the address
  moves, and login and world answer on it. Expect about 12-14 s plus the boot (section 1), not D5-15's 10 s target;
  measure it, then try a shorter `advert_int` (VRRPv3). Also try way B there, and kill the control container under it
  to check that the address does not stay behind.
