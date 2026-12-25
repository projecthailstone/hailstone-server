"""Compare the Spire beta and HS Control on separate disposable fixtures.

capture(beta) writes and deletes bucket 1 on a fresh synthetic Spire database.
beta(method, path, body=None, status=200) must enforce the expected status,
including 404. After importing only the projected archive, call verify(api,
rows) with the returned list and a session-authenticated HS Control GET.
exercise_control(api, rows) writes a runtime bucket on a disposable HS fixture.
Its api(path, body=None, status=200) adapter sends POST for a body and checks status.
exercise_player_scope(api) checks runtime and player query isolation without
writing player data. It is not a player workflow parity test.
Both adapters use paths relative to /api/v1/ and return decoded JSON.
"""

from datetime import datetime, timezone

__all__ = ["capture", "verify", "exercise_control", "exercise_player_read"]


def _check(ok, message):
    if not ok:
        raise AssertionError(message)


def _utc(value):
    try:
        at = datetime.fromisoformat(value.replace("Z", "+00:00"))
    except ValueError:
        raise AssertionError("timestamp") from None
    at = at.replace(tzinfo=timezone.utc) if at.tzinfo is None else at.astimezone(timezone.utc)
    return at.strftime("%Y-%m-%d %H:%M:%S")


def capture(beta):
    listing = beta("GET", "data-bucket-editor/buckets")
    _check(listing["total"] == 0, "expected an empty bucket table")
    path = "data-bucket-editor/bucket/1"
    v1 = {"key": "fixture_bucket", "value": "marker_v1", "expires": 0,
          "account_id": 0, "character_id": 0, "npc_id": 0, "bot_id": 0,
          "zone_id": 0, "instance_id": 0}
    v2 = {**v1, "value": "marker_v2"}

    beta("PUT", "data-bucket-editor/bucket",
         {"bucket": {**v1, "reason": "fixture create"}}, status=201)
    record = beta("GET", path)["bucket"]
    _check(record["id"] == 1 and record["key"] == "fixture_bucket"
           and record["value"] == "marker_v1", "create")

    beta("PATCH", path, {"bucket": {**v2, "reason": "fixture update"},
                         "expected": v1, "confirm": True})
    _check(beta("GET", path)["bucket"]["value"] == "marker_v2", "update")

    beta("PATCH", path, {"bucket": {**v2, "value": "marker_v3", "reason": "fixture stale update"},
                         "expected": v1, "confirm": True}, status=409)
    beta("DELETE", path, {"bucket": {"reason": "fixture unconfirmed delete"},
                          "expected": v2, "confirm": False}, status=400)
    record = beta("GET", path)["bucket"]
    _check(record["id"] == 1 and record["key"] == "fixture_bucket"
           and record["value"] == "marker_v2", "rejected writes changed record")

    beta("DELETE", path, {"bucket": {"reason": "fixture delete"},
                          "expected": v2, "confirm": True})
    beta("GET", path, status=404)

    audit = beta("GET", "data-bucket-editor/audit/1")
    events = audit["data"]
    _check(audit["total"] == 3 and len(events) == 3, "audit count")
    _check([e["event_name"] for e in events] ==
           ["DATA_BUCKET_DELETE", "DATA_BUCKET_UPDATE", "DATA_BUCKET_CREATE"],
           "event names/order")
    _check([e["data"]["action"] for e in events] ==
           ["delete", "update", "create"], "actions/order")

    rows = []
    for e in events:
        reason = e["data"]["reason"]
        _check(reason == f"fixture {e['data']['action']}", "reason mismatch")
        rows.append({"id": str(e["id"]), "actor": f"Spire user #{e['user_id']}",
                     "action": e["event_name"], "at": _utc(e["created_at"]),
                     "reason": reason, "result": "Spire"})
    return rows


def verify(api, rows):
    _check(isinstance(rows, list) and len(rows) == 3, "comparison rows")
    for player_id, expected in ((1, rows), (2, [])):
        actual = api(f"quest-state/spire-history?mode=player&id={player_id}")
        _check(actual == {"rows": expected, "next": ""}, "history mismatch")


