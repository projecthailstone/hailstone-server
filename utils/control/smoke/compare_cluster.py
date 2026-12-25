#!/usr/bin/env python3
"""Check a quiet disposable lab's Dashboard and ZoneServers evidence offline.

Supply unfiltered GET /api/v1/{status,cluster,processes,players} response bodies
as an object keyed by endpoint on stdin, or a directory of <endpoint>.json.
For more than 50 players, provide players as ordered pages (offset 0, 50, ...).
No network access. Keep captures private. Output contains only aggregate counts,
measurements and fixed diagnostic labels. A passing consistency check alone
does not establish coverage of unobserved workflows.
"""
import json
import math
import sys
from collections import Counter
from pathlib import Path

ENDPOINTS = ("status", "cluster", "processes", "players")
LIMIT = 16 * 1024 * 1024


def require(condition):
    if not condition:
        raise ValueError


def parse(stream):
    raw = stream.read(LIMIT + 1)
    require(len(raw) <= LIMIT)
    return json.loads(raw)


def payload(data):
    require(isinstance(data, dict) and "error" not in data)
    if "data" in data:
        data = data["data"]
    require(isinstance(data, dict))
    return data


def rows(data, key):
    value = data[key]
    require(isinstance(value, list) and all(isinstance(row, dict) for row in value))
    return value


def number(value):
    require(type(value) is int and 0 <= value <= 2**53 - 1)
    return value


def flag(value):
    require(type(value) is bool)
    return value


def label(value):
    require(isinstance(value, str) and value.strip())
    return value


def measure(value):
    return type(value) in (int, float) and 0 <= value <= 2**53 - 1 and math.isfinite(value)


def player_counts(data, result, gaps):
    pages = data if isinstance(data, list) else [data]
    require(pages)
    total = number(payload(pages[0])["total"])
    seen, counts = set(), Counter()
    zoning = 0
    for i, page in enumerate(pages):
        require(i == 0 or len(seen) < total)
        body = payload(page)
        group = rows(body, "rows")
        require(number(body["total"]) == total and len(group) == min(50, total - len(seen)))
        for row in group:
            ident = number(row["id"])
            require(ident > 0 and ident not in seen)
            seen.add(ident)
            key = (number(row["zone"]), number(row["instance"]))
            if row["state"] == "in zone":
                counts[key] += 1
            else:
                require(row["state"] == "zoning")
                zoning += 1
            number(row["level"])
            for field in ("class_id", "race", "guild_id", "client_version"):
                if field not in row:
                    gaps.add("player_" + field + "_absent")
    result.update(players_total=total, players_sampled=len(seen), players_zoning=zoning)
    if not total:
        gaps.add("no_online_player_sample")
    if len(seen) < total:
        gaps.add("capture_remaining_player_pages")
    if zoning:
        gaps.add("repeat_after_zoning")
    return counts, len(seen) == total and not zoning


def process_counts(data, result, gaps, now):
    managed, sampled, active = {}, 0, 0
    nodes = rows(data, "nodes")
    up = [n for n in nodes if flag(n["connected"]) and flag(n["compatible"])]
    if not up:
        gaps.add("no_connected_supervisor")
    host_counts = dict(nodes_with_cpu=0, nodes_with_core_samples=0, nodes_with_memory=0,
                       nodes_with_disk_rates=0, nodes_with_network_rates=0)
    for node in up:
        owner = label(node["node"])
        fresh = node.get("metrics_at") is not None and abs(number(node["metrics_at"]) - now) <= 30
        if not fresh:
            gaps.add("supervisor_metrics_missing_or_over_30s")
        system = node.get("system")
        if system is not None:
            require(isinstance(system, dict))
            for key, count in (("cpu_pct", "nodes_with_cpu"), ("memory_pct", "nodes_with_memory")):
                if key in system:
                    require(measure(system[key]) and system[key] <= 100)
                    host_counts[count] += int(fresh)
            if "cpu_cores" in system:
                cores = system["cpu_cores"]
                require(isinstance(cores, list) and len(cores) <= 1024)
                require(all(v is None or (measure(v) and v <= 100) for v in cores))
                host_counts["nodes_with_core_samples"] += int(fresh and any(v is not None for v in cores))
            for first, second, count in (("disk_read_bps", "disk_write_bps", "nodes_with_disk_rates"),
                                         ("net_rx_bps", "net_tx_bps", "nodes_with_network_rates")):
                for key in (first, second):
                    if key in system:
                        number(system[key])
                host_counts[count] += int(fresh and first in system and second in system)
        for proc in rows(node, "processes"):
            name = label(proc.get("spec", {}).get("name", proc.get("name")))
            key = (owner, name)
            require(key not in managed)
            if proc.get("state") != "running":
                managed[key] = None
                continue
            pid = number(proc["pid"])
            require(pid > 0)
            active += 1
            memory = proc.get("memory")
            metrics = None
            if (fresh and isinstance(memory, dict) and measure(memory.get("cpu_pct"))
                    and measure(memory.get("rss_kb")) and memory["rss_kb"] > 0
                    and measure(proc.get("uptime_s"))):
                sampled += 1
                metrics = (memory["cpu_pct"], memory["rss_kb"], proc["uptime_s"])
            managed[key] = (pid, metrics)
    result.update(host_counts)
    result.update(supervisors_up=len(up), processes_running=active, processes_sampled=sampled)
    if not active or sampled < active:
        gaps.add("incomplete_running_process_metrics")
    return managed


