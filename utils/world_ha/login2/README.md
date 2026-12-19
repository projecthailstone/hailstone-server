# Second loginserver (slice W5-8)

docs/server/world-ha.md section 9. Two loginserver processes share only the database; world registers with both
through its `loginlist` (`server.world.loginserver1`, `loginserver2` in `eqemu_config.json`). The second one is the
same program with `HS_LOGIN_CONFIG=login2.json` (a path, absolute or relative to the server folder), run by
`login2.sh run` as a copy named `bin/hs-login2` (made afresh before every start). It must not run as
`bin/loginserver`: Spire's launcher finds its own loginserver in the process list, and a second process of that name
would be taken for it (the first one then never started or restarted, or Spire's stop killing both). Always start it
with `login2.sh run`, never `bin/loginserver` directly; `stop` and `status` know only that loop.

| | first (Spire's launcher) | second (`login2.sh run`) |
|---|---|---|
| process | `bin/loginserver` | `bin/hs-login2` (a copy) |
| config | `login.json` | `login2.json` (made by `login2.sh setup`) |
| world listener (tcp, inside the container only) | 5998 | 5996 |
| client (udp, published) | 5999 | 5997 |
| web API (inside the container only) | 6000 | 6001 |

## Test server (192.0.2.10), once

1. Publish the client port: in `test-server/docker-compose.yml`, under `server.ports`, add
   `- "${SERVER_ADDRESS}:5997:5997/udp"` (5996 is world's TCP listener, reached inside the container; publishing
   `5996/udp` as well mirrors 5998 and is harmless). To start the second loginserver with the container, add
   `(sh /src/utils/world_ha/login2/login2.sh run >/dev/null 2>&1 &)`
   to the `command` beside the hs-control loop (before `exec /server/spire ...`; the order does not matter, since
   the process is named `hs-login2`); otherwise use step 4 after every container start.
2. `docker exec hailstorm-server sh /src/utils/world_ha/login2/login2.sh setup`
3. `cd test-server && docker compose up -d server` (recreates the container with the new port; world restarts and
   reads `loginserver2`). World's log shows `Added loginserver [127.0.0.1]:[5996]`.
4. Without the compose loop: `docker exec -d hailstorm-server sh /src/utils/world_ha/login2/login2.sh run`.
   `login2.sh status` shows the loop, the `hs-login2` process, Spire's `loginserver` process, 5996/tcp and
   5997/udp; `logs/login2.out` shows world's `New World Server connection`. Spire's GUI still shows one loginserver.

**On the test machine 5997/udp cannot be published today** (found at the wave 1 merge, 2026-12-13): another stack on
the same machine, `nms-server` (host networking), has its loginserver's client port on `0.0.0.0:5997`, so
`docker compose up -d server` fails with `failed to bind host port 192.0.2.10:5997/udp: address already in use`
and the server container stays down until the line is taken out again. Until the owner picks a free host port (for
example `"${SERVER_ADDRESS}:5995:5997/udp"`, then `LOGIN2_PORT=5995`) or moves the other stack, leave the compose
file alone and test from the machine itself through the container's bridge address, which needs no published port:
`login2_check.sh $(docker exec hailstorm-server hostname -i | awk '{print $1}') USER PASS GMCHAR` (the wave 1 run).

## Live check

`SQL='docker exec -i hailstorm-db sh -c "mariadb -u\"\$MARIADB_USER\" -p\"\$MARIADB_PASSWORD\" <content db>"' utils/world_ha/login2/login2_check.sh 192.0.2.10 USER PASS GMCHAR`
with `PLAYPROBE` and `EQ_GAME_DIR` as for `live_smoke.sh`. Steps and their PASS lines are in the script's header.
A login through 5997 can only be the second loginserver.

W5-8c (later, client change C-W1, owner approval): stop the first loginserver, a client with the list logs in
through the second.
