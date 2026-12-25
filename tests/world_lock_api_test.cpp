#include "hs-control/api/common.h"
#include "hs-control/auth/crypto.h"

#include <iostream>
#include <stdexcept>

using namespace hs::control;
using api::json;

int main() try
{
	Workers workers(0, DbSettings{});
	LoopQueue loop;
	auth::SecretKey key{};
	auth::AuthService service(key);
	auth::PasswordPool passwords(0, 0);
	api::Services services{workers, loop, service, passwords};
	http::Router router;
	api::RegisterOperations(router, services);
	router.SetAuthenticator([](const std::string& token, http::AuthDone done) {
		auth::Caller caller;
		caller.role = auth::Role::Admin;
		caller.perms = 0;
		if (token == "read" || token == "both") caller.perms |= auth::kStatusRead;
		if (token == "manage" || token == "both") caller.perms |= auth::kClusterManage;
		done(caller);
	});
	auto check = [&](const std::string& token, const json& body, int expected, std::string query = "") {
		http::Request request;
		request.method = body.is_null() ? "GET" : "POST";
		request.path = "/api/v1/world-lock";
		request.query = query;
		if (!token.empty()) request.headers["authorization"] = "Bearer " + token;
		if (!body.is_null()) request.body = body.dump();
		int status = 0;
		router.Dispatch(request, [&](http::Response response) { status = response.status; });
		if (status != expected) throw std::runtime_error(request.method + " expected " +
			std::to_string(expected) + ", received " + std::to_string(status));
	};
	const json lock = {{"before", false}, {"locked", true}, {"reason", "Maintenance"}};
	check("", nullptr, 401);
	check("", lock, 401);
	check("manage", nullptr, 403);
	check("read", lock, 403);
	check("manage", lock, 403);
	check("read", nullptr, 503);
	check("read", nullptr, 400, "locked=true");
	check("both", lock, 400, "force=true");
	check("both", json::array(), 400);
	for (const auto* field : {"before", "locked", "reason"}) {
		auto bad = lock;
		bad.erase(field);
		check("both", bad, 400);
		bad[field] = 1;
		check("both", bad, 400);
	}
	for (const auto& patch : json::array({
		{{"force", true}}, {{"locked", false}}, {{"before", true}}, {{"locked", "true"}},
		{{"reason", ""}}, {{"reason", "  "}}, {{"reason", "a\nb"}}, {{"reason", "a\x7f"}},
		{{"reason", std::string("a\0b", 3)}}, {{"reason", std::string(199, 'a') + "é"}}
	})) {
		auto bad = lock;
		bad.update(patch);
		check("both", bad, 400);
	}
	services.manual_operations = 1;
	check("both", lock, 409);
	services.manual_operations = 0;
	check("both", lock, 503);
	check("both", {{"before", true}, {"locked", false}, {"reason", std::string(198, 'a') + "é"}}, 503);
	std::cout << "PASS world lock permissions, validation, maintenance and offline handling\n";
	return 0;
}
catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
