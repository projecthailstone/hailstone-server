#!/bin/sh
# Slice D5-14, player event summaries and the 90-day defaults (docs/server/hot-patch-ops.md 12.6 and 12.10): the
# live test "summaries for a day of the test server match the detail rows' totals". Run on the host (it uses
# `docker exec`), after this slice's world is installed (or WORLD_BIN points at a worktree build), custom migration
# "hs_event_summaries" applied (expand, at boot or `world database:updates`) and the 90-day data entry applied
# (`world database:updates --phase data`), and utils/db/d5_9_grants.sh run again.
#
#   d5_14_summaries.sh schema          the table is in the logs schema and not in the player schema; `world
#                                      database:grants --check` passes; every detailed event type's retention_days is
#                                      90 (or a value an operator set, not the stock 7)
#   d5_14_summaries.sh seed            adds 15 labelled test detail rows (characters 990000001 and 990000002,
#                                      event_type_name 'D5-14 test ...') at noon yesterday; refused when yesterday is
#                                      not yet due (before 01:00) or already holds the seed's rows (clean first)
#   d5_14_summaries.sh run [DAY]       `world events:summaries --run` (days after the watermark), then `--day DAY`
#                                      (default yesterday): DAY summarised again whole, as a running world has most
#                                      likely summarised it before the seed went in; then --last
#   d5_14_summaries.sh check [DAY]     DAY (default: the newest summarised day) three ways: `world events:summaries
#                                      --check DAY` (C++ recomputes it), an SQL recomputation of the same totals with
#                                      JSON_VALUE (independent of the C++), and the marker row against COUNT(*); with
#                                      the seed's rows in DAY, their exact expected rows too
#   d5_14_summaries.sh clean [DAY]     removes the seed's detail rows of DAY (default yesterday), then `world
#                                      events:summaries --day DAY` summarises the day again without them
#   d5_14_summaries.sh all             schema, seed, run, check yesterday, clean, check yesterday
#
# World may run meanwhile: it only summarises days after the watermark, and `--day` replaces one day at or before it
# in one transaction.
#
# Prints PASS/FAIL per check; exit 1 when any fails. No password is printed (root's comes from the DB container).
#
#   SERVER_CONTAINER  default hailstorm-server     DB_CONTAINER  default hailstorm-db
#   SERVER_DIR        default /server (inside the server container)
#   WORLD_BIN         default $SERVER_DIR/bin/world, e.g. /src/.worktrees/s5-d5-14/build/bin/world
set -eu
SERVER_CONTAINER=${SERVER_CONTAINER:-hailstorm-server}
DB_CONTAINER=${DB_CONTAINER:-hailstorm-db}
SERVER_DIR=${SERVER_DIR:-/server}
WORLD_BIN=${WORLD_BIN:-$SERVER_DIR/bin/world}
C1=990000001
C2=990000002
# hs::events::DetailedEventTypes (common/events/hs_event_summary.cpp)
DETAILED="5, 7, 9, 14, 15, 16, 21, 22, 27, 34, 35, 38, 39, 47, 48, 49, 50, 51, 52, 53, 56, 57"
fail=0
pass() { echo "PASS $*"; }
bad() { echo "FAIL $*"; fail=1; }

root_sql() {
  docker exec -i "$DB_CONTAINER" sh -c 'MYSQL_PWD="$MARIADB_ROOT_PASSWORD" exec mariadb -uroot --batch --skip-column-names'
}
in_server() { docker exec -w "$SERVER_DIR" "$SERVER_CONTAINER" "$@"; }

player=$(in_server jq -r '.server.database.db // empty' "$SERVER_DIR/eqemu_config.json")
logs=$(in_server jq -r '.database.logs_schema // empty' "$SERVER_DIR/hailstorm.json")
[ -n "$player" ] || { echo "FAIL no server.database.db in $SERVER_DIR/eqemu_config.json" >&2; exit 1; }
[ -n "$logs" ] || logs=$player
for s in "$player" "$logs"; do
  case "$s" in *[!A-Za-z0-9_]*) echo "FAIL unexpected schema name [$s]" >&2; exit 1 ;; esac
done
L="\`$logs\`"

yesterday() { echo "SELECT CURDATE() - INTERVAL 1 DAY;" | root_sql; }
check_day_arg() {
  case "$1" in [0-9][0-9][0-9][0-9]-[0-9][0-9]-[0-9][0-9]) ;; *) echo "FAIL [$1] is not YYYY-MM-DD" >&2; exit 2 ;; esac
}

