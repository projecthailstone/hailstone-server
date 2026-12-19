/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "hs-control/http/static_files.h"

#include "common/json/json.hpp"

#include "fmt/format.h"
#include <sodium.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace hs::control::http {

namespace {

bool ReadWholeFile(const fs::path& path, size_t limit, std::string& out)
{
	std::ifstream f(path, std::ios::binary);
	if (!f) {
		return false;
	}
	std::ostringstream ss;
	ss << f.rdbuf();
	out = ss.str();
	return out.size() <= limit;
}

bool IsSha256Hex(const std::string& s)
{
	return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
		return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	});
}

std::string EscapeHtml(const std::string& in)
{
	std::string out;
	for (char c : in) {
		switch (c) {
			case '<': out += "&lt;"; break;
			case '>': out += "&gt;"; break;
			case '&': out += "&amp;"; break;
			case '"': out += "&quot;"; break;
			default: out += c;
		}
	}
	return out;
}

Response Page(int status, const std::string& title, const std::string& text)
{
	Response r;
	r.status = status;
	r.body   = fmt::format(
		"<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>{0}</title></head>"
		"<body><h1>{0}</h1><p>{1}</p></body></html>\n",
		EscapeHtml(title), EscapeHtml(text)
	);
	r.SetHeader("Content-Type", "text/html; charset=utf-8");
	r.SetHeader("Cache-Control", "no-store");
	return r;
}

} // namespace

std::string Sha256Hex(const std::string& data)
{
	unsigned char digest[crypto_hash_sha256_BYTES];
	crypto_hash_sha256(digest, reinterpret_cast<const unsigned char*>(data.data()), data.size());
	std::string out;
	out.reserve(sizeof(digest) * 2);
	for (unsigned char b : digest) {
		out += fmt::format("{:02x}", b);
	}
	return out;
}

std::optional<std::string> StaticFiles::NormalisePath(const std::string& raw_path)
{
	if (raw_path.empty() || raw_path.front() != '/') {
		return std::nullopt;
	}
	std::string lower(raw_path);
	std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return std::tolower(c); });
	if (lower.find("%2f") != std::string::npos || lower.find("%5c") != std::string::npos) {
		return std::nullopt;
	}
	auto decoded = PercentDecode(std::string_view(raw_path).substr(1));
	if (!decoded || decoded->find('\\') != std::string::npos) {
		return std::nullopt;
	}
	if (decoded->empty()) {
		return std::string();
	}
	for (auto segment : SplitPath(*decoded)) {
		if (segment.empty() || segment == "." || segment == "..") {
			return std::nullopt;
		}
	}
	return decoded;
}

std::string StaticFiles::ContentType(const std::string& path)
{
	static const std::map<std::string, std::string> types = {
		{".html", "text/html; charset=utf-8"},
		{".js", "text/javascript; charset=utf-8"},
		{".mjs", "text/javascript; charset=utf-8"},
		{".css", "text/css; charset=utf-8"},
		{".json", "application/json; charset=utf-8"},
		{".map", "application/json; charset=utf-8"},
		{".svg", "image/svg+xml"},
		{".png", "image/png"},
		{".ico", "image/x-icon"},
		{".woff2", "font/woff2"},
		{".woff", "font/woff"},
		{".txt", "text/plain; charset=utf-8"},
		{".wasm", "application/wasm"},
	};
	auto dot = path.rfind('.');
	if (dot != std::string::npos && path.find('/', dot) == std::string::npos) {
		std::string ext = path.substr(dot);
		std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
		auto it = types.find(ext);
		if (it != types.end()) {
			return it->second;
		}
	}
	return "application/octet-stream";
}

