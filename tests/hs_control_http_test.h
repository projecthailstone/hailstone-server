#pragma once

// hs-control slice M1 (docs/server/management.md, slice 1): Host and Origin rules, the request pipeline, the
// router, the open-route rate limit, the GUI's files (traversal, encoded paths, symlinks, manifest), the 8 MiB body
// limit through websocketpp's parser, the control config and the instance lock's answers.

#include "hs-control/api/api.h"
#include "hs-control/control_config.h"
#include "hs-control/http/router.h"
#include "hs-control/http/server.h"
#include "hs-control/http/static_files.h"

#include "common/event/event_loop.h"
#include "common/hs_named_lock.h"
#include "common/json/json.hpp"
#include "cppunit/cpptest.h"
#include "uv.h"

#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <atomic>
#include <thread>
#include <vector>

class HsControlHttpTest : public Test::Suite {
public:
	HsControlHttpTest()
	{
		TEST_ADD(HsControlHttpTest::HostTest);
		TEST_ADD(HsControlHttpTest::OriginTest);
		TEST_ADD(HsControlHttpTest::PipelineTest);
		TEST_ADD(HsControlHttpTest::RouterTest);
		TEST_ADD(HsControlHttpTest::RateLimitTest);
		TEST_ADD(HsControlHttpTest::PercentDecodeTest);
		TEST_ADD(HsControlHttpTest::StaticPathTest);
		TEST_ADD(HsControlHttpTest::StaticManifestTest);
		TEST_ADD(HsControlHttpTest::StaticSymlinkTest);
		TEST_ADD(HsControlHttpTest::WireTest);
		TEST_ADD(HsControlHttpTest::BodyLimitTest);
		TEST_ADD(HsControlHttpTest::SocketTest);
		TEST_ADD(HsControlHttpTest::ConnectionLimitTest);
		TEST_ADD(HsControlHttpTest::WebSocketLinkTest);
		TEST_ADD(HsControlHttpTest::AccessLogTest);
		TEST_ADD(HsControlHttpTest::ConfigTest);
		TEST_ADD(HsControlHttpTest::ListenAddressTest);
		TEST_ADD(HsControlHttpTest::LockTest);
	}

	~HsControlHttpTest() override
	{
		for (auto& d : m_dirs) {
			std::error_code ec;
			std::filesystem::remove_all(d, ec);
		}
	}

private:
	using Request     = hs::control::http::Request;
	using Response    = hs::control::http::Response;
	using Router      = hs::control::http::Router;
	using StaticFiles = hs::control::http::StaticFiles;
	using HttpServer  = hs::control::http::HttpServer;

	std::vector<std::filesystem::path> m_dirs;

	std::filesystem::path TempDir()
	{
		std::mt19937_64 rng{std::random_device{}()};
		auto dir = std::filesystem::temp_directory_path() / fmt::format("hs_control_test_{:x}", rng());
		std::filesystem::create_directories(dir);
		m_dirs.push_back(dir);
		return dir;
	}

	static void WriteFile(const std::filesystem::path& p, const std::string& body)
	{
		std::filesystem::create_directories(p.parent_path());
		std::ofstream f(p, std::ios::binary);
		f << body;
	}

	// A GUI folder: index.html, assets/app.js, and a manifest for `build` (an entry can be overridden).
	void MakeGui(const std::filesystem::path& root, const std::string& build,
	             const std::map<std::string, std::string>& extra_entries = {})
	{
		WriteFile(root / "index.html", "<!DOCTYPE html><title>hs</title>");
		WriteFile(root / "assets" / "app.js", "console.log(1)");
		nlohmann::json m;
		m["build"]                    = build;
		m["files"]["index.html"]      = hs::control::http::Sha256Hex("<!DOCTYPE html><title>hs</title>");
		m["files"]["assets/app.js"]   = hs::control::http::Sha256Hex("console.log(1)");
		for (auto& [k, v] : extra_entries) {
			m["files"][k] = v;
		}
		WriteFile(root / "manifest.json", m.dump());
	}

	static Request Make(const std::string& method, const std::string& target, std::optional<std::string> host,
	                    std::optional<std::string> origin = std::nullopt)
	{
		Request r;
		r.method    = method;
		auto q      = target.find('?');
		r.path      = target.substr(0, q);
		r.query     = q == std::string::npos ? "" : target.substr(q + 1);
		r.remote_ip = "127.0.0.1";
		if (host) r.headers["host"] = *host;
		if (origin) r.headers["origin"] = *origin;
		return r;
	}

	static Response Run(HttpServer& server, Request req)
	{
		Response out;
		out.status = -1;
		server.Process(req, [&out](Response r) { out = std::move(r); });
		return out;
	}

	static std::string ErrorCode(const Response& r)
	{
		auto j = nlohmann::json::parse(r.body, nullptr, false);
		if (j.is_discarded() || !j.contains("error")) {
			return "";
		}
		return j["error"].value("code", "");
	}

	void HostTest()
	{
		using hs::control::http::HostAllowed;
		TEST_ASSERT(HostAllowed("127.0.0.1"));
		TEST_ASSERT(HostAllowed("127.0.0.1:3005"));
		TEST_ASSERT(HostAllowed("localhost"));
		TEST_ASSERT(HostAllowed("localhost:3005"));
		TEST_ASSERT(HostAllowed("LocalHost:3010"));
		TEST_ASSERT(HostAllowed("[::1]"));
		TEST_ASSERT(HostAllowed("[::1]:3005"));

		TEST_ASSERT(!HostAllowed(""));
		TEST_ASSERT(!HostAllowed("evil.example"));
		TEST_ASSERT(!HostAllowed("evil.example:3005"));
		TEST_ASSERT(!HostAllowed("localhost.evil.example"));
		TEST_ASSERT(!HostAllowed("127.0.0.1.nip.io"));
		TEST_ASSERT(!HostAllowed("evil@localhost"));
		TEST_ASSERT(!HostAllowed("localhost:"));
		TEST_ASSERT(!HostAllowed("localhost:abc"));
		TEST_ASSERT(!HostAllowed("localhost:3005:1"));
		TEST_ASSERT(!HostAllowed("localhost, evil.example"));
		TEST_ASSERT(!HostAllowed("127.0.0.2"));
		TEST_ASSERT(!HostAllowed("0.0.0.0"));
		TEST_ASSERT(!HostAllowed("172.18.0.3:3010"));
		TEST_ASSERT(!HostAllowed("[::1"));
		TEST_ASSERT(!HostAllowed("[::1]x"));
		TEST_ASSERT(!HostAllowed("[::2]:3005"));
	}

