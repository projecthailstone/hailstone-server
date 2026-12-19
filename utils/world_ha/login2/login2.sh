#!/bin/sh
# The second loginserver (docs/server/world-ha.md section 9, slice W5-8). Runs INSIDE the server container:
#   docker exec hailstorm-server sh /src/utils/world_ha/login2/login2.sh setup
#   docker exec -d hailstorm-server sh /src/utils/world_ha/login2/login2.sh run
#   docker exec hailstorm-server sh /src/utils/world_ha/login2/login2.sh status|stop
#
#   setup   writes $SERVER/login2.json from login.json (world listener 5996/tcp, client 5997/udp, web API 6001;
#           mode 0600, it holds the DB password) and adds server.world.loginserver2 (127.0.0.1:5996, the account and
#           password of loginserver1) to eqemu_config.json, after a copy in backups/. Prints no secret. Idempotent.
#           World reads its loginlist at boot: restart world (or the server container) after the first setup.
#   run     the loginserver with HS_LOGIN_CONFIG=login2.json in a restart loop, in the foreground (use docker exec -d,
#           or `sh .../login2.sh run &` in the compose command); its output goes to logs/login2.out, the loop's pid to
#           logs/login2.pid. Ends when `stop` is run. It runs a copy of bin/loginserver named bin/hs-login2 (made
#           afresh before every start, so a rebuild is picked up at the next restart): Spire's launcher finds, counts and
#           kills its own loginserver in the process list (by name or command line, not checked), and a process
#           named loginserver here would be taken for it: the first one never started or restarted, or both killed.
#   stop    ends the loop and the loginserver. Works only for a second loginserver started by `run`.
#   status  the loop, the process and the two ports.
# SERVER is /server by default. The two loginservers share only the database (world-ha.md 1.6).
set -eu
server=${SERVER:-/server}
cd "$server"
world_port=5996 client_port=5997 api_port=6001

case "${1:-}" in
setup)
  [ -f login.json ] && [ -f eqemu_config.json ] || { echo "no login.json or eqemu_config.json in $server"; exit 1; }
  umask 077
  jq --argjson wp "$world_port" --argjson cp "$client_port" --argjson ap "$api_port" '
      .general.listen_port = $wp
    | .client_configuration.sod_port = $cp
    | del(.client_configuration.titanium_port)
    | .web_api.port = $ap' login.json >login2.json.tmp
  mv login2.json.tmp login2.json
  chmod 600 login2.json
  echo "login2.json: listen_port $world_port, sod_port $client_port, web_api.port $api_port"
  if jq -e '.server.world.loginserver2' eqemu_config.json >/dev/null; then
    echo "eqemu_config.json: server.world.loginserver2 already set ($(jq -r '.server.world.loginserver2 | "\(.host):\(.port)"' eqemu_config.json))"
  else
    jq -e '.server.world.loginserver1' eqemu_config.json >/dev/null || {
      echo "eqemu_config.json has no server.world.loginserver1 (a single 'loginserver' block): add loginserver1/2 by hand"; exit 1; }
    mkdir -p backups
    cp -p eqemu_config.json "backups/eqemu_config.json.before-login2.$(date +%Y%m%d%H%M%S)"
    jq --arg wp "$world_port" '.server.world.loginserver2 = (.server.world.loginserver1 | .host = "127.0.0.1" | .port = $wp)' \
      eqemu_config.json >eqemu_config.json.tmp
    cat eqemu_config.json.tmp >eqemu_config.json # keep the file's owner and mode
    rm -f eqemu_config.json.tmp
    echo "eqemu_config.json: server.world.loginserver2 = 127.0.0.1:$world_port (restart world to register with it)"
  fi
  ;;
run)
  [ -f login2.json ] || { echo "run setup first"; exit 1; }
  rm -f logs/login2.stop
  echo $$ >logs/login2.pid
  while [ ! -f logs/login2.stop ]; do
    # a copy under its own name (renamed into place, so a running copy is never written to)
    cp "$server/bin/loginserver" "$server/bin/.hs-login2.tmp" && mv -f "$server/bin/.hs-login2.tmp" "$server/bin/hs-login2" ||
      echo "login2.sh: could not copy bin/loginserver to bin/hs-login2" >>logs/login2.out
    HS_LOGIN_CONFIG=login2.json "$server/bin/hs-login2" >>logs/login2.out 2>&1 &
    echo $! >logs/login2.child
    wait $! || true
    [ -f logs/login2.stop ] || sleep 5
  done
  rm -f logs/login2.pid logs/login2.child logs/login2.stop
  ;;
stop)
  touch logs/login2.stop
  [ -f logs/login2.child ] && kill "$(cat logs/login2.child)" 2>/dev/null || true
  echo "stopping"
  ;;
status)
  if [ -f logs/login2.pid ] && kill -0 "$(cat logs/login2.pid)" 2>/dev/null; then
    echo "loop running (pid $(cat logs/login2.pid)), loginserver pid $(cat logs/login2.child 2>/dev/null || echo '?')"
  else
    echo "loop not running"
  fi
  other=$(pgrep -x hs-login2 | tr '\n' ' ')
  [ -n "$other" ] && echo "hs-login2 processes: $other"
  pgrep -x loginserver >/dev/null && echo "first loginserver (Spire's): pid $(pgrep -x loginserver | tr '\n' ' ')" ||
    echo "first loginserver (Spire's): not running"
  ss -ltnH "sport = :$world_port" | sed "s/^/tcp $world_port: /"
  ss -lunH "sport = :$client_port" | sed "s/^/udp $client_port: /"
  ;;
*)
  sed -n '2,19p' "$0"; exit 2 ;;
esac