do_schema() {
  n_logs=$(echo "SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = '$logs' AND TABLE_NAME = 'hs_event_summaries';" | root_sql)
  [ "$n_logs" = 1 ] && pass "hs_event_summaries is in [$logs]" || bad "hs_event_summaries is not in [$logs]"
  if [ "$logs" != "$player" ]; then
    n_player=$(echo "SELECT COUNT(*) FROM information_schema.TABLES WHERE TABLE_SCHEMA = '$player' AND TABLE_NAME = 'hs_event_summaries';" | root_sql)
    [ "$n_player" = 0 ] && pass "hs_event_summaries is not in the player schema [$player]" \
      || bad "hs_event_summaries is in the player schema [$player] (kLogs entry missing in this build?)"
    if out=$(in_server "$WORLD_BIN" database:grants --check 2>&1); then
      pass "world database:grants --check"
    else
      bad "world database:grants --check: $(echo "$out" | grep -i 'database:grants' | tail -5 | paste -sd'|' -) (run utils/db/d5_9_grants.sh again)"
    fi
  else
    echo "SKIP the server is not split: no logs schema of its own, no grants to check"
  fi
  rows=$(echo "SELECT id, retention_days FROM $L.player_event_log_settings WHERE id IN ($DETAILED) ORDER BY id;" | root_sql)
  n=$(echo "$rows" | sed '/^$/d' | wc -l)
  at7=$(echo "$rows" | awk '$2 == 7 { print $1 }' | paste -sd, -)
  at90=$(echo "$rows" | awk '$2 == 90' | wc -l)
  if [ -z "$at7" ] && [ "$n" -gt 0 ]; then
    pass "retention: $at90 of $n detailed event types at 90 days, none left at the stock 7"
  else
    bad "retention: event types still at 7 days: [$at7] (run world database:updates --phase data)"
  fi
}