	void OriginTest()
	{
		using hs::control::http::OriginAllowed;
		// No Origin: hsctl and curl.
		TEST_ASSERT(OriginAllowed(std::nullopt, "localhost:3005"));
		// Same scheme, host and port.
		TEST_ASSERT(OriginAllowed(std::string("http://localhost:3005"), "localhost:3005"));
		TEST_ASSERT(OriginAllowed(std::string("http://127.0.0.1:3005"), "127.0.0.1:3005"));
		// Spire through the same tunnel, one port off.
		TEST_ASSERT(!OriginAllowed(std::string("http://localhost:3004"), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string("https://localhost:3005"), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string("http://127.0.0.1:3005"), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string("http://localhost"), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string("null"), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string(""), "localhost:3005"));
		TEST_ASSERT(!OriginAllowed(std::string("http://evil.example"), "localhost:3005"));
	}

	void PipelineTest()
	{
		Router router;
		hs::control::api::RegisterHealth(router, "abc123");
		StaticFiles statics; // not loaded: NotBuilt
		HttpServer  server(router, statics);
		server.SetAccessLog(nullptr);

		auto ok = Run(server, Make("GET", "/api/v1/health", "localhost:3005"));
		TEST_ASSERT_EQUALS(200, ok.status);
		auto body = nlohmann::json::parse(ok.body, nullptr, false);
		TEST_ASSERT(!body.is_discarded());
		TEST_ASSERT(body["ok"] == true);
		TEST_ASSERT(body["build"] == "abc123");
		TEST_ASSERT(ok.FindHeader("Content-Security-Policy") != nullptr);
		TEST_ASSERT_EQUALS(std::string("nosniff"), *ok.FindHeader("X-Content-Type-Options"));
		TEST_ASSERT_EQUALS(std::string("no-referrer"), *ok.FindHeader("Referrer-Policy"));
		TEST_ASSERT_EQUALS(std::string("no-store"), *ok.FindHeader("Cache-Control"));
		TEST_ASSERT(ok.FindHeader("X-Request-Id") && ok.FindHeader("X-Request-Id")->size() == 16);

		// Same host and port as Origin: accepted.
		TEST_ASSERT_EQUALS(200, Run(server, Make("GET", "/api/v1/health", "localhost:3005",
		                                         std::string("http://localhost:3005"))).status);

		// DNS rebinding: a page on evil.example that resolves to 127.0.0.1.
		auto evil = Run(server, Make("GET", "/api/v1/health", std::string("evil.example")));
		TEST_ASSERT_EQUALS(403, evil.status);
		TEST_ASSERT_EQUALS(std::string("host_refused"), ErrorCode(evil));
		TEST_ASSERT(evil.FindHeader("X-Request-Id") != nullptr);
		// No Host at all.
		TEST_ASSERT_EQUALS(403, Run(server, Make("GET", "/api/v1/health", std::nullopt)).status);
		// Spire's page on the neighbouring port.
		auto cross = Run(server, Make("GET", "/api/v1/health", "localhost:3005", std::string("http://localhost:3004")));
		TEST_ASSERT_EQUALS(403, cross.status);
		TEST_ASSERT_EQUALS(std::string("origin_refused"), ErrorCode(cross));
		// The GUI's pages are guarded the same way.
		TEST_ASSERT_EQUALS(403, Run(server, Make("GET", "/", std::string("evil.example"))).status);

		// Chunked bodies: 411.
		auto chunked = Make("POST", "/api/v1/health", "localhost:3005");
		chunked.headers["transfer-encoding"] = "chunked";
		TEST_ASSERT_EQUALS(411, Run(server, chunked).status);

		// The GUI isn't built: a page that says so, the API still answers.
		auto gui = Run(server, Make("GET", "/", "127.0.0.1:3005"));
		TEST_ASSERT_EQUALS(503, gui.status);
		TEST_ASSERT(gui.body.find("not built") != std::string::npos);
		TEST_ASSERT(gui.FindHeader("Content-Security-Policy") != nullptr);
		TEST_ASSERT(gui.FindHeader("Content-Security-Policy") && gui.FindHeader("Content-Security-Policy")->find("media-src 'self' blob:;") != std::string::npos);
		TEST_ASSERT_EQUALS(405, Run(server, Make("POST", "/index.html", "127.0.0.1")).status);

		// Unknown API paths.
		auto missing = Run(server, Make("GET", "/api/v1/nothing", "localhost"));
		TEST_ASSERT_EQUALS(404, missing.status);
		TEST_ASSERT_EQUALS(std::string("not_found"), ErrorCode(missing));
		TEST_ASSERT_EQUALS(404, Run(server, Make("GET", "/api", "localhost")).status);
		TEST_ASSERT_EQUALS(404, Run(server, Make("GET", "/api/v2/health", "localhost")).status);
	}

	void RouterTest()
	{
		using hs::control::http::Access;
		Router router;
		std::string seen;
		auto handler = [&seen](const char* name) {
			return [&seen, name](Request& r, hs::control::http::Reply reply) {
				seen = name;
				for (auto& [k, v] : r.params) {
					seen += "|" + k + "=" + v;
				}
				reply(Response::Json(200, "{}"));
			};
		};
		router.Add("GET", "health", Access::Open, handler("health"));
		router.Add("GET", "changesets/{id}", Access::Open, handler("cs"));
		router.Add("PUT", "changesets/{id}/rows", Access::Open, handler("rows"));
		router.Add("DELETE", "changesets/{id}/rows", Access::Open, handler("delrows"));
		router.Add("GET", "audit", Access::Session, handler("audit"));

		auto find = [&](const char* method, const char* path) { return router.Find(method, path); };
		TEST_ASSERT(find("GET", "/api/v1/health").route != nullptr);
		TEST_ASSERT(find("GET", "/api/v1/health/").route == nullptr);
		TEST_ASSERT(find("GET", "/api/v1//health").route == nullptr);
		TEST_ASSERT(find("GET", "/api/v1/%68ealth").route == nullptr); // a literal must be written plainly
		TEST_ASSERT(find("GET", "/api/v1/Health").route == nullptr);
		TEST_ASSERT(find("GET", "/health").route == nullptr);

		auto m = find("GET", "/api/v1/changesets/42");
		TEST_ASSERT(m.route != nullptr);
		TEST_ASSERT_EQUALS(std::string("42"), m.params["id"]);
		m = find("GET", "/api/v1/changesets/a%20b");
		TEST_ASSERT(m.route != nullptr);
		TEST_ASSERT_EQUALS(std::string("a b"), m.params["id"]);
		TEST_ASSERT(find("GET", "/api/v1/changesets/%zz").route == nullptr);
		TEST_ASSERT(find("GET", "/api/v1/changesets/").route == nullptr);

		m = find("POST", "/api/v1/changesets/7/rows");
		TEST_ASSERT(m.route == nullptr);
		TEST_ASSERT_EQUALS(size_t(2), m.allowed_methods.size());

		// Dispatch: params reach the handler; 405 carries Allow; a session route without a bearer token answers 401.
		Request r;
		r.method = "PUT";
		r.path   = "/api/v1/changesets/7/rows";
		Response out;
		router.Dispatch(r, [&out](Response x) { out = std::move(x); });
		TEST_ASSERT_EQUALS(200, out.status);
		TEST_ASSERT_EQUALS(std::string("rows|id=7"), seen);

		r.method = "POST";
		router.Dispatch(r, [&out](Response x) { out = std::move(x); });
		TEST_ASSERT_EQUALS(405, out.status);
		TEST_ASSERT_EQUALS(std::string("PUT, DELETE"), *out.FindHeader("Allow"));

		seen.clear();
		r.method = "GET";
		r.path   = "/api/v1/audit";
		router.Dispatch(r, [&out](Response x) { out = std::move(x); });
		TEST_ASSERT_EQUALS(401, out.status);
		TEST_ASSERT(seen.empty());

		TEST_ASSERT_EQUALS(size_t(5), router.Routes().size());

		// Query parameters.
		Request q;
		q.query = "path=qeynos2%2FGuard_Bob.lua&q=a+b&flag&empty=";
		TEST_ASSERT_EQUALS(std::string("qeynos2/Guard_Bob.lua"), *q.QueryParam("path"));
		TEST_ASSERT_EQUALS(std::string("a b"), *q.QueryParam("q"));
		TEST_ASSERT_EQUALS(std::string(""), *q.QueryParam("flag"));
		TEST_ASSERT_EQUALS(std::string(""), *q.QueryParam("empty"));
		TEST_ASSERT(!q.QueryParam("none").has_value());
	}