def compare(data):
    status, cluster, processes = (payload(data[key]) for key in ENDPOINTS[:3])
    result, gaps, issues = {}, set(), set()
    if not flag(status["world"]["connected"]):
        issues.add("world_disconnected")
    if not flag(cluster["loaded"]):
        issues.add("placement_not_loaded")
    now = number(cluster["at"])
    managed = process_counts(processes, result, gaps, now)
    players, complete = player_counts(data["players"], result, gaps)
    world = {}
    zones = rows(status, "zones")
    ready = booting = 0
    for z in zones:
        key = number(z["zone_id"]), number(z["instance"])
        count = number(z["players"])
        booting += flag(z["booting"])
        if not key[0]:
            ready += count == 0
            if count:
                issues.add("players_on_unassigned_server")
            continue
        if key in world:
            issues.add("duplicate_world_zone_instance")
        world[key] = (count, number(z["port"]))
    if not world:
        gaps.add("no_active_zone_sample")
    if booting:
        gaps.add("repeat_after_zone_boot")
    result.update(zone_servers=len(zones), booting=booting, ready_to_boot=ready,
                  sleeping=sum(n == 0 for n, _ in world.values()),
                  multi_instance_zones=sum(n > 1 for n in Counter(k[0] for k in world).values()),
                  world_players=sum(n for n, _ in world.values()))
    if complete and not booting and Counter({k: n for k, (n, _) in world.items() if n}) != players:
        issues.add("world_player_counts_disagree")

    hosts = rows(cluster, "hosts")
    live_links = [h for h in rows(processes, "hosts") if flag(h["connected"])]
    links = {label(h["host"]): h for h in live_links}
    connected = [h for h in hosts if flag(h["connected"])]
    online = {label(h["host"]) for h in connected}
    if len(links) != len(live_links) or len(online) != len(connected) or online != set(links):
        issues.add("host_links_disagree")
    hosted, samples = {}, {}
    free = statics = 0
    for h in connected:
        link = links.get(h["host"])
        pid = number(h["pid"])
        if not pid or not link or link["pid"] != pid:
            issues.add("host_pid_disagrees")
        if not h.get("build"):
            gaps.add("host_build_missing")
        if h.get("metrics_age_s") is None or number(h["metrics_age_s"]) > 30:
            gaps.add("host_metrics_missing_or_over_30s")
        key = (h.get("node"), h.get("process"))
        proc = managed.get(key)
        if proc and proc[0] != pid:
            issues.add("supervisor_pid_disagrees")
        elif proc and proc[1]:
            samples[key] = proc[1]
        else:
            gaps.add("host_without_process_metrics")
        assigned = rows(h, "zones")
        slots = number(h["free_slots"])
        if slots != max(0, number(h["max_zones"]) - len(assigned)):
            issues.add("free_slot_counts_disagree")
        if slots and flag(h["accepting"]) and not flag(h["isolation"]):
            free += slots
        if number(h["busy_zones"]) != sum(flag(z["busy"]) for z in assigned):
            issues.add("busy_zone_counts_disagree")
        for z in assigned:
            identity = number(z["zone_id"]), number(z["instance_id"])
            if not identity[0]:
                gaps.add("host_zone_unassigned")
                continue
            if identity in hosted:
                issues.add("duplicate_hosted_zone_instance")
            hosted[identity] = (number(z["players"]), number(z.get("port", 0)))
            statics += flag(z["static"])
    if not connected:
        gaps.add("no_connected_zone_host")
    if hosted.keys() - world.keys():
        issues.add("hosted_zone_missing_in_world")
    if world.keys() - hosted.keys():
        gaps.add("world_zones_without_host_metrics")
    if any(world[k] != hosted[k] for k in world.keys() & hosted.keys()):
        issues.add("zone_port_or_player_counts_disagree")
    result.update(hosts_connected=len(connected), hosts_disconnected=len(hosts) - len(connected),
                  hosted_zones=len(hosted), hosted_static=statics, hosted_dynamic=len(hosted) - statics,
                  accepting_free_slots=free, host_processes_sampled=len(samples))
    # Multiple zones share one process. Never interpret placement weights as CPU.
    for i, metric in enumerate(("cpu_pct", "rss_kb", "uptime_s")):
        result["highest_host_" + metric] = max((s[i] for s in samples.values()), default=None)
    return {"counts_and_metrics": result, "gaps": sorted(gaps), "issues": sorted(issues)}


def main(argv, stdin):
    try:
        require(len(argv) <= 1)
        if argv:
            data = {}
            for name in ENDPOINTS:
                with (Path(argv[0]) / (name + ".json")).open("rb") as stream:
                    data[name] = parse(stream)
        else:
            data = parse(stdin)
        report = compare(data)
    except (ValueError, TypeError, KeyError, OSError, AttributeError, RecursionError, OverflowError):
        print('{"issues":["invalid_or_incomplete_capture"]}')
        return 2
    print(json.dumps(report, sort_keys=True))
    return int(bool(report["issues"]))


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:], sys.stdin.buffer))
