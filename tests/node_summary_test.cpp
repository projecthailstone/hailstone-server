#include "hs-control/node_links.h"
#include "common/hs_node_system.h"

#include <iostream>
#include <stdexcept>

using Links = hs::control::NodeLinks;
using nlohmann::json;

int main() try
{
	const json detailed{{"os", "Linux"}, {"kernel", "6.12.30"}, {"arch", "x86_64"}, {"uptime_s", 42},
	                    {"cpu_count", 8}, {"platform", "ubuntu"}, {"platform_version", "24.04"},
	                    {"process_count", 38}};
	if (hs::node::LinuxSystem("6.12.30", "x86_64", 42, 8, "ubuntu", "24.04", 38) != detailed ||
	    hs::node::LinuxSystem("6.12.30", "x86_64", 42, 8, "Ubuntu Linux", "24.04 LTS", 1 << 21) !=
	        json({{"os", "Linux"}, {"kernel", "6.12.30"}, {"arch", "x86_64"}, {"uptime_s", 42}, {"cpu_count", 8}}))
		throw std::runtime_error("Linux system metadata bounds");
	Links::Node node;
	const json identity{{"os", "Linux"}, {"cpu_count", 4}, {"platform", "ubuntu"},
	                    {"platform_version", "24.04"}, {"process_count", 38}};
	auto input = identity;
	input.update(json{{"memory_pct", 0}, {"cpu_pct", 99.9}, {"cpu_cores", {0, 100, "private", nullptr}},
		{"disk_read_bps", 2}, {"disk_write_bps", -1}, {"net_rx_bps", 0}, {"net_tx_bps", 1ULL << 53},
		{"device", "private"}, {"hostname", "private"}});
	Links::ApplyHello(node, json{{"system", input}}, 10);
	if (node.system != identity) throw std::runtime_error("unexpected hello fields");
	Links::ApplyMetrics(node, json{{"system", input}}, 11);
	auto expected = identity;
	expected.update(json{{"memory_pct", 0}, {"cpu_pct", 99.9}, {"cpu_cores", {0, 100, nullptr, nullptr}},
		{"disk_read_bps", 2}, {"net_rx_bps", 0}});
	if (Links::NodeJson(node).at("system") != expected) throw std::runtime_error("sample filtering");
	input = identity;
	input["platform"] = "unsafe distro name";
	input["platform_version"] = "24.04 LTS";
	input["process_count"] = 1 << 21;
	input["cpu_pct"] = 100.1;
	input["memory_pct"] = -1;
	input["cpu_cores"] = json::array();
	input["cpu_cores"][1024] = 1;
	Links::ApplyMetrics(node, json{{"system", input}}, 12);
	if (node.system != json({{"os", "Linux"}, {"cpu_count", 4}}))
		throw std::runtime_error("invalid or stale fields");
	Links::ApplyMetrics(node, json::object(), 13);
	if (!node.system.is_null()) throw std::runtime_error("legacy report");
	std::cout << "PASS node host sample filtering and replacement\n";
}
catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