	void RateLimitTest()
	{
		auto now   = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
		auto clock = [&now] { return now; };
		hs::control::http::OpenRateLimiter limiter(5.0, 20.0, clock);
		for (int i = 0; i < 5; ++i) {
			TEST_ASSERT(limiter.Allow("127.0.0.1"));
		}
		TEST_ASSERT(!limiter.Allow("127.0.0.1"));
		// Another address has its own bucket.
		TEST_ASSERT(limiter.Allow("10.0.0.2"));
		now += std::chrono::milliseconds(200);
		TEST_ASSERT(limiter.Allow("127.0.0.1"));
		TEST_ASSERT(!limiter.Allow("127.0.0.1"));

		// 20 a second in total.
		hs::control::http::OpenRateLimiter total(5.0, 20.0, clock);
		int allowed = 0;
		for (int a = 0; a < 10; ++a) {
			for (int i = 0; i < 5; ++i) {
				allowed += total.Allow(fmt::format("10.0.0.{}", a)) ? 1 : 0;
			}
		}
		TEST_ASSERT_EQUALS(20, allowed);
		now += std::chrono::seconds(1);
		TEST_ASSERT(total.Allow("10.0.0.99"));

		// Through the router: the open route answers 429 when the bucket is empty.
		Router router;
		hs::control::api::RegisterHealth(router, "b");
		router.SetOpenRateLimiter(std::make_shared<hs::control::http::OpenRateLimiter>(1.0, 20.0, clock));
		Request r;
		r.method    = "GET";
		r.path      = "/api/v1/health";
		r.remote_ip = "127.0.0.1";
		Response out;
		router.Dispatch(r, [&out](Response x) { out = std::move(x); });
		TEST_ASSERT_EQUALS(200, out.status);
		router.Dispatch(r, [&out](Response x) { out = std::move(x); });
		TEST_ASSERT_EQUALS(429, out.status);
		TEST_ASSERT_EQUALS(std::string("1"), *out.FindHeader("Retry-After"));
	}

	void PercentDecodeTest()
	{
		using hs::control::http::PercentDecode;
		TEST_ASSERT_EQUALS(std::string("a b"), *PercentDecode("a%20b"));
		TEST_ASSERT_EQUALS(std::string("a+b"), *PercentDecode("a+b"));
		TEST_ASSERT_EQUALS(std::string("a b"), *PercentDecode("a+b", true));
		TEST_ASSERT_EQUALS(std::string("/"), *PercentDecode("%2F"));
		TEST_ASSERT(!PercentDecode("%").has_value());
		TEST_ASSERT(!PercentDecode("%2").has_value());
		TEST_ASSERT(!PercentDecode("%zz").has_value());
		TEST_ASSERT(!PercentDecode("a%00b").has_value());
	}

	void StaticPathTest()
	{
		auto N = [](const char* p) { return StaticFiles::NormalisePath(p); };
		TEST_ASSERT_EQUALS(std::string(""), *N("/"));
		TEST_ASSERT_EQUALS(std::string("index.html"), *N("/index.html"));
		TEST_ASSERT_EQUALS(std::string("assets/app.js"), *N("/assets/app.js"));
		TEST_ASSERT_EQUALS(std::string("assets/a b.js"), *N("/assets/a%20b.js"));
		TEST_ASSERT(!N("/../etc/passwd").has_value());
		TEST_ASSERT(!N("/assets/../../etc/passwd").has_value());
		TEST_ASSERT(!N("/%2e%2e/etc/passwd").has_value());
		TEST_ASSERT(!N("/%2E%2E/etc/passwd").has_value());
		TEST_ASSERT(!N("/assets/%2F..%2Fsecret").has_value());
		TEST_ASSERT(!N("/assets%2fapp.js").has_value());
		TEST_ASSERT(!N("/assets%5capp.js").has_value());
		TEST_ASSERT(!N("/assets\\app.js").has_value());
		TEST_ASSERT(!N("/./index.html").has_value());
		TEST_ASSERT(!N("//index.html").has_value());
		TEST_ASSERT(!N("/assets/").has_value());
		TEST_ASSERT(!N("/index.html%00.js").has_value());
		TEST_ASSERT(!N("index.html").has_value());

		TEST_ASSERT_EQUALS(std::string("text/html; charset=utf-8"), StaticFiles::ContentType("index.html"));
		TEST_ASSERT_EQUALS(std::string("text/javascript; charset=utf-8"), StaticFiles::ContentType("assets/x.JS"));
		TEST_ASSERT_EQUALS(std::string("application/octet-stream"), StaticFiles::ContentType("a.b/noext"));
	}

