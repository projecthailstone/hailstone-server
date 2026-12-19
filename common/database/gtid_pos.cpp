#include "common/database/gtid_pos.h"

#include <algorithm>
#include <charconv>
#include <map>

namespace hs::db::gtid {

namespace {

std::string_view Trim(std::string_view s)
{
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\n' || s.front() == '\r')) {
		s.remove_prefix(1);
	}
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) {
		s.remove_suffix(1);
	}
	return s;
}

template <typename T>
bool Number(std::string_view s, T& out)
{
	if (s.empty() || s.size() > 20) {
		return false;
	}
	for (char c : s) {
		if (c < '0' || c > '9') {
			return false;
		}
	}
	const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
	return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

bool One(std::string_view s, Gtid& out)
{
	const auto a = s.find('-');
	if (a == std::string_view::npos) {
		return false;
	}
	const auto b = s.find('-', a + 1);
	if (b == std::string_view::npos || s.find('-', b + 1) != std::string_view::npos) {
		return false;
	}
	return Number(s.substr(0, a), out.domain) && Number(s.substr(a + 1, b - a - 1), out.server) &&
		Number(s.substr(b + 1), out.seq);
}

} // namespace

bool Parse(std::string_view text, std::vector<Gtid>& out)
{
	out.clear();
	if (text.size() > kMaxText) {
		return false;
	}
	text = Trim(text);
	if (text.empty()) {
		return true;
	}
	size_t at = 0;
	while (true) {
		const auto comma = text.find(',', at);
		const auto part  = Trim(text.substr(at, comma == std::string_view::npos ? std::string_view::npos : comma - at));
		Gtid       g;
		if (!One(part, g)) {
			out.clear();
			return false;
		}
		for (const auto& seen : out) {
			if (seen.domain == g.domain) {
				out.clear();
				return false;
			}
		}
		out.push_back(g);
		if (out.size() > kMaxDomains) {
			out.clear();
			return false;
		}
		if (comma == std::string_view::npos) {
			return true;
		}
		at = comma + 1;
	}
}

bool Valid(std::string_view text)
{
	std::vector<Gtid> g;
	return Parse(text, g);
}

std::string Format(std::vector<Gtid> entries)
{
	std::sort(entries.begin(), entries.end(), [](const Gtid& a, const Gtid& b) { return a.domain < b.domain; });
	std::string out;
	for (const auto& g : entries) {
		if (!out.empty()) {
			out += ',';
		}
		out += std::to_string(g.domain) + "-" + std::to_string(g.server) + "-" + std::to_string(g.seq);
	}
	return out;
}

std::string Merge(std::string_view a, std::string_view b)
{
	std::map<uint32_t, Gtid> by_domain;
	for (const auto text : {a, b}) {
		std::vector<Gtid> entries;
		if (!Parse(text, entries)) {
			continue;
		}
		for (const auto& g : entries) {
			auto [it, added] = by_domain.emplace(g.domain, g);
			if (!added && g.seq > it->second.seq) {
				it->second = g;
			}
		}
	}
	std::vector<Gtid> out;
	for (const auto& [d, g] : by_domain) {
		out.push_back(g);
	}
	if (out.size() > kMaxDomains) {
		out.resize(kMaxDomains);
	}
	return Format(std::move(out));
}

} // namespace hs::db::gtid