void StaticFiles::Load(const std::string& web_root, const std::string& build)
{
	m_state = State::NotBuilt;
	m_detail.clear();
	m_files.clear();
	m_build = build;
	m_gui_build.clear();

	std::error_code ec;
	const fs::path  manifest_path = fs::path(web_root) / "manifest.json";
	if (!fs::is_directory(web_root, ec) || !fs::exists(manifest_path, ec)) {
		m_detail = fmt::format("no GUI at {} (manifest.json missing)", web_root);
		return;
	}
	const fs::path root = fs::canonical(web_root, ec);
	if (ec) {
		m_detail = fmt::format("cannot resolve {}: {}", web_root, ec.message());
		return;
	}

	auto damaged = [this](std::string why) {
		m_state  = State::Damaged;
		m_detail = std::move(why);
		m_files.clear();
	};

	std::string text;
	if (!ReadWholeFile(manifest_path, 4u * 1024u * 1024u, text)) {
		damaged("manifest.json cannot be read or is over 4 MiB");
		return;
	}
	auto manifest = nlohmann::json::parse(text, nullptr, false);
	if (manifest.is_discarded() || !manifest.is_object() || !manifest.contains("build") ||
	    !manifest["build"].is_string() || !manifest.contains("files") || !manifest["files"].is_object()) {
		damaged("manifest.json is not {\"build\": \"...\", \"files\": {...}}");
		return;
	}
	m_gui_build = manifest["build"].get<std::string>();
	if (build.empty() || build == "unknown") {
		// hs-control does not know its own build (a container worktree build without HAILSTORM_BUILD_ID): every GUI
		// built the same way would also say "unknown", so a match would prove nothing.
		m_state  = State::WrongVersion;
		m_detail = fmt::format(
			"hs-control's build id is '{}', so no GUI can be matched to it (build with HAILSTORM_BUILD_ID set)", build
		);
		return;
	}
	if (m_gui_build != build) {
		m_state  = State::WrongVersion;
		m_detail = fmt::format("the GUI is build '{}', hs-control is build '{}'", m_gui_build, build);
		return;
	}

	size_t total = 0;
	for (auto it = manifest["files"].begin(); it != manifest["files"].end(); ++it) {
		const std::string& name = it.key();
		if (!it.value().is_string() || !IsSha256Hex(it.value().get<std::string>())) {
			damaged(fmt::format("manifest entry '{}' has no sha256", name));
			return;
		}
		auto norm = NormalisePath("/" + name);
		if (!norm || *norm != name || name.empty() || name == "manifest.json" ||
		    name.find('%') != std::string::npos) {
			damaged(fmt::format("manifest entry '{}' is not a plain relative path", name));
			return;
		}
		const fs::path real = fs::canonical(root / name, ec);
		if (ec) {
			damaged(fmt::format("'{}' is missing", name));
			return;
		}
		const auto rel = real.lexically_relative(root);
		if (rel.empty() || *rel.begin() == ".." || rel.is_absolute()) {
			damaged(fmt::format("'{}' leads outside {}", name, root.string()));
			return;
		}
		if (!fs::is_regular_file(real, ec)) {
			damaged(fmt::format("'{}' is not a file", name));
			return;
		}
		File file;
		if (!ReadWholeFile(real, kMaxTotalBytes, file.body)) {
			damaged(fmt::format("'{}' cannot be read", name));
			return;
		}
		total += file.body.size();
		if (total > kMaxTotalBytes) {
			damaged("the GUI's files are over 64 MiB");
			return;
		}
		if (Sha256Hex(file.body) != it.value().get<std::string>()) {
			damaged(fmt::format("'{}' does not match its hash in manifest.json", name));
			return;
		}
		file.content_type = ContentType(name);
		m_files.emplace(name, std::move(file));
	}
	if (!m_files.count("index.html")) {
		damaged("manifest.json lists no index.html");
		return;
	}
	m_state  = State::Ok;
	m_detail = fmt::format("{} files, build '{}'", m_files.size(), build);
}

Response StaticFiles::Serve(const std::string& raw_path) const
{
	switch (m_state) {
		case State::NotBuilt:
			return Page(
				503, "The admin GUI is not built",
				"This hs-control has no GUI files. The API and hsctl still work."
			);
		case State::WrongVersion:
			if (m_build.empty() || m_build == "unknown") {
				return Page(
					503, "Wrong GUI version",
					"This hs-control was built without a build id, so it cannot check that the GUI files come from "
					"the same build and does not serve them. Build it with HAILSTORM_BUILD_ID set (or from a git "
					"checkout). The API and hsctl still work."
				);
			}
			return Page(
				503, "Wrong GUI version",
				fmt::format(
					"The GUI files are build {} and this hs-control is build {}. Install the GUI from the same "
					"release. The API and hsctl still work.", m_gui_build, m_build
				)
			);
		case State::Damaged:
			return Page(
				503, "The admin GUI files are damaged",
				"The GUI files do not match their manifest. Reinstall them from the release. The API and hsctl "
				"still work."
			);
		case State::Ok:
			break;
	}

	auto norm = NormalisePath(raw_path);
	if (norm && norm->empty()) {
		norm = "index.html";
	}
	auto it = norm ? m_files.find(*norm) : m_files.end();
	if (it == m_files.end()) {
		return Page(404, "Not found", "There is no such page.");
	}
	Response r;
	r.status = 200;
	r.body   = it->second.body;
	r.SetHeader("Content-Type", it->second.content_type);
	// Vite names assets by their hash, so they never change under one name.
	r.SetHeader(
		"Cache-Control",
		it->first.rfind("assets/", 0) == 0 ? "public, max-age=31536000, immutable" : "no-cache"
	);
	return r;
}

} // namespace hs::control::http