	void StaticManifestTest()
	{
		// Missing folder: not built.
		StaticFiles none;
		none.Load((TempDir() / "nothing").string(), "b1");
		TEST_ASSERT(none.GetState() == StaticFiles::State::NotBuilt);
		TEST_ASSERT_EQUALS(503, none.Serve("/").status);

		// A good GUI.
		auto root = TempDir();
		MakeGui(root, "b1");
		WriteFile(root / "secret.txt", "not listed");
		StaticFiles ok;
		ok.Load(root.string(), "b1");
		TEST_ASSERT(ok.GetState() == StaticFiles::State::Ok);
		TEST_ASSERT_EQUALS(size_t(2), ok.FileCount());
		auto index = ok.Serve("/");
		TEST_ASSERT_EQUALS(200, index.status);
		TEST_ASSERT_EQUALS(std::string("<!DOCTYPE html><title>hs</title>"), index.body);
		TEST_ASSERT_EQUALS(std::string("text/html; charset=utf-8"), *index.FindHeader("Content-Type"));
		TEST_ASSERT_EQUALS(std::string("no-cache"), *index.FindHeader("Cache-Control"));
		auto js = ok.Serve("/assets/app.js");
		TEST_ASSERT_EQUALS(200, js.status);
		TEST_ASSERT(js.FindHeader("Cache-Control")->find("immutable") != std::string::npos);
		// Only listed files: not the manifest, not a file beside them, nothing above the folder.
		TEST_ASSERT_EQUALS(404, ok.Serve("/secret.txt").status);
		TEST_ASSERT_EQUALS(404, ok.Serve("/manifest.json").status);
		TEST_ASSERT_EQUALS(404, ok.Serve("/../secret.txt").status);
		TEST_ASSERT_EQUALS(404, ok.Serve("/%2e%2e/secret.txt").status);
		TEST_ASSERT_EQUALS(404, ok.Serve("/assets/..%2Fsecret.txt").status);
		TEST_ASSERT_EQUALS(404, ok.Serve("/index.html/").status);

		// Another build's GUI: the wrong-version page.
		StaticFiles wrong;
		wrong.Load(root.string(), "b2");
		TEST_ASSERT(wrong.GetState() == StaticFiles::State::WrongVersion);
		auto page = wrong.Serve("/");
		TEST_ASSERT_EQUALS(503, page.status);
		TEST_ASSERT(page.body.find("Wrong GUI version") != std::string::npos);
		TEST_ASSERT(page.body.find("b1") != std::string::npos);
		TEST_ASSERT_EQUALS(503, wrong.Serve("/assets/app.js").status);

		// hs-control without a build id: nothing matches, not even a GUI that also says "unknown".
		auto unknown = TempDir();
		MakeGui(unknown, "unknown");
		for (const std::string id : {"unknown", ""}) {
			StaticFiles u;
			u.Load(unknown.string(), id);
			TEST_ASSERT(u.GetState() == StaticFiles::State::WrongVersion);
			auto upage = u.Serve("/");
			TEST_ASSERT_EQUALS(503, upage.status);
			TEST_ASSERT(upage.body.find("HAILSTORM_BUILD_ID") != std::string::npos);
		}

		// A file changed after the build: damaged.
		auto changed = TempDir();
		MakeGui(changed, "b1");
		WriteFile(changed / "assets" / "app.js", "console.log(2)");
		StaticFiles damaged;
		damaged.Load(changed.string(), "b1");
		TEST_ASSERT(damaged.GetState() == StaticFiles::State::Damaged);
		TEST_ASSERT_EQUALS(503, damaged.Serve("/").status);

		// A manifest that names a path above the folder, or a missing file, or is not JSON.
		auto outside = TempDir();
		MakeGui(outside, "b1", {{"../secret.txt", std::string(64, 'a')}});
		StaticFiles out1;
		out1.Load(outside.string(), "b1");
		TEST_ASSERT(out1.GetState() == StaticFiles::State::Damaged);

		auto missing = TempDir();
		MakeGui(missing, "b1", {{"assets/gone.js", std::string(64, 'a')}});
		StaticFiles out2;
		out2.Load(missing.string(), "b1");
		TEST_ASSERT(out2.GetState() == StaticFiles::State::Damaged);

		auto bad = TempDir();
		WriteFile(bad / "manifest.json", "{\"build\": 5}");
		StaticFiles out3;
		out3.Load(bad.string(), "b1");
		TEST_ASSERT(out3.GetState() == StaticFiles::State::Damaged);

		// No index.html listed.
		auto noindex = TempDir();
		WriteFile(noindex / "a.js", "x");
		WriteFile(noindex / "manifest.json",
		          fmt::format("{{\"build\":\"b1\",\"files\":{{\"a.js\":\"{}\"}}}}", hs::control::http::Sha256Hex("x")));
		StaticFiles out4;
		out4.Load(noindex.string(), "b1");
		TEST_ASSERT(out4.GetState() == StaticFiles::State::Damaged);
	}

	void StaticSymlinkTest()
	{
#ifndef _WIN32
		namespace fs = std::filesystem;
		auto base   = TempDir();
		auto root   = base / "web";
		auto secret = base / "secret.txt";
		WriteFile(secret, "secret");

		// A listed file that is a symlink out of the folder: refused at load.
		MakeGui(root, "b1", {{"assets/leak.txt", hs::control::http::Sha256Hex("secret")}});
		std::error_code ec;
		fs::create_symlink(secret, root / "assets" / "leak.txt", ec);
		TEST_ASSERT(!ec);
		StaticFiles leak;
		leak.Load(root.string(), "b1");
		TEST_ASSERT(leak.GetState() == StaticFiles::State::Damaged);

		// A listed directory symlink out of the folder: refused too.
		auto root2 = base / "web2";
		auto other = base / "other";
		WriteFile(other / "x.js", "x");
		MakeGui(root2, "b1", {{"lib/x.js", hs::control::http::Sha256Hex("x")}});
		fs::create_directory_symlink(other, root2 / "lib", ec);
		TEST_ASSERT(!ec);
		StaticFiles leak2;
		leak2.Load(root2.string(), "b1");
		TEST_ASSERT(leak2.GetState() == StaticFiles::State::Damaged);

		// An unlisted symlink is never served.
		auto root3 = base / "web3";
		MakeGui(root3, "b1");
		fs::create_symlink(secret, root3 / "leak.txt", ec);
		StaticFiles fine;
		fine.Load(root3.string(), "b1");
		TEST_ASSERT(fine.GetState() == StaticFiles::State::Ok);
		TEST_ASSERT_EQUALS(404, fine.Serve("/leak.txt").status);

		// The web root itself may be a symlink (a release folder swapped by a link).
		auto link_root = base / "current";
		fs::create_directory_symlink(root3, link_root, ec);
		StaticFiles via_link;
		via_link.Load(link_root.string(), "b1");
		TEST_ASSERT(via_link.GetState() == StaticFiles::State::Ok);
#endif
	}

	// A connection through websocketpp's parser: raw bytes in, raw bytes out.
	struct Wire {
		std::string out;
		bool        closed = false;
		std::shared_ptr<HttpServer::Stream> stream;
	};

	static void Open(HttpServer& server, Wire& w)
	{
		w.stream = server.Open(
			"127.0.0.1", [&w](const char* d, size_t n) { w.out.append(d, n); }, [&w] { w.closed = true; }
		);
	}

