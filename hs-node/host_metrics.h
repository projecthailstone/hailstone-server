#pragma once

#include "common/json/json.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

namespace hs::node {

// Linux /proc snapshot as seen by the supervisor. CPU and memory are host
// counters, not cgroup quotas. Network counters cover this network namespace.
// Device and interface identities stay in memory solely to detect resets.
class HostMetrics {
	using Json = nlohmann::json;
	using Cpu = std::array<uint64_t, 8>; // user nice system idle iowait irq softirq steal
	using Cpus = std::map<unsigned, Cpu>; // aggregate at 0, core N at N+1
	using Counters = std::map<std::string, std::array<uint64_t, 2>>;
	static constexpr unsigned MaxCores = 1024;

	uint64_t previous_ms = 0;
	Cpus cpus;
	Counters disks, interfaces;

	static bool Number(std::string_view text, uint64_t& n)
	{
		if (text.empty()) return false;
		auto end = text.data() + text.size();
		auto r = std::from_chars(text.data(), end, n);
		return r.ec == std::errc{} && r.ptr == end;
	}

	template<size_t N>
	static bool Fields(std::istream& in, std::array<uint64_t, N>& values)
	{
		std::string token;
		for (auto& n : values)
			if (!(in >> token) || !Number(token, n)) return false;
		return true;
	}

	static Cpus ReadCpus(const std::string& stat)
	{
		Cpus result;
		std::istringstream lines(stat);
		std::string line, name;
		while (std::getline(lines, line)) {
			std::istringstream fields(line);
			if (!(fields >> name) || !name.starts_with("cpu")) break;
			uint64_t core = 0;
			if (name != "cpu" && (!Number(std::string_view(name).substr(3), core) || core >= MaxCores)) continue;
			Cpu ticks{};
			// Linux guest time is already included in user and nice.
			if (Fields(fields, ticks)) result[name == "cpu" ? 0 : static_cast<unsigned>(core + 1)] = ticks;
		}
		return result;
	}

	static std::optional<double> Busy(const Cpu& now, const Cpu& before)
	{
		double total = 0, busy = 0;
		for (size_t i = 0; i < now.size(); ++i) {
			if (now[i] < before[i]) return {};
			const double delta = static_cast<double>(now[i] - before[i]);
			total += delta;
			if (i != 3 && i != 4) busy += delta;
		}
		if (!total) return {};
		return std::round(1000 * busy / total) / 10;
	}

	static void Memory(Json& out, const std::string& meminfo)
	{
		std::istringstream lines(meminfo);
		std::string line, name, value, unit;
		std::optional<uint64_t> total, available;
		while (std::getline(lines, line)) {
			std::istringstream fields(line);
			if (!(fields >> name) || (name != "MemTotal:" && name != "MemAvailable:")) continue;
			uint64_t n;
			if (!(fields >> value >> unit) || unit != "kB" || !Number(value, n)) return;
			(name == "MemTotal:" ? total : available) = n;
		}
		// Count memory the kernel considers available to applications as unused.
		if (total && *total && available && *available <= *total)
			out["memory_pct"] = std::round(1000.0 * (*total - *available) / *total) / 10;
	}

	// First recognized whole disk in diskstats order. Avoid counting both a
	// disk and its partitions, stacked devices, loop images or RAM disks.
	static bool WholeDisk(std::string_view name)
	{
		const auto digits = [](std::string_view s) {
			return !s.empty() && s.find_first_not_of("0123456789") == s.npos;
		};
		for (std::string_view prefix : {"sd", "vd", "xvd", "hd"}) {
			if (name.starts_with(prefix) && name.size() > prefix.size())
				return name.find_first_not_of("abcdefghijklmnopqrstuvwxyz", prefix.size()) == name.npos;
		}
		if (name.starts_with("mmcblk")) return digits(name.substr(6));
		if (!name.starts_with("nvme")) return false;
		auto separator = name.find('n', 4);
		return separator != name.npos && digits(name.substr(4, separator - 4)) && digits(name.substr(separator + 1));
	}

	static Counters ReadDisk(const std::string& diskstats)
	{
		std::istringstream lines(diskstats);
		std::string line, major_id, minor_id, name;
		while (std::getline(lines, line)) {
			std::istringstream fields(line);
			if (!(fields >> major_id >> minor_id >> name) || !WholeDisk(name)) continue;
			std::array<uint64_t, 7> stats{};
			uint64_t id;
			if (!Number(major_id, id) || !Number(minor_id, id) || !Fields(fields, stats)) return {};
			return {{major_id + ":" + minor_id + ":" + name, {stats[2], stats[6]}}};
		}
		return {};
	}

	static Counters ReadNetwork(const std::string& dev)
	{
		Counters result;
		std::istringstream lines(dev);
		std::string line;
		while (std::getline(lines, line)) {
			auto colon = line.rfind(':');
			if (colon == line.npos) continue; // column headers
			auto start = line.find_first_not_of(" \t");
			if (start >= colon) return {};
			std::istringstream fields(line.substr(colon + 1));
			std::array<uint64_t, 9> stats{};
			if (!Fields(fields, stats)) return {};
			result[line.substr(start, colon - start)] = {stats[0], stats[8]};
		}
		return result;
	}

	static void Rates(Json& out, const Counters& now, const Counters& before, uint64_t elapsed,
	                  unsigned unit, const char* read, const char* write)
	{
		if (!elapsed || now.empty() || now.size() != before.size()) return;
		double delta[2]{};
		for (const auto& [device, counters] : now) {
			auto old = before.find(device);
			if (old == before.end()) return;
			for (unsigned i = 0; i < 2; ++i) {
				if (counters[i] < old->second[i]) return;
				delta[i] += static_cast<double>(counters[i] - old->second[i]);
			}
		}
		for (unsigned i = 0; i < 2; ++i) {
			const double rate = std::round(delta[i] * unit * 1000.0 / elapsed);
			if (rate <= 9007199254740991.0) out[i ? write : read] = static_cast<uint64_t>(rate);
		}
	}

public:
	Json Sample(uint64_t monotonic_ms, const std::string& stat, const std::string& meminfo,
	            const std::string& diskstats, const std::string& dev)
	{
		Json out = Json::object();
		Memory(out, meminfo);
		const auto elapsed = monotonic_ms > previous_ms ? monotonic_ms - previous_ms : 0;
		auto next = ReadCpus(stat);
		Json cores = Json::array();
		for (const auto& [index, ticks] : next) {
			auto old = cpus.find(index);
			if (!elapsed || old == cpus.end()) continue;
			if (const auto pct = Busy(ticks, old->second)) {
				if (index == 0) out["cpu_pct"] = *pct;
				else cores[index - 1] = *pct;
			}
		}
		if (!cores.empty()) {
			// Keep core ids stable even when the highest CPU is new or reset.
			while (cores.size() < next.rbegin()->first) cores.push_back(nullptr);
			out["cpu_cores"] = std::move(cores);
		}
		cpus = std::move(next);
		auto disk = ReadDisk(diskstats);
		auto network = ReadNetwork(dev);
		// diskstats sectors always count 512 bytes. Sum all visible network
		// interfaces, including loopback, as the beta's aggregate view does.
		Rates(out, disk, disks, elapsed, 512, "disk_read_bps", "disk_write_bps");
		Rates(out, network, interfaces, elapsed, 1, "net_rx_bps", "net_tx_bps");
		disks = std::move(disk);
		interfaces = std::move(network);
		previous_ms = monotonic_ms;
		return out;
	}
};

} // namespace hs::node
