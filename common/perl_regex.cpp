#include "common/perl_regex.h"

#include <unordered_map>

namespace hs::perlre {

namespace {

std::unordered_map<std::string, Regex>& Cache()
{
	thread_local std::unordered_map<std::string, Regex> cache;
	return cache;
}

} // namespace

std::string Translate(const std::string& rx, bool extended)
{
	std::string out;
	for (size_t i = 0; i < rx.size(); ++i) {
		char c = rx[i];
		if (extended && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
			continue;
		}
		if (extended && c == '#') {
			while (i < rx.size() && rx[i] != '\n') ++i;
			continue;
		}
		if (c == '\\' && i + 1 < rx.size()) {
			char n = rx[i + 1];
			if (n == 'A') { out += '^'; ++i; continue; }
			if (n == 'z' || n == 'Z') { out += '$'; ++i; continue; }
			if (n == 'h') { out += "[ \\t]"; ++i; continue; }
			out += c;
			out += n;
			++i;
			continue;
		}
		out += c;
	}
	return out;
}

Regex Compile(const std::string& rx, const std::string& flags, std::string& error)
{
	auto& cache = Cache();
	const auto key = flags + '\x01' + rx;
	auto it = cache.find(key);
	if (it != cache.end()) {
		return it->second;
	}
	auto f = std::regex::ECMAScript;
	if (flags.find('i') != std::string::npos) {
		f |= std::regex::icase;
	}
	Regex re;
	try {
		re = std::make_shared<const std::regex>(Translate(rx, flags.find('x') != std::string::npos), f);
	}
	catch (const std::regex_error& e) {
		error = e.what();
		return nullptr;
	}
	if (cache.size() >= kCacheMax) {
		cache.clear(); // patterns still in use stay alive through their shared_ptr
	}
	cache.emplace(key, re);
	return re;
}

bool Search(const char* begin, const char* end, const std::regex& re, std::cmatch* m)
{
	if (!Matchable(static_cast<size_t>(end - begin))) {
		return false;
	}
	if (m) {
		return std::regex_search(begin, end, *m, re);
	}
	return std::regex_search(begin, end, re);
}

size_t CacheSize() { return Cache().size(); }

void ClearCache() { Cache().clear(); }

} // namespace hs::perlre