	void WireTest()
	{
		Router router;
		hs::control::api::RegisterHealth(router, "wire1");
		StaticFiles statics;
		HttpServer  server(router, statics);
		server.SetAccessLog(nullptr);

		Wire w;
		Open(server, w);
		std::string req = "GET /api/v1/health HTTP/1.1\r\nHost: localhost:3005\r\n\r\n";
		// In two pieces, as TCP may deliver it.
		w.stream->Feed(req.data(), 10);
		TEST_ASSERT(w.out.empty());
		w.stream->Feed(req.data() + 10, req.size() - 10);
		TEST_ASSERT(w.out.rfind("HTTP/1.1 200", 0) == 0);
		TEST_ASSERT(w.out.find("\"build\":\"wire1\"") != std::string::npos);
		TEST_ASSERT(w.out.find("X-Request-Id: ") != std::string::npos);
		TEST_ASSERT(w.out.find("Content-Security-Policy: default-src 'self'") != std::string::npos);
		// One request per connection.
		TEST_ASSERT(w.closed);
		w.stream->PeerClosed();

		Wire evil;
		Open(server, evil);
		std::string bad = "GET /api/v1/health HTTP/1.1\r\nHost: evil.example\r\n\r\n";
		evil.stream->Feed(bad.data(), bad.size());
		TEST_ASSERT(evil.out.rfind("HTTP/1.1 403", 0) == 0);
		TEST_ASSERT(evil.out.find("host_refused") != std::string::npos);

		Wire cross;
		Open(server, cross);
		std::string c = "GET /api/v1/health HTTP/1.1\r\nHost: localhost:3005\r\nOrigin: http://localhost:3004\r\n\r\n";
		cross.stream->Feed(c.data(), c.size());
		TEST_ASSERT(cross.out.rfind("HTTP/1.1 403", 0) == 0);
		TEST_ASSERT(cross.out.find("origin_refused") != std::string::npos);

		// A WebSocket upgrade: none in this slice.
		Wire ws;
		Open(server, ws);
		std::string up =
			"GET /api/v1/ws HTTP/1.1\r\nHost: localhost:3005\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
			"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
		ws.stream->Feed(up.data(), up.size());
		TEST_ASSERT(ws.out.rfind("HTTP/1.1 101", 0) != 0);
		TEST_ASSERT(ws.out.rfind("HTTP/1.1 4", 0) == 0);

		// A deferred answer (a worker's result) goes out when the handler replies later.
		hs::control::http::Reply later;
		router.Add("GET", "slow", hs::control::http::Access::Open,
		           [&later](Request&, hs::control::http::Reply reply) { later = std::move(reply); });
		Wire slow;
		Open(server, slow);
		std::string s = "GET /api/v1/slow HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
		slow.stream->Feed(s.data(), s.size());
		TEST_ASSERT(slow.out.empty());
		TEST_ASSERT(later != nullptr);
		later(Response::Json(202, "{\"later\":true}"));
		TEST_ASSERT(slow.out.rfind("HTTP/1.1 202", 0) == 0);
		TEST_ASSERT(slow.out.find("{\"later\":true}") != std::string::npos);
		TEST_ASSERT(slow.closed);
	}