do_seed() {
  y=$(yesterday)
  old=$(echo "SELECT COUNT(*) FROM $L.player_event_logs WHERE character_id IN ($C1, $C2) AND event_type_name LIKE 'D5-14 test%' AND created_at >= '$y' AND created_at < '$y' + INTERVAL 1 DAY;" | root_sql)
  [ "$old" = 0 ] || { echo "FAIL $y already holds $old of the seed's rows: run '$0 clean $y' first" >&2; exit 1; }
  due=$(echo "SELECT '$y' < DATE(NOW() - INTERVAL 1 HOUR);" | root_sql)
  [ "$due" = 1 ] || { echo "FAIL $y is not due yet (before 01:00): try after 01:00" >&2; exit 1; }
  at="'$y 12:00:00'"
  trade='{"character_1_id":'$C1',"character_1_name":"D5test","character_2_id":'$C2',"character_2_name":"D5testb","character_1_give_money":{"platinum":1,"gold":2,"silver":3,"copper":4},"character_2_give_money":{"platinum":0,"gold":0,"silver":5,"copper":0},"character_1_give_items":[{"item_id":1001},{"item_id":1002}],"character_2_give_items":[{"item_id":1003}]}'
  root_sql <<EOF
INSERT INTO $L.player_event_logs (account_id, character_id, zone_id, instance_id, x, y, z, heading, event_type_id, event_type_name, event_data, created_at) VALUES
 (0, $C1, 1, 0, 0, 0, 0, 0, 27, 'D5-14 test Trade', '$trade', $at),
 (0, $C2, 1, 0, 0, 0, 0, 0, 27, 'D5-14 test Trade', '$trade', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 15, 'D5-14 test Merchant Purchase', '{"item_id":13005,"cost":250,"alternate_currency_id":0}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 15, 'D5-14 test Merchant Purchase', '{"item_id":13005,"cost":9,"alternate_currency_id":5}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 16, 'D5-14 test Merchant Sell', '{"item_id":13005,"cost":75}', $at),
 (0, $C2, 1, 0, 0, 0, 0, 0, 22, 'D5-14 test NPC Handin', '{"npc_id":1,"handin_items":[{"item_id":1},{"item_id":2}],"handin_money":{"copper":1,"silver":0,"gold":0,"platinum":2},"return_items":[{"item_id":3}],"return_money":{"silver":3}}', $at),
 (0, $C2, 1, 0, 0, 0, 0, 0, 35, 'D5-14 test Split Money', '{"copper":1,"silver":2,"gold":3,"platinum":4,"player_money_balance":999}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 50, 'D5-14 test Parcel Item Sent', '{"item_id":99990,"quantity":12345}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 14, 'D5-14 test Loot Item', '{"item_id":1001}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 14, 'D5-14 test Loot Item', '{"item_id":1002}', $at),
 (0, $C2, 1, 0, 0, 0, 0, 0, 2, 'D5-14 test Zoning', '{}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 16, 'D5-14 test Merchant Sell', '{"item_id":13005,"cost":50,"alternate_currency_id":0,"player_currency_balance":80}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 53, 'D5-14 test Barter Transaction', '{"status":"Successful Barter Transaction","item_id":13005,"item_quantity":5,"trade_items":[{"item_id":1001,"item_quantity":2}],"total_cost":700,"buyer_id":$C2,"seller_id":$C1}', $at),
 (0, $C1, 1, 0, 0, 0, 0, 0, 53, 'D5-14 test Barter Transaction', '{"status":"Failed Barter Transaction","item_id":13005,"total_cost":999,"buyer_id":0,"seller_id":$C1}', $at),
 (0, $C2, 1, 0, 0, 0, 0, 0, 53, 'D5-14 test Barter Transaction', '{"status":"Successful Barter Transaction","item_id":13006,"trade_items":[],"total_cost":300,"buyer_id":$C2,"seller_id":0}', $at);
EOF
  pass "seeded 15 detail rows at $y 12:00 for characters $C1 and $C2"
}

do_run() {
  day=${1:-$(yesterday)}
  check_day_arg "$day"
  in_server "$WORLD_BIN" events:summaries --run && pass "world events:summaries --run" || bad "world events:summaries --run"
  if out=$(in_server "$WORLD_BIN" events:summaries --day "$day" 2>&1); then
    pass "world events:summaries --day $day: $(echo "$out" | tail -1)"
  else
    bad "world events:summaries --day $day: $(echo "$out" | tail -3 | paste -sd'|' -)"
  fi
  in_server "$WORLD_BIN" events:summaries --last
}

# the per-type totals in SQL, written from the design (hot-patch-ops.md 12.10), not from the C++
num() { # a JSON path's number, missing or negative as 0
  echo "GREATEST(0, CAST(COALESCE(JSON_VALUE(event_data, '$1'), '0') AS DECIMAL(30,0)))"
}
money() { # JSON path prefix of a {platinum, gold, silver, copper} object
  echo "(1000 * $(num "\$$1.platinum") + 100 * $(num "\$$1.gold") + 10 * $(num "\$$1.silver") + $(num "\$$1.copper"))"
}
v() { num "\$.$1"; }
len() { echo "COALESCE(JSON_LENGTH(event_data, '\$.$1'), 0)"; }
detail_sql() { # DAY
  second="(COALESCE(character_id, 0) <> 0 AND COALESCE(character_id, 0) = $(v character_2_id) AND $(v character_1_id) <> $(v character_2_id))"
  # a barter row counts only when successful, with distinct buyer_id and seller_id, and its character one of them
  bok="(COALESCE(JSON_VALUE(event_data, '\$.status'), '') LIKE 'Successful%' AND COALESCE(character_id, 0) <> 0 AND $(v buyer_id) <> $(v seller_id))"
  bseller="($bok AND COALESCE(character_id, 0) = $(v seller_id))"
  bbuyer="($bok AND COALESCE(character_id, 0) = $(v buyer_id))"
  cat <<EOF
SELECT COALESCE(character_id, 0) AS c, COALESCE(event_type_id, 0) AS t, COUNT(*) AS events,
 SUM(CASE COALESCE(event_type_id, 0)
   WHEN 27 THEN IF($second, $(money .character_1_give_money), $(money .character_2_give_money))
   WHEN 22 THEN $(money .return_money)
   WHEN 16 THEN IF($(v alternate_currency_id) = 0 AND $(v player_currency_balance) = 0, $(v cost), 0)
   WHEN 35 THEN $(money '')
   WHEN 39 THEN $(v total_cost)
   WHEN 53 THEN IF($bseller, $(v total_cost), 0)
   WHEN 51 THEN IF($(v item_id) = 99990, $(v quantity), 0)
   ELSE 0 END) AS coin_in,
 SUM(CASE COALESCE(event_type_id, 0)
   WHEN 27 THEN IF($second, $(money .character_2_give_money), $(money .character_1_give_money))
   WHEN 22 THEN $(money .handin_money)
   WHEN 15 THEN IF($(v alternate_currency_id) = 0, $(v cost), 0)
   WHEN 38 THEN $(v total_cost)
   WHEN 53 THEN IF($bbuyer, $(v total_cost), 0)
   WHEN 50 THEN IF($(v item_id) = 99990, $(v quantity), 0)
   WHEN 49 THEN 1000 * $(v plat)
   ELSE 0 END) AS coin_out,
 SUM(CASE COALESCE(event_type_id, 0)
   WHEN 27 THEN IF($second, $(len character_1_give_items), $(len character_2_give_items))
   WHEN 22 THEN $(len return_items)
   WHEN 51 THEN IF($(v item_id) = 99990, 0, 1)
   WHEN 53 THEN IF($bseller, $(len trade_items), IF($bbuyer, 1, 0))
   WHEN 14 THEN 1 WHEN 21 THEN 1 WHEN 5 THEN 1 WHEN 7 THEN 1 WHEN 47 THEN 1 WHEN 57 THEN 1 WHEN 15 THEN 1 WHEN 38 THEN 1
   ELSE 0 END) AS items_in,
 SUM(CASE COALESCE(event_type_id, 0)
   WHEN 27 THEN IF($second, $(len character_2_give_items), $(len character_1_give_items))
   WHEN 22 THEN $(len handin_items)
   WHEN 50 THEN IF($(v item_id) = 99990, 0, 1)
   WHEN 53 THEN IF($bseller, 1, IF($bbuyer, $(len trade_items), 0))
   WHEN 16 THEN 1 WHEN 39 THEN 1 WHEN 9 THEN 1 WHEN 34 THEN 1 WHEN 56 THEN 1 WHEN 48 THEN 1
   ELSE 0 END) AS items_out
FROM $L.player_event_logs WHERE created_at >= '$1' AND created_at < '$1' + INTERVAL 1 DAY
GROUP BY 1, 2
EOF
}

do_check() {
  day=${1:-}
  if [ -z "$day" ]; then
    day=$(in_server "$WORLD_BIN" events:summaries --last | sed -n 's/^last //p')
    [ -n "$day" ] && [ "$day" != none ] || { bad "nothing is summarised yet (run first)"; return; }
  fi
  check_day_arg "$day"
  n_detail=$(echo "SELECT COUNT(*) FROM $L.player_event_logs WHERE created_at >= '$day' AND created_at < '$day' + INTERVAL 1 DAY;" | root_sql)
  echo "day $day: $n_detail detail rows"
  [ "$n_detail" -gt 0 ] || echo "WARN no detail rows on $day: the checks compare empty sets (pick a day with play, or seed)"

  # 1. the C++ recomputation
  if out=$(in_server "$WORLD_BIN" events:summaries --check "$day" 2>&1); then
    pass "world events:summaries --check $day"
  else
    bad "world events:summaries --check $day: $(echo "$out" | tail -6 | paste -sd'|' -)"
  fi

  # 2. the SQL recomputation, row by row, both ways
  d=$(detail_sql "$day")
  diff=$(root_sql <<EOF
SELECT CONCAT('detail ', d.c, '/', d.t, ' ', d.events, ' ', d.coin_in, ' ', d.coin_out, ' ', d.items_in, ' ', d.items_out,
  ' stored ', IFNULL(CONCAT(s.events, ' ', s.coin_in, ' ', s.coin_out, ' ', s.items_in, ' ', s.items_out), 'none'))
FROM ($d) d LEFT JOIN $L.hs_event_summaries s ON s.day = '$day' AND s.character_id = d.c AND s.event_type_id = d.t
WHERE (d.c <> 0 OR d.t <> 0) AND (s.day IS NULL OR s.events <> d.events OR s.coin_in <> d.coin_in OR s.coin_out <> d.coin_out
  OR s.items_in <> d.items_in OR s.items_out <> d.items_out)
UNION ALL
SELECT CONCAT('stored only ', s.character_id, '/', s.event_type_id)
FROM $L.hs_event_summaries s LEFT JOIN ($d) d ON d.c = s.character_id AND d.t = s.event_type_id
WHERE s.day = '$day' AND NOT (s.character_id = 0 AND s.event_type_id = 0) AND d.c IS NULL;
EOF
)
  rows=$(echo "SELECT COUNT(*) FROM $L.hs_event_summaries WHERE day = '$day' AND NOT (character_id = 0 AND event_type_id = 0);" | root_sql)
  if [ -z "$diff" ]; then
    pass "SQL recomputation of $day matches its $rows summary rows"
  else
    bad "SQL recomputation of $day differs: $(echo "$diff" | head -10 | paste -sd'|' -)"
  fi

  # 3. the marker: COUNT(*) of the detail, and the sum of the day's rows
  marker=$(echo "SELECT events, coin_in, coin_out, items_in, items_out FROM $L.hs_event_summaries WHERE day = '$day' AND character_id = 0 AND event_type_id = 0;" | root_sql)
  sums=$(echo "SELECT IFNULL(SUM(events), 0), IFNULL(SUM(coin_in), 0), IFNULL(SUM(coin_out), 0), IFNULL(SUM(items_in), 0), IFNULL(SUM(items_out), 0) FROM $L.hs_event_summaries WHERE day = '$day' AND NOT (character_id = 0 AND event_type_id = 0);" | root_sql)
  if [ -z "$marker" ]; then
    bad "no marker row for $day"
  elif [ "$(echo "$marker" | cut -f1)" != "$n_detail" ]; then
    bad "marker of $day counts $(echo "$marker" | cut -f1) events, the detail has $n_detail rows"
  elif [ "$marker" != "$sums" ]; then
    bad "marker of $day [$marker] is not the sum of its rows [$sums]"
  else
    pass "marker of $day: $n_detail events, the sum of its rows"
  fi

  # 4. the seed's rows, when present: exact values worked out by hand
  seeded=$(echo "SELECT COUNT(*) FROM $L.player_event_logs WHERE character_id IN ($C1, $C2) AND event_type_name LIKE 'D5-14 test%' AND created_at >= '$day' AND created_at < '$day' + INTERVAL 1 DAY;" | root_sql)
  if [ "$seeded" -gt 0 ]; then
    got=$(echo "SELECT CONCAT(character_id, '/', event_type_id, ' ', events, ' ', coin_in, ' ', coin_out, ' ', items_in, ' ', items_out) FROM $L.hs_event_summaries WHERE day = '$day' AND character_id IN ($C1, $C2) ORDER BY character_id, event_type_id;" | root_sql | paste -sd'|' -)
    want="$C1/14 2 0 0 2 0|$C1/15 2 0 250 2 0|$C1/16 2 75 0 0 2|$C1/27 1 50 1234 1 2|$C1/50 1 0 12345 0 0|$C1/53 2 700 0 1 1|$C2/2 1 0 0 0 0|$C2/22 1 30 2001 1 2|$C2/27 1 1234 50 2 1|$C2/35 1 4321 0 0 0|$C2/53 1 0 300 1 0"
    [ "$got" = "$want" ] && pass "the seed's 11 summary rows hold the hand-worked values" \
      || bad "the seed's summary rows: got [$got] want [$want]"
  fi
}

do_clean() {
  day=${1:-$(yesterday)}
  check_day_arg "$day"
  echo "DELETE FROM $L.player_event_logs WHERE character_id IN ($C1, $C2) AND event_type_name LIKE 'D5-14 test%' AND created_at >= '$day' AND created_at < '$day' + INTERVAL 1 DAY;" | root_sql
  pass "removed the seed's detail rows of $day"
  if out=$(in_server "$WORLD_BIN" events:summaries --day "$day" 2>&1); then
    pass "world events:summaries --day $day (without the seed): $(echo "$out" | tail -1)"
  else
    bad "world events:summaries --day $day: $(echo "$out" | tail -3 | paste -sd'|' -)"
  fi
}

case "${1:-}" in
  schema) do_schema ;;
  seed) do_seed ;;
  run) do_run "${2:-}" ;;
  check) do_check "${2:-}" ;;
  clean) do_clean "${2:-}" ;;
  all)
    y=$(yesterday)
    do_schema; do_seed; do_run "$y"; do_check "$y"; do_clean "$y"; do_check "$y" ;;
  *) sed -n '2,32p' "$0" >&2; exit 2 ;;
esac
[ "$fail" = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit "$fail"
