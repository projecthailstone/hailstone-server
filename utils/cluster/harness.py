#!/usr/bin/env python3
"""Generate a separate Hailstone Server test compose project without editing the single server."""
import argparse
import copy
import json
import os
import re
from pathlib import Path


def write(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")
    path.chmod(0o600)


def generate(root, build, release=None, fast_watchdog=False, warm_boot=False):
    runtime = root / "runtime"
    if release and (not re.fullmatch("[0-9a-f]{40}", release) or
                    not (runtime / "releases" / release / "release.json").is_file()):
        raise SystemExit("Expected a packaged Hailstone Server release SHA")
    project = root / "cluster"
    src = Path(__file__).resolve().parents[2]
    build.resolve().relative_to(src)
    if not (build / "hs-node").is_file():
        raise SystemExit("Build hs-node first")
    base = json.loads((runtime / "hailstorm.json").read_text())
    config = json.loads((runtime / "eqemu_config.json").read_text())
    address = config["server"]["world"]["address"]
    if not address or address != os.environ.get("SERVER_ADDRESS") or config["server"]["database"]["host"] != "db":
        raise SystemExit("Check SERVER_ADDRESS against the local test world and use the test database host db")
    nodes = ["control", "zonehost-a", "zonehost-b"]
    compose = {"name": "hailstorm-cluster", "services": {}, "networks": {
        "lan": {"internal": True, "ipam": {"config": [{"subnet": "10.77.0.0/24"}]}},
        "m1": {"ipam": {"config": [{"subnet": "10.78.0.0/24"}]}}, "m2": {}}}
    hosts = base["zone_host"]["hosts"]
    for i, name in enumerate(nodes[1:], 1):
        hosts[str(i)]["machine"] = name
        hosts["iso" + str(i)] = dict(hosts[str(i)], isolation=True, max_zones=1)
    for i, name in enumerate(nodes):
        ip = "10.77.0." + str(10+i)
        local = project / name
        mounts = [f"{src}:/src:ro", f"{runtime}:/server", f"{build.resolve()}:/server/wave-bin:ro"]
        for folder in ("state", "logs", "run"):
            (local / folder).mkdir(parents=True, exist_ok=True)
            mounts.append(f"{local / folder}:/server/{folder}")
        hs = copy.deepcopy(base)
        eq = copy.deepcopy(config)
        hs["control"]["host_listen"] = "10.77.0.10"
        target = "10.77.0.10:3011"
        node = hs["node"]
        node.update(id=name, machine=name, control=[target])
        hs["zone_host"]["defaults"]["control"] = target
        if warm_boot:
            hs.setdefault("cluster", {})["warm_boot"] = True
        if fast_watchdog:
            hs["zone_host"]["defaults"].update(stuck_alert_seconds=2, stuck_abort_seconds=4)
        if release:
            hs.setdefault("deploy", {}).update(canary_minutes=0, rollback_minutes=3)
        procs = {p["name"]: p for p in node["processes"]}
        if i:
            eq["server"]["world"]["tcp"]["ip"] = "10.77.0.10"
            span = "7000-7099" if i == 1 else "7100-7199"
            node["ports"] = span
            p = procs["zonehost-" + str(i)]
            p.pop("after", None)
            iso = dict(p, name="zonehost-iso"+str(i), args=["--host", "iso"+str(i), "--ports", "{ports}"], autostart=False)
            node["processes"] = [p, iso]
            ports = [f"{address}:{span}:{span}/udp"]
        else:
            procs["hs-control"].update(ready_tcp=target, bin="bin/hs-control", args=["--listen", "10.78.0.10"])
            node["processes"] = [procs["login"], procs["world"], dict(procs["world"], name="world-b"),
                                 procs["ucs"], procs["hs-control"]]
            ports = [f"{address}:{port}:{port}/udp" for port in (5998, 5999, 9000, 7778)]
            ports += [f"{address}:7778:7778/tcp", "127.0.0.1:3005:3010/tcp"]
        for p in node["processes"]:
            if release and p["name"] != "hs-control":
                p.update(bin=Path(p["bin"]).name, release=release)
            else:
                p["bin"] = p["bin"].replace("bin/", "wave-bin/", 1)
        for filename, data in [("hailstorm.json", hs), ("eqemu_config.json", eq)]:
            write(local / filename, data)
            mounts.append(f"{local / filename}:/server/{filename}:ro")
        compose["services"][name] = {
            "image": "hailstorm-server:24.04", "container_name": "hailstorm-" + name,
            "working_dir": "/server", "init": True, "restart": "unless-stopped",
            "command": ["/server/wave-bin/hs-node"], "stop_grace_period": "150s",
            "volumes": mounts, "ports": ports, "environment": {"HS_STATE_ADDRESS": ip},
            "networks": {"lan": {"ipv4_address": ip}, "m2" if i == 2 else "m1": {} if i else {"ipv4_address": "10.78.0.10"}}}
    write(project / "compose.json", compose)


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, help="Hailstone Server test-server directory")
    parser.add_argument("build", type=Path, help="Wave build/bin inside the server checkout")
    parser.add_argument("--release", help="signed starting release for deployment checks")
    parser.add_argument("--fast-watchdog", action="store_true", help="abort stuck test zones after four seconds")
    parser.add_argument("--warm-boot", action="store_true", help="use lease-aware world and bazaar recovery")
    args = parser.parse_args()
    generate(args.root.resolve(), args.build, args.release, args.fast_watchdog, args.warm_boot)