	void BodyLimitTest()
	{
		Router router;
		std::string got;
		router.Add("POST", "echo", hs::control::http::Access::Open,
		           [&got](Request& r, hs::control::http::Reply reply) {
			           got = r.body;
			           reply(Response::Json(200, "{}"));
		           });
		StaticFiles statics;
		HttpServer  server(router, statics);
		server.SetAccessLog(nullptr);

		// Over 8 MiB: refused by the parser before any body is read.
		Wire big;
		Open(server, big);
		std::string head = fmt::format(
			"POST /api/v1/echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: {}\r\n\r\n", 8u * 1024u * 1024u + 1u
		);
		big.stream->Feed(head.data(), head.size());
		TEST_ASSERT(big.out.rfind("HTTP/1.1 413", 0) == 0);
		TEST_ASSERT(got.empty());

		// Exactly 8 MiB: accepted, body intact.
		Wire full;
		Open(server, full);
		std::string body(8u * 1024u * 1024u, 'x');
		std::string req = fmt::format(
			"POST /api/v1/echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: {}\r\n\r\n", body.size()
		) + body;
		for (size_t off = 0; off < req.size(); off += 65536) {
			full.stream->Feed(req.data() + off, std::min<size_t>(65536, req.size() - off));
		}
		TEST_ASSERT(full.out.rfind("HTTP/1.1 200", 0) == 0);
		TEST_ASSERT_EQUALS(body.size(), got.size());

		// Chunked: 411 (websocketpp would otherwise drop the body silently).
		got = "unset";
		Wire chunked;
		Open(server, chunked);
		std::string c = "POST /api/v1/echo HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
		                "3\r\nabc\r\n0\r\n\r\n";
		chunked.stream->Feed(c.data(), c.size());
		TEST_ASSERT(chunked.out.rfind("HTTP/1.1 411", 0) == 0);
		TEST_ASSERT_EQUALS(std::string("unset"), got);
	}

#ifndef _WIN32
	// A connected socket to 127.0.0.1:port (-1 on failure), reads timing out after `timeout_s`.
	static int RawConnect(int port, int timeout_s = 5, int rcvbuf = 0)
	{
		int fd = ::socket(AF_INET, SOCK_STREAM, 0);
		if (rcvbuf > 0) {
			setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
		}
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_port   = htons(static_cast<uint16_t>(port));
		inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
		timeval tv{timeout_s, 0};
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
			::close(fd);
			return -1;
		}
		return fd;
	}

	static void RunLoopFor(std::chrono::milliseconds span)
	{
		auto* loop     = EQ::EventLoop::Get().Handle();
		auto  deadline = std::chrono::steady_clock::now() + span;
		while (std::chrono::steady_clock::now() < deadline) {
			uv_run(loop, UV_RUN_NOWAIT);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

	// True when the server has closed `fd` (a read gives EOF or a reset rather than timing out).
	static bool ServerClosed(int fd)
	{
		char buf[4096];
		while (true) {
			auto n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
			if (n > 0) continue;
			if (n == 0) return true;
			return errno != EAGAIN && errno != EWOULDBLOCK;
		}
	}

	// One request over a real socket: sends `request`, reads until the server closes.
	static std::string Exchange(int port, const std::string& request)
	{
		int fd = RawConnect(port);
		if (fd < 0) {
			return "connect failed";
		}
		size_t sent = 0;
		while (sent < request.size()) {
			auto n = ::send(fd, request.data() + sent, request.size() - sent, 0);
			if (n <= 0) break;
			sent += static_cast<size_t>(n);
		}
		std::string out;
		char        buf[65536];
		while (true) {
			auto n = ::recv(fd, buf, sizeof(buf), 0);
			if (n <= 0) break;
			out.append(buf, static_cast<size_t>(n));
		}
		::close(fd);
		return out;
	}
#endif

	// The libuv listener: a real connection, the answer flushed before the close (a 1 MiB body), and a refused
	// listen address.
	void SocketTest()
	{
#ifndef _WIN32
		Router router;
		hs::control::api::RegisterHealth(router, "sock1");
		const std::string big(1024 * 1024, 'z');
		router.Add("GET", "big", hs::control::http::Access::Open,
		           [&big](Request&, hs::control::http::Reply reply) { reply(Response::Json(200, big)); });
		StaticFiles statics;
		std::string error;
		{
			HttpServer server(router, statics);
			server.SetAccessLog(nullptr);
			TEST_ASSERT(server.Listen("127.0.0.1", 0, error));
			const int port = server.BoundPort();
			TEST_ASSERT(port > 0);
			{
				struct sigaction sa{};
				sigaction(SIGPIPE, nullptr, &sa);
				TEST_ASSERT(sa.sa_handler == SIG_IGN); // Listen ignores SIGPIPE
			}

			auto run = [&](const std::string& req) {
				std::string       answer;
				std::atomic<bool> done{false}; // read by this thread while the client thread sets it (TSan)
				std::thread client([&] {
					answer = Exchange(port, req);
					done   = true;
				});
				auto* loop     = EQ::EventLoop::Get().Handle();
				auto  deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				while (!done && std::chrono::steady_clock::now() < deadline) {
					uv_run(loop, UV_RUN_NOWAIT);
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				client.join();
				return answer;
			};

			auto health = run("GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
			TEST_ASSERT(health.rfind("HTTP/1.1 200", 0) == 0);
			TEST_ASSERT(health.find("\"build\":\"sock1\"") != std::string::npos);

			auto large = run("GET /api/v1/big HTTP/1.1\r\nHost: localhost\r\n\r\n");
			TEST_ASSERT(large.rfind("HTTP/1.1 200", 0) == 0);
			auto body_at = large.find("\r\n\r\n");
			TEST_ASSERT(body_at != std::string::npos);
			TEST_ASSERT_EQUALS(big.size(), large.size() - body_at - 4);

			auto evil = run("GET /api/v1/health HTTP/1.1\r\nHost: evil.example\r\n\r\n");
			TEST_ASSERT(evil.rfind("HTTP/1.1 403", 0) == 0);

			// Peers that reset (SO_LINGER 0) right after sending: the answer's writes land on a reset socket, which
			// raises SIGPIPE unless it is ignored. The server must survive and answer the next request.
			// The client's small receive buffer keeps most of the answer queued in the server when the reset arrives.
			for (int i = 0; i < 10; ++i) {
				int fd = RawConnect(port, 5, 4096);
				TEST_ASSERT(fd >= 0);
				const std::string req = "GET /api/v1/huge HTTP/1.1\r\nHost: localhost\r\n\r\n";
				(void) ::send(fd, req.data(), req.size(), MSG_NOSIGNAL);
				RunLoopFor(std::chrono::milliseconds(5)); // the answer starts: part written, the rest queued
				linger lg{1, 0};
				setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof(lg));
				::close(fd);
				RunLoopFor(std::chrono::milliseconds(5));
			}
			auto after_reset = run("GET /api/v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
			TEST_ASSERT(after_reset.rfind("HTTP/1.1 200", 0) == 0);

			// The same port again: refused with a reason.
			HttpServer second(router, statics);
			std::string second_error;
			TEST_ASSERT(!second.Listen("127.0.0.1", port, second_error));
			TEST_ASSERT(!second_error.empty());
			server.Close();
		}
		HttpServer bad(router, statics);
		TEST_ASSERT(!bad.Listen("not-an-address", 0, error));
		// Let the closed handles finish.
		for (int i = 0; i < 10; ++i) {
			uv_run(EQ::EventLoop::Get().Handle(), UV_RUN_NOWAIT);
		}
#endif
	}

	// The per-address connection cap and the header timeout, over real sockets.
	void ConnectionLimitTest()
	{
#ifndef _WIN32
		Router router;
		hs::control::api::RegisterHealth(router, "lim1");
		StaticFiles         statics;
		HttpServer::Options o;
		o.max_connections_per_address = 2;
		o.header_timeout_ms           = 150;
		o.request_timeout_ms          = 60000;
		o.sweep_interval_ms           = 20;
		std::string error;
		{
			HttpServer server(router, statics, o);
			server.SetAccessLog(nullptr);
			TEST_ASSERT(server.Listen("127.0.0.1", 0, error));
			const int port = server.BoundPort();

			// Three idle connections from one address: the third is closed at once.
			int a = RawConnect(port), b = RawConnect(port), c = RawConnect(port);
			TEST_ASSERT(a >= 0 && b >= 0 && c >= 0);
			RunLoopFor(std::chrono::milliseconds(40));
			TEST_ASSERT_EQUALS(size_t(2), server.ConnectionCount());
			TEST_ASSERT(ServerClosed(c));
			TEST_ASSERT(!ServerClosed(a));

			// `b` sends its headers (a body still to come): the header timeout does not apply to it.
			std::string head = "POST /api/v1/health HTTP/1.1\r\nHost: localhost\r\nContent-Length: 10\r\n\r\n";
			(void) ::send(b, head.data(), head.size(), MSG_NOSIGNAL);
			RunLoopFor(std::chrono::milliseconds(300));
			// `a` never sent its headers: closed by the header timeout; `b` waits on.
			TEST_ASSERT(ServerClosed(a));
			TEST_ASSERT(!ServerClosed(b));
			TEST_ASSERT_EQUALS(size_t(1), server.ConnectionCount());

			// A slot freed: the same address may connect again.
			int d = RawConnect(port);
			RunLoopFor(std::chrono::milliseconds(40));
			TEST_ASSERT_EQUALS(size_t(2), server.ConnectionCount());
			TEST_ASSERT(!ServerClosed(d));
			for (int fd : {a, b, c, d}) {
				::close(fd);
			}
			RunLoopFor(std::chrono::milliseconds(40));
			TEST_ASSERT_EQUALS(size_t(0), server.ConnectionCount());
			server.Close();
		}
		RunLoopFor(std::chrono::milliseconds(10));
#endif
	}

	// Upgraded WebSockets over real sockets (slice M7): counted apart from HTTP connections, pinged when quiet,
	// dropped when the peer stays silent, and a close handshake the peer never answers ends anyway.
	void WebSocketLinkTest()
	{
#ifndef _WIN32
		struct Handler : hs::control::http::WebSocketHandler {
			std::map<uint64_t, Peer> peers;
			std::vector<uint64_t>    closed;
			uint64_t                 next = 1;
			uint64_t Accept(const hs::control::http::Request&, Peer p, int&, std::string&) override
			{
				peers[next] = std::move(p);
				return next++;
			}
			void OnText(uint64_t, const std::string&) override {}
			void OnClosed(uint64_t id) override { closed.push_back(id); }
		};
		const std::string upgrade =
			"GET /api/v1/ws?ticket=t HTTP/1.1\r\nHost: localhost:3005\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
			"Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
		auto read_some = [](int fd) {
			std::string got;
			char        buf[4096];
			while (true) {
				auto n = ::recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
				if (n <= 0) {
					break;
				}
				got.append(buf, static_cast<size_t>(n));
			}
			return got;
		};

		Router router;
		hs::control::api::RegisterHealth(router, "wsl1");
		StaticFiles         statics;
		HttpServer::Options o;
		o.max_connections_per_address = 1;
		o.max_ws_per_address          = 2;
		o.sweep_interval_ms           = 10;
		o.ws_ping_interval_ms         = 60;
		o.ws_idle_timeout_ms          = 250;
		o.ws_close_timeout_ms         = 100;
		Handler     handler;
		std::string error;
		{
			HttpServer server(router, statics, o);
			server.SetAccessLog(nullptr);
			server.SetWebSocketHandler(&handler);
			TEST_ASSERT(server.Listen("127.0.0.1", 0, error));
			const int port = server.BoundPort();

			// a WebSocket does not take the address's one HTTP slot
			int a = RawConnect(port);
			(void) ::send(a, upgrade.data(), upgrade.size(), MSG_NOSIGNAL);
			RunLoopFor(std::chrono::milliseconds(30));
			TEST_ASSERT(read_some(a).rfind("HTTP/1.1 101", 0) == 0);
			int h = RawConnect(port);
			RunLoopFor(std::chrono::milliseconds(30));
			TEST_ASSERT(!ServerClosed(h));
			::close(h);
			RunLoopFor(std::chrono::milliseconds(20)); // h's slot is free again

			// a second WebSocket fits, a third is over the WebSocket cap
			int b = RawConnect(port);
			(void) ::send(b, upgrade.data(), upgrade.size(), MSG_NOSIGNAL);
			RunLoopFor(std::chrono::milliseconds(20));
			TEST_ASSERT(read_some(b).rfind("HTTP/1.1 101", 0) == 0);
			int c = RawConnect(port); // the HTTP slot is free: it connects, then upgrades
			RunLoopFor(std::chrono::milliseconds(20));
			(void) ::send(c, upgrade.data(), upgrade.size(), MSG_NOSIGNAL);
			RunLoopFor(std::chrono::milliseconds(20));
			TEST_ASSERT(ServerClosed(c));

			// the hub closes `b`; its peer never answers the close frame: the link ends after the close timeout
			handler.peers[2].close(4401, "session ended");
			RunLoopFor(std::chrono::milliseconds(40));
			const auto frames = read_some(b);
			TEST_ASSERT(!frames.empty() && static_cast<unsigned char>(frames[0]) == 0x88); // a close frame
			TEST_ASSERT(!ServerClosed(b));
			RunLoopFor(std::chrono::milliseconds(150));
			TEST_ASSERT(ServerClosed(b));

			// `a` is quiet: pinged after 60 ms, dropped after 250 ms with nothing heard
			const auto pinged = read_some(a);
			TEST_ASSERT(!pinged.empty() && static_cast<unsigned char>(pinged[0]) == 0x89); // a ping frame
			RunLoopFor(std::chrono::milliseconds(150));
			TEST_ASSERT(ServerClosed(a));
			TEST_ASSERT_EQUALS(size_t(0), server.ConnectionCount());
			// the handler heard of every accepted socket's end once (the third was accepted, then dropped)
			std::sort(handler.closed.begin(), handler.closed.end());
			TEST_ASSERT_EQUALS(size_t(3), handler.closed.size());
			for (int fd : {a, b, c}) {
				::close(fd);
			}
			server.Close();
		}
		RunLoopFor(std::chrono::milliseconds(10));
#endif
	}

	// One access record per answer, with the request id the client sees.
	void AccessLogTest()
	{
		Router router;
		hs::control::api::RegisterHealth(router, "log1");
		StaticFiles statics;
		HttpServer  server(router, statics);
		std::vector<HttpServer::AccessRecord> records;
		server.SetAccessLog([&records](const HttpServer::AccessRecord& r) { records.push_back(r); });

		auto ok = Run(server, Make("GET", "/api/v1/health", "localhost:3005"));
		TEST_ASSERT_EQUALS(size_t(1), records.size());
		TEST_ASSERT_EQUALS(200, records[0].status);
		TEST_ASSERT(records[0].error_code.empty());
		TEST_ASSERT_EQUALS(std::string("GET"), records[0].method);
		TEST_ASSERT_EQUALS(std::string("/api/v1/health"), records[0].path);
		TEST_ASSERT_EQUALS(std::string("127.0.0.1"), records[0].remote_ip);
		TEST_ASSERT_EQUALS(*ok.FindHeader("X-Request-Id"), records[0].request_id);

		Run(server, Make("GET", "/api/v1/health", "evil.example"));
		TEST_ASSERT_EQUALS(403, records.back().status);
		TEST_ASSERT_EQUALS(std::string("host_refused"), records.back().error_code);

		Run(server, Make("GET", "/api/v1/health", "localhost:3005", std::string("http://localhost:3004")));
		TEST_ASSERT_EQUALS(std::string("origin_refused"), records.back().error_code);

		Run(server, Make("GET", "/api/v1/nope", "localhost"));
		TEST_ASSERT_EQUALS(404, records.back().status);
		TEST_ASSERT_EQUALS(std::string("not_found"), records.back().error_code);

		// Control characters in the path cannot forge a log line.
		Run(server, Make("GET", std::string("/x\r\nINJECTED\x01"), "localhost"));
		TEST_ASSERT(records.back().path.find('\n') == std::string::npos);
		TEST_ASSERT(records.back().path.find('\r') == std::string::npos);
		TEST_ASSERT(records.back().path.find("\\x0a") != std::string::npos);
		TEST_ASSERT_EQUALS(size_t(5), records.size());

		// The default writer takes a record without trouble.
		HttpServer::DefaultAccessLog(records.front());
	}

	void ConfigTest()
	{
		using namespace hs::control;
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("", c, p);
			TEST_ASSERT(p.errors.empty());
			TEST_ASSERT_EQUALS(std::string("127.0.0.1"), c.listen);
			TEST_ASSERT_EQUALS(3010, c.port);
			TEST_ASSERT(!c.allow_non_loopback_listen);
			TEST_ASSERT_EQUALS(std::string("hs-control/web"), c.web_root);
			TEST_ASSERT_EQUALS(4, c.workers);
			TEST_ASSERT(c.crash_alert_destination_file.empty());
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("{\"database\": {\"runtime_schema\": \"peq_runtime\"}}", c, p);
			TEST_ASSERT(p.errors.empty());
			TEST_ASSERT_EQUALS(3010, c.port);
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig(
				"{\"control\": {\"listen\": \"172.18.0.3\", \"port\": 3011, \"allow_non_loopback_listen\": true,"
				" \"web_root\": \"/opt/web\", \"session_idle_minutes\": 15, \"session_max_hours\": 8,"
				" \"workers\": 2, \"quests_git\": \"/srv/quests\", \"source_dir\": \"src/server\", \"colour\": \"blue\"}}",
				c, p
			);
			TEST_ASSERT(p.errors.empty());
			TEST_ASSERT_EQUALS(size_t(1), p.warnings.size());
			TEST_ASSERT_EQUALS(std::string("172.18.0.3"), c.listen);
			TEST_ASSERT_EQUALS(3011, c.port);
			TEST_ASSERT(c.allow_non_loopback_listen);
			TEST_ASSERT_EQUALS(std::string("/opt/web"), c.web_root);
			TEST_ASSERT_EQUALS(15, c.session_idle_minutes);
			TEST_ASSERT_EQUALS(8, c.session_max_hours);
			TEST_ASSERT_EQUALS(2, c.workers);
			TEST_ASSERT_EQUALS(std::string("/srv/quests"), c.quests_git);
			TEST_ASSERT_EQUALS(std::string("src/server"), c.source_dir);
		}
		{
			ControlConfig c;
			ConfigProblems p;
#ifdef _WIN32
			const std::string hook = "C:/var/lib/hs-private/hook"; // absolute needs a drive here
#else
			const std::string hook = "/var/lib/hs-private/hook";
#endif
			ParseControlConfig("{\"control\":{\"crash_alert_destination_file\":\"" + hook + "\"}}", c, p);
			TEST_ASSERT(p.errors.empty());
			TEST_ASSERT_EQUALS(hook, c.crash_alert_destination_file);
			ControlConfig invalid;
			ConfigProblems invalid_problems;
			ParseControlConfig(R"({"control":{"crash_alert_destination_file":"relative/hook"}})", invalid, invalid_problems);
			TEST_ASSERT(!invalid_problems.errors.empty());
		}
		{
			ControlConfig c;
			ConfigProblems p;
			ParseControlConfig("{\"control\":{\"live_position_hosts\":[\"zonehost-a\",\"zonehost_b.1\"]}}", c, p);
			TEST_ASSERT(p.errors.empty());
			TEST_ASSERT(c.live_position_hosts.count("zonehost-a"));
			TEST_ASSERT(c.live_position_hosts.count("zonehost_b.1"));
		}
		for (const auto* invalid : {"{\"control\":{\"live_position_hosts\":\"zonehost-a\"}}",
		                            "{\"control\":{\"live_position_hosts\":[\"\"]}}",
		                            "{\"control\":{\"live_position_hosts\":[\"bad/name\"]}}",
		                            "{\"control\":{\"live_position_hosts\":[\"zonehost-a\",\"zonehost-a\"]}}",
		                            "{\"control\":{\"live_position_hosts\":[1]}}"}) {
			ControlConfig c;
			ConfigProblems p;
			ParseControlConfig(invalid, c, p);
			TEST_ASSERT(!p.errors.empty());
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig(
				"{\"control\": {\"port\": 70000, \"allow_non_loopback_listen\": \"yes\", \"listen\": 5,"
				" \"workers\": 0}}",
				c, p
			);
			TEST_ASSERT_EQUALS(size_t(4), p.errors.size());
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("{not json", c, p);
			TEST_ASSERT_EQUALS(size_t(1), p.errors.size());
		}
		{
			ControlConfig  c;
			ConfigProblems p;
			ParseControlConfig("{\"control\": []}", c, p);
			TEST_ASSERT_EQUALS(size_t(1), p.errors.size());
		}
		TEST_ASSERT_EQUALS(std::string("/server/hs-control/web"), std::filesystem::path(ResolveUnder("/server", "hs-control/web")).generic_string());
		TEST_ASSERT_EQUALS(std::string("/opt/web"), std::filesystem::path(ResolveUnder("/server", "/opt/web")).generic_string());
	}

	void ListenAddressTest()
	{
		using hs::control::CheckListenAddress;
		TEST_ASSERT(CheckListenAddress("127.0.0.1", false).empty());
		TEST_ASSERT(CheckListenAddress("127.0.0.53", false).empty());
		TEST_ASSERT(CheckListenAddress("::1", false).empty());
		// Not loopback: refused without the container flag, allowed with it.
		TEST_ASSERT(!CheckListenAddress("192.0.2.10", false).empty());
		TEST_ASSERT(CheckListenAddress("172.18.0.3", true).empty());
		TEST_ASSERT(!CheckListenAddress("fd00::3", false).empty());
		TEST_ASSERT(CheckListenAddress("fd00::3", true).empty());
		// Never every address, a name, a list or nothing, flag or not.
		TEST_ASSERT(!CheckListenAddress("0.0.0.0", true).empty());
		TEST_ASSERT(!CheckListenAddress("::", true).empty());
		TEST_ASSERT(!CheckListenAddress("localhost", true).empty());
		TEST_ASSERT(!CheckListenAddress("", true).empty());
		TEST_ASSERT(!CheckListenAddress("172.18.0.3 fd00::3", true).empty());
		TEST_ASSERT(!CheckListenAddress("172.18.0.3,10.0.0.1", true).empty());
		TEST_ASSERT(!CheckListenAddress("255.255.255.255", true).empty());
		TEST_ASSERT(!CheckListenAddress("224.0.0.1", true).empty());
		// IPv4 in IPv6 form: ::ffff:0.0.0.0 would listen on every IPv4 address. All refused, flag or not.
		TEST_ASSERT(!CheckListenAddress("::ffff:0.0.0.0", true).empty());
		TEST_ASSERT(!CheckListenAddress("::ffff:0:0", true).empty());
		TEST_ASSERT(!CheckListenAddress("::ffff:172.18.0.3", true).empty());
		TEST_ASSERT(!CheckListenAddress("::ffff:127.0.0.1", false).empty());
		TEST_ASSERT(!CheckListenAddress("::0.0.0.2", true).empty());
		TEST_ASSERT(CheckListenAddress("::ffff:0.0.0.0", true).find("0.0.0.0") != std::string::npos);
	}

	void LockTest()
	{
		using namespace hs::db; // moved from hs-control/instance_lock.h (W5-1a); the full cases are in hs_named_lock_test.h
		TEST_ASSERT(InterpretGetLock("1") == LockResult::Taken);
		TEST_ASSERT(InterpretGetLock("0") == LockResult::HeldElsewhere);
		TEST_ASSERT(InterpretGetLock(nullptr) == LockResult::Error);
		TEST_ASSERT(InterpretGetLock("") == LockResult::Error);
		TEST_ASSERT(InterpretLockOwner("17", "17") == LockOwner::Ours);
		TEST_ASSERT(InterpretLockOwner(nullptr, "17") == LockOwner::Free);
		TEST_ASSERT(InterpretLockOwner("18", "17") == LockOwner::Other);
		TEST_ASSERT(InterpretLockOwner("17", nullptr) == LockOwner::Unknown);
	}
};
