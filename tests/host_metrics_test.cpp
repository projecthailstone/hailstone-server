#include "hs-node/host_metrics.h"

#include <iostream>
#include <stdexcept>

using hs::node::HostMetrics;
using nlohmann::json;

static void Check(bool pass, const char* what)
{
	if (!pass) throw std::runtime_error(what);
}

int main() try
{
	HostMetrics metrics;
	const std::string stat = "cpu 10 0 0 10 0 0 0 0 0 0\n"
	                         "cpu0 9 0 0 1 0 0 0 0\ncpu2 1 0 0 9 0 0 0 0\n";
	const std::string mem = "MemTotal:  1000 kB\nMemFree: 100 kB\nMemAvailable: 750 kB\n";
	const std::string skip = "7 0 loop0 0 0 400 0 0 0 900\n8 1 sda1 0 0 200 0 0 0 20\n"
	                         "259 1 nvme0n1p1 0 0 300 0 0 0 555\n";
	const std::string disk = skip + "259 0 nvme0n1 1 0 100 0 1 0 200 0\n8 0 sda 1 0 0 0 1 0 0\n";
	const std::string net = "Inter-| Receive | Transmit\n lo: 40 0 0 0 0 0 0 0 40\n"
	                        " private0: 10 0 0 0 0 0 0 0 20\n";
	Check(metrics.Sample(0, stat, mem, disk, net) == json{{"memory_pct", 25.0}}, "first sample");
	const std::string next = "cpu 14 0 1 13 2 0 0 0 4 1\ncpu0 12 0 1 2 0 0 0 0\n"
	                         "cpu2 2 0 0 11 2 0 0 0\ncpu3 0 0 0 1 0 0 0 0\n";
	const auto sample = metrics.Sample(2500, next, mem, skip + "259 0 nvme0n1 1 0 105 0 1 0 210\n",
	                                   "private0: 210 0 0 0 0 0 0 0 220\nlo: 90 0 0 0 0 0 0 0 190\n");
	Check(sample == json{{"cpu_pct", 50.0}, {"cpu_cores", {80.0, nullptr, 20.0, nullptr}},
	                     {"memory_pct", 25.0}, {"disk_read_bps", 1024}, {"disk_write_bps", 2048},
	                     {"net_rx_bps", 100}, {"net_tx_bps", 140}}, "percentages, identities, units and sparse cores");
	Check(metrics.Sample(3500, stat, "", disk, net).empty(), "counter reset");
	Check(metrics.Sample(3500, next, "", disk, net).empty(), "zero elapsed");
	Check(metrics.Sample(3000, stat, "", disk, net).empty(), "backwards clock");
	Check(metrics.Sample(4000, stat, "", "8 0 sda 0 0 500 0 0 0 500", "eth0: 555 0 0 0 0 0 0 0 555").empty(),
	      "no CPU movement, replaced disk and interfaces");
	Check(metrics.Sample(5000, "", "", "", "").empty(), "unavailable");
	Check(metrics.Sample(6000, next, "", disk, net).empty(), "missing snapshot invalidates baseline");
	Check(metrics.Sample(7000, "cpu 10 0 -1 0 0 0 0 0", "MemAvailable: 20 kB\nMemTotal: 10 kB",
	                     "259 0 nvme0n1 1 0 junk 1 1 0 5", "lo: 1").empty(), "bad values omitted");

	HostMetrics limit;
	std::string sparse = "cpu1023 0 0 0 2 0 0 0 0\ncpu1024 0 0 0 2 0 0 0 0\n";
	limit.Sample(1, sparse, "", skip, "");
	auto max = limit.Sample(2, "cpu1023 1 0 0 2 0 0 0 0\ncpu1024 1 0 0 2 0 0 0 0\n", "", skip, "");
	Check(max.size() == 1 && max.at("cpu_cores").size() == 1024 &&
	      max.at("cpu_cores").at(1023) == 100, "core cap, loop and partition exclusion");

	HostMetrics steady;
	steady.Sample(2000, "", "", disk, net);
	Check(steady.Sample(3000, "", "", disk, net) ==
	      json{{"net_rx_bps", 0}, {"net_tx_bps", 0}, {"disk_read_bps", 0}, {"disk_write_bps", 0}},
	      "zero throughput is different from unavailable");
	Check(steady.Sample(4000, "", "", "",
	                    "lo: 0 0 0 0 0 0 0 0 0\nprivate0: 500 0 0 0 0 0 0 0 500").empty(),
	      "a growing aggregate cannot conceal an individual interface reset");
	std::cout << "PASS synthetic Linux host metrics\n";
	return 0;
}
catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