def exercise_control(api, rows):
    """Live synthetic runtime comparison with beta capture for HS Control."""
    key = "fixture_bucket"

    def find():
        data = api(f"quest-state?mode=runtime&q={key}")
        return [r for r in data["rows"] if r["key"] == key]

    def one():
        found = find()
        _check(len(found) == 1, "fixture row count")
        return found[0]

    def check_value(row, marker):
        data = api("quest-state/value", {"mode": "runtime", "row": row})
        _check(data["value"] == marker, "fixture value")

    _check(not find(), "fixture already exists")
    api("quest-state/create", {
        "key": key, "value": "marker_v1", "expires": "0", "npc": "0",
        "reason": "fixture create",
    })
    row = one()
    check_value(row, "marker_v1")

    update = {
        "mode": "runtime", "row": row, "before": "marker_v1",
        "after": "marker_v2", "reason": "fixture update",
    }
    api("quest-state/update", update)
    api("quest-state/update", {**update, "after": "marker_v3"}, status=409)
    current = one()
    check_value(current, "marker_v2")

    delete = {
        "mode": "runtime", "row": current, "before": "marker_v2",
        "confirmDelete": False, "reason": "fixture delete",
    }
    api("quest-state/update", delete, status=400)
    _check(one() == current, "rejected delete changed row")
    check_value(current, "marker_v2")
    api("quest-state/update", {**delete, "confirmDelete": True})
    _check(not find(), "fixture still present")

    history = api(f"quest-state/history?mode=runtime&id={current['id']}")
    pairs = [(h["action"], h["reason"]) for h in history["rows"]
             if h["action"] != "quest_state.inspect"]
    expected = [
        ("quest_state." + r["action"].removeprefix("DATA_BUCKET_").lower(),
         r["reason"])
        for r in rows
    ]
    _check(pairs == expected, "write history mismatch")
    _check(not find(), "runtime bucket remains after deletion")
    # ── read-scope boundary: player mode must not see synthetic key ────

    player_view = api(f"quest-state?mode=player&q={key}")
    player_rows = [r for r in player_view["rows"] if r["key"] == key]
    _check(
        len(player_rows) == 0,
        "synthetic key leaked into player-mode data_buckets",
    )

    # ── summary remains separate from runtime detail ───────────────────

    runtime_summary = api(f"quest-state?mode=runtime&q={key}")
    player_summary = api(f"quest-state?mode=player&q={key}")
    _check(
        runtime_summary.get("summary") != player_summary.get("summary"),
        "runtime and player summaries should not be identical",
    )

    return pairs


def exercise_player_read(api, beta):
    """Read one pre-seeded global player row from two disposable fixtures.

    The fixture loader must insert id 7001, key fixture_shared, value
    marker_shared and all scope IDs zero into both data_buckets tables.
    This function only reads player state.
    """
    path = "fixture_shared"
    beta_list = beta("GET", "data-bucket-editor/buckets?scope=global&q=fixture_shared")
    beta_rows = beta_list["data"]
    _check(beta_list["total"] == 1 and len(beta_rows) == 1, "beta player row")
    beta_row = beta_rows[0]
    _check(beta_row["id"] == 7001, "player ID")
    beta_detail = beta("GET", "data-bucket-editor/bucket/7001")["bucket"]
    hs = api("quest-state?mode=player&q=fixture_shared")
    _check(len(hs["rows"]) == 1, "HS player row")
    row = hs["rows"][0]
    _check(row["id"] == "7001" and beta_row["id"] == 7001, "player ID")
    _check(row["key"] == path == beta_row["key"], "player key")
    _check(row["scope"] == beta_row["scope_kind"] == "global", "player scope")
    _check(row["state"] == "permanent" and beta_row["permanent"], "expiry state")
    _check(row["expires"] == "" and beta_row["expires"] == 0, "expiry value")
    _check(row["bytes"] == "13" and len(beta_row["value"]) == 13, "value size")
    _check("value" not in row, "HS listing omits raw value")

    value_row = {name: row[name] for name in
                 ("id", "key", "account", "character", "npc", "bot",
                  "zone", "instance", "scope", "state", "expires", "bytes")}
    inspected = api("quest-state/value",
                    {"mode": "player", "row": value_row})
    _check(inspected["value"] == beta_detail["value"] == "marker_shared",
           "player value")

    return {"id": row["id"], "key": row["key"], "scope": row["scope"],
            "state": row["state"], "expires": row["expires"],
            "bytes": row["bytes"], "value": inspected["value"]}
