import contextlib
import io
import json
import tempfile
import unittest
from pathlib import Path

import compare_cluster as checker


def sample():
    world = [
        dict(zone_id=1, instance=0, players=1, port=7001, booting=False),
        dict(zone_id=1, instance=5, players=0, port=7002, booting=False),
        dict(zone_id=0, instance=0, players=0, port=7003, booting=False),
    ]
    host = dict(host="private-host", node="private-node", process="private-process", pid=77,
                accepting=True, connected=True, isolation=False, build="private-build",
                metrics_age_s=2, free_slots=2, max_zones=4, busy_zones=1,
                zones=[dict(zone_id=1, instance_id=0, players=1, port=7001, static=True, busy=True),
                       dict(zone_id=1, instance_id=5, players=0, port=7002, static=False, busy=False)])
    process = dict(name="private-process", pid=77, state="running", uptime_s=121,
                   memory=dict(cpu_pct=125.1, rss_kb=512))
    supervisor = dict(node="private-node", connected=True, compatible=True,
                      metrics_at=100, processes=[process])
    player = dict(id=10, name="private-character", state="in zone", level=1, zone=1, instance=0,
                  class_id=1, guild_id=0, race=1, client_version=1)
    return dict(status=dict(world=dict(connected=True), zones=world),
                cluster=dict(at=102, loaded=True, hosts=[host]),
                processes=dict(nodes=[supervisor], hosts=[dict(host="private-host", connected=True, pid=77)]),
                players=dict(total=1, rows=[player]))


class ClusterCheck(unittest.TestCase):
    def run_check(self, data, status=0, argv=None):
        stream = io.BytesIO(json.dumps(data).encode())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(checker.main(argv or [], stream), status)
        self.assertNotIn("private-", out.getvalue())
        return json.loads(out.getvalue())

    def test_dashboard_counts_instances_and_one_process_per_host(self):
        report = self.run_check(sample())
        self.assertEqual(report["issues"], [])
        self.assertEqual(report["gaps"], [])
        summary = report["counts_and_metrics"]
        for key in ("players_sampled", "multi_instance_zones", "sleeping", "ready_to_boot", "hosted_static",
                    "hosted_dynamic", "host_processes_sampled"):
            self.assertEqual(summary[key], 1)
        self.assertEqual(summary["highest_host_cpu_pct"], 125.1)

    def test_optional_host_fields(self):
        data = sample()
        node = data["processes"]["nodes"][0]
        node["system"] = dict(cpu_pct=0, cpu_cores=[None, 100], memory_pct=50.5, disk_read_bps=0,
                              disk_write_bps=3, net_rx_bps=5, net_tx_bps=0, hostname="private-host")
        for at, expected in ((100, 1), (1, 0)):
            node["metrics_at"] = at
            counts = self.run_check(data)["counts_and_metrics"]
            for kind in ("cpu", "core_samples", "memory", "disk_rates", "network_rates"):
                self.assertEqual(counts["nodes_with_" + kind], expected)
        for bad in (dict(cpu_pct=True), dict(cpu_cores=[101]), dict(net_rx_bps=-1), dict(memory_pct=101)):
            node["system"] = bad
            self.run_check(data, 2)

    def test_directory_and_envelopes(self):
        with tempfile.TemporaryDirectory() as folder:
            for key, body in sample().items():
                (Path(folder) / (key + ".json")).write_text(json.dumps({"data": body}))
            self.assertEqual(self.run_check({}, argv=[folder])["issues"], [])

    def test_malformed_responses_do_not_leak_values_or_paths(self):
        for data in [{"error": "private-detail"}, dict(sample(), status={"error": "private-status"}),
                     dict(sample(), players={"total": "private-count", "rows": []})]:
            self.assertEqual(self.run_check(data, 2)["issues"], ["invalid_or_incomplete_capture"])
        self.run_check({}, 2, ["private-missing-capture"])

    def test_transient_mismatch_and_stale_samples(self):
        data = sample()
        data["status"]["zones"] = []
        report = self.run_check(data, 1)
        self.assertIn("hosted_zone_missing_in_world", report["issues"])
        self.assertIn("world_player_counts_disagree", report["issues"])
        data = sample()
        data["processes"]["nodes"][0]["metrics_at"] = 1
        report = self.run_check(data)
        self.assertIn("host_without_process_metrics", report["gaps"])
        self.assertIsNone(report["counts_and_metrics"]["highest_host_cpu_pct"])
        data = sample()
        data["processes"]["nodes"][0]["processes"][0]["pid"] = 78
        report = self.run_check(data, 1)
        self.assertIn("supervisor_pid_disagrees", report["issues"])
        self.assertIsNone(report["counts_and_metrics"]["highest_host_rss_kb"])

    def test_zoning_and_incomplete_pages_are_explicit(self):
        data = sample()
        row = data["players"]["rows"][0]
        row["state"] = "zoning"
        self.assertIn("repeat_after_zoning", self.run_check(data)["gaps"])
        row["state"] = "in zone"
        data["players"] = [dict(total=51, rows=[dict(row, id=i + 1) for i in range(50)])]
        self.assertIn("capture_remaining_player_pages", self.run_check(data)["gaps"])
        data["players"].append(dict(total=51, rows=[dict(row, id=51)]))
        data["status"]["zones"][0]["players"] = 51
        data["cluster"]["hosts"][0]["zones"][0]["players"] = 51
        self.assertEqual(self.run_check(data)["gaps"], [])
        data["players"][1]["rows"][0]["id"] = 1
        self.run_check(data, 2)

    def test_unsupervised_and_disconnected_hosts_do_not_inflate_totals(self):
        data = sample()
        data["cluster"]["hosts"].append(dict(data["cluster"]["hosts"][0], host="private-old", connected=False))
        data["processes"]["nodes"][0]["connected"] = False
        report = self.run_check(data)
        self.assertEqual(report["counts_and_metrics"]["hosted_zones"], 2)
        self.assertEqual(report["counts_and_metrics"]["hosts_disconnected"], 1)
        self.assertIn("no_connected_supervisor", report["gaps"])
        self.assertIsNone(report["counts_and_metrics"]["highest_host_uptime_s"])


if __name__ == "__main__":
    unittest.main()
