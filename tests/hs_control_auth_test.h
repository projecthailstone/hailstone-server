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
#pragma once

// hs-control accounts and auth (docs/server/management.md slice 2): RFC 6238 vectors, the one-step window, step
// reuse, a ticket void after 5 wrong codes, secretbox round trip, session idle and absolute expiry, the whole role
// matrix and the review rule, the admin-may-not-touch-owner rule, the effective role after a demotion, a disabled
// admin's token refused, token expiry caps, a WebSocket ticket used twice refused, lockouts, enrollment, the
// password pool's bound and the router's session checks.

#include "hs-control/auth/crypto.h"
#include "hs-control/auth/password.h"
#include "hs-control/auth/roles.h"
#include "hs-control/auth/service.h"
#include "hs-control/auth/store.h"
#include "hs-control/auth/totp.h"
#include "hs-control/http/router.h"
#include "cppunit/cpptest.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>

class HsControlAuthTest : public Test::Suite {
public:
	HsControlAuthTest()
	{
		TEST_ADD(HsControlAuthTest::TotpVectorTest);
		TEST_ADD(HsControlAuthTest::Base32Test);
		TEST_ADD(HsControlAuthTest::TotpWindowTest);
		TEST_ADD(HsControlAuthTest::SecretboxTest);
		TEST_ADD(HsControlAuthTest::RecoveryCodeTest);
		TEST_ADD(HsControlAuthTest::PasswordTest);
		TEST_ADD(HsControlAuthTest::PasswordPoolTest);
		TEST_ADD(HsControlAuthTest::PasswordPoolStopTest);
		TEST_ADD(HsControlAuthTest::RoleMatrixTest);
		TEST_ADD(HsControlAuthTest::ReviewRuleTest);
		TEST_ADD(HsControlAuthTest::LoginTest);
		TEST_ADD(HsControlAuthTest::UnknownNameTest);
		TEST_ADD(HsControlAuthTest::ReplayTest);
		TEST_ADD(HsControlAuthTest::TicketVoidTest);
		TEST_ADD(HsControlAuthTest::LockoutTest);
		TEST_ADD(HsControlAuthTest::RecoveryLoginTest);
		TEST_ADD(HsControlAuthTest::SessionExpiryTest);
		TEST_ADD(HsControlAuthTest::EnrollTest);
		TEST_ADD(HsControlAuthTest::EnrollSameStepTest);
		TEST_ADD(HsControlAuthTest::ManageTest);
		TEST_ADD(HsControlAuthTest::DemotionTest);
		TEST_ADD(HsControlAuthTest::TokenTest);
		TEST_ADD(HsControlAuthTest::ResetRevokesTokensTest);
		TEST_ADD(HsControlAuthTest::LastOwnerTest);
		TEST_ADD(HsControlAuthTest::WsTicketTest);
		TEST_ADD(HsControlAuthTest::DurationTest);
		TEST_ADD(HsControlAuthTest::RouterSessionTest);
	}

private:
	using AuthService = hs::control::auth::AuthService;
	using Role        = hs::control::auth::Role;

	static hs::control::auth::SecretKey Key()
	{
		hs::control::auth::SecretKey k{};
		for (size_t i = 0; i < k.size(); ++i) {
			k[i] = static_cast<uint8_t>(i * 7 + 1);
		}
		return k;
	}

	struct Fixture {
		int64_t                              now = 1'800'000'000;
		hs::control::auth::MemoryAuthStore   store;
		AuthService                          auth;
		hs::control::auth::RequestInfo       info;
		std::string                          owner_secret; // raw bytes

		Fixture() : auth(Key(), hs::control::auth::AuthLimits(), [this] { return now; })
		{
			info.request_id = "00000000000000aa";
			auto b          = auth.CreateOwner(store, "boss", "hash-of-boss");
			owner_secret    = *hs::control::auth::Base32Decode(b.secret);
		}

		std::string Code(const std::string& secret) const { return hs::control::auth::TotpAt(secret, now); }

		AuthService::LoginResult Password(const std::string& name, bool ok, const std::string& kind = "web")
		{
			auto start = auth.BeginLogin(store, name);
			return auth.FinishLogin(store, start, ok, kind, info);
		}

		// A full login of `name`; the clock moves one step first so the code is fresh.
		AuthService::TotpResult Login(const std::string& name, const std::string& secret)
		{
			now += 30;
			auto l = Password(name, true);
			return auth.CompleteTotp(store, l.ticket, Code(secret), info);
		}

		size_t AuditCount(const std::string& action) const
		{
			size_t n = 0;
			for (auto& e : store.audit) {
				n += e.action == action;
			}
			return n;
		}
	};

	void TotpVectorTest()
	{
		// RFC 6238 appendix B, SHA-1 (6 digits are the last 6 of the RFC's 8).
		const std::string secret = "12345678901234567890"; // Published RFC 4226 test vector.
		TEST_ASSERT_EQUALS(std::string("287082"), hs::control::auth::TotpAt(secret, 59));
		TEST_ASSERT_EQUALS(std::string("081804"), hs::control::auth::TotpAt(secret, 1111111109));
		TEST_ASSERT_EQUALS(std::string("005924"), hs::control::auth::TotpAt(secret, 1234567890));
		TEST_ASSERT_EQUALS(std::string("94287082"), hs::control::auth::TotpAt(secret, 59, 8));
		TEST_ASSERT_EQUALS(std::string("07081804"), hs::control::auth::TotpAt(secret, 1111111109, 8));
		// RFC 4226 appendix D, HOTP counter 0 and 1.
		TEST_ASSERT_EQUALS(std::string("755224"), hs::control::auth::Hotp(secret, 0));
		TEST_ASSERT_EQUALS(std::string("287082"), hs::control::auth::Hotp(secret, 1));
	}

	void Base32Test()
	{
		TEST_ASSERT_EQUALS(std::string("MZXW6YTBOI"), hs::control::auth::Base32Encode("foobar"));
		TEST_ASSERT_EQUALS(std::string("foobar"), *hs::control::auth::Base32Decode("mzxw6ytboi======"));
		TEST_ASSERT(!hs::control::auth::Base32Decode("MZ1W"));
		const auto bytes = hs::control::auth::RandomBytes(20);
		TEST_ASSERT(*hs::control::auth::Base32Decode(hs::control::auth::Base32Encode(bytes)) == bytes);
		const auto uri = hs::control::auth::OtpauthUri("hailstone-server", "boss one", "foobar");
		TEST_ASSERT_EQUALS(
			std::string("otpauth://totp/hailstone-server:boss%20one?secret=MZXW6YTBOI&issuer=hailstone-server&algorithm=SHA1&digits=6&period=30"),
			uri
		);
	}

	void TotpWindowTest()
	{
		const std::string secret = "12345678901234567890"; // Published RFC 4226 test vector.
		const int64_t     now    = 1'800'000'015; // step 60000000
		const int64_t     step   = now / 30;
		using hs::control::auth::TotpAccept;
		// One step either side.
		TEST_ASSERT_EQUALS(step, *TotpAccept(secret, hs::control::auth::Hotp(secret, step), now, 0));
		TEST_ASSERT_EQUALS(step - 1, *TotpAccept(secret, hs::control::auth::Hotp(secret, step - 1), now, 0));
		TEST_ASSERT_EQUALS(step + 1, *TotpAccept(secret, hs::control::auth::Hotp(secret, step + 1), now, 0));
		TEST_ASSERT(!TotpAccept(secret, hs::control::auth::Hotp(secret, step + 2), now, 0));
		TEST_ASSERT(!TotpAccept(secret, hs::control::auth::Hotp(secret, step - 2), now, 0));
		// A step not above the last accepted one is refused (each code works once).
		TEST_ASSERT(!TotpAccept(secret, hs::control::auth::Hotp(secret, step), now, step));
		TEST_ASSERT(!TotpAccept(secret, hs::control::auth::Hotp(secret, step - 1), now, step - 1));
		TEST_ASSERT(TotpAccept(secret, hs::control::auth::Hotp(secret, step + 1), now, step));
		// Malformed codes.
		TEST_ASSERT(!TotpAccept(secret, "12345", now, 0));
		TEST_ASSERT(!TotpAccept(secret, "12345a", now, 0));
	}

	void SecretboxTest()
	{
		const auto key    = Key();
		const auto sealed = hs::control::auth::Seal(key, "a twenty byte secret");
		TEST_ASSERT(sealed.size() > 20);
		TEST_ASSERT_EQUALS(std::string("a twenty byte secret"), *hs::control::auth::Open(key, sealed));
		auto other = key;
		other[0] ^= 1;
		TEST_ASSERT(!hs::control::auth::Open(other, sealed));
		auto tampered = sealed;
		tampered.back() ^= 1;
		TEST_ASSERT(!hs::control::auth::Open(key, tampered));
		TEST_ASSERT(!hs::control::auth::Open(key, "short"));
		// A fresh nonce every time.
		TEST_ASSERT(hs::control::auth::Seal(key, "x") != hs::control::auth::Seal(key, "x"));
	}

	void RecoveryCodeTest()
	{
		auto codes = hs::control::auth::MakeRecoveryCodes();
		TEST_ASSERT_EQUALS(size_t(10), codes.shown.size());
		TEST_ASSERT_EQUALS(size_t(23), codes.shown[0].size()); // XXXXX-XXXXX-XXXXX-XXXXX
		TEST_ASSERT_EQUALS(size_t(10), hs::control::auth::RecoveryCodesLeft(codes.stored_json));
		// Stored as hashes only.
		TEST_ASSERT(codes.stored_json.find(hs::control::auth::NormaliseRecoveryCode(codes.shown[0])) == std::string::npos);
		std::string lower = codes.shown[3];
		for (auto& c : lower) {
			c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
		}
		auto left = hs::control::auth::UseRecoveryCode(codes.stored_json, lower);
		TEST_ASSERT(left.has_value());
		TEST_ASSERT_EQUALS(size_t(9), hs::control::auth::RecoveryCodesLeft(*left));
		TEST_ASSERT(!hs::control::auth::UseRecoveryCode(*left, codes.shown[3])); // used up
		TEST_ASSERT(!hs::control::auth::UseRecoveryCode(*left, "123456"));
	}

	void PasswordTest()
	{
		const auto hash = hs::control::auth::HashPassword("correct horse battery");
		TEST_ASSERT(hash.rfind("$argon2id$", 0) == 0);
		TEST_ASSERT(hs::control::auth::VerifyPassword(hash, "correct horse battery"));
		TEST_ASSERT(!hs::control::auth::VerifyPassword(hash, "correct horse battery!"));
		TEST_ASSERT(!hs::control::auth::VerifyPassword("", "x"));
		TEST_ASSERT(!hs::control::auth::PasswordProblem("short").empty());
		TEST_ASSERT(hs::control::auth::PasswordProblem("twelve chars").empty());
		TEST_ASSERT(!hs::control::auth::PasswordProblem(std::string(257, 'x')).empty());
	}

	void PasswordPoolTest()
	{
		// 2 threads and 8 waiting: the 11th job is refused while the first two hold the threads.
		std::mutex              m;
		std::condition_variable cv;
		bool                    release = false;
		std::atomic<int>        running{0}, done{0};
		{
			hs::control::auth::PasswordPool pool(2, 8);
			auto blocker = [&] {
				++running;
				std::unique_lock<std::mutex> lock(m);
				cv.wait(lock, [&] { return release; });
				++done;
			};
			TEST_ASSERT(pool.Submit(blocker));
			TEST_ASSERT(pool.Submit(blocker));
			for (int i = 0; i < 200 && running < 2; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			TEST_ASSERT_EQUALS(2, running.load());
			for (int i = 0; i < 8; ++i) {
				TEST_ASSERT(pool.Submit([&] { ++done; }));
			}
			TEST_ASSERT(!pool.Submit([&] { ++done; }));
			TEST_ASSERT_EQUALS(size_t(8), pool.Waiting());
			{
				std::lock_guard<std::mutex> lock(m);
				release = true;
			}
			cv.notify_all();
			for (int i = 0; i < 400 && done < 10; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
		}
		TEST_ASSERT_EQUALS(10, done.load());
	}

	void PasswordPoolStopTest()
	{
		// Stop drops what waits and joins what runs; nothing runs after it returns.
		std::mutex              m;
		std::condition_variable cv;
		bool                    release = false;
		std::atomic<int>        running{0}, done{0};
		hs::control::auth::PasswordPool pool(1, 8);
		TEST_ASSERT(pool.Submit([&] {
			++running;
			std::unique_lock<std::mutex> lock(m);
			cv.wait(lock, [&] { return release; });
			++done;
		}));
		for (int i = 0; i < 200 && running < 1; ++i) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		for (int i = 0; i < 3; ++i) {
			TEST_ASSERT(pool.Submit([&] { ++done; }));
		}
		std::thread releaser([&] {
			// Release the running job only once Stop has dropped the waiting ones.
			for (int i = 0; i < 400 && pool.Waiting() > 0; ++i) {
				std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
			std::lock_guard<std::mutex> lock(m);
			release = true;
			cv.notify_all();
		});
		pool.Stop();
		releaser.join();
		TEST_ASSERT_EQUALS(1, done.load());
		TEST_ASSERT(!pool.Submit([&] { ++done; }));
	}

	void RoleMatrixTest()
	{
		using namespace hs::control::auth;
		// The whole table (management.md "Roles", with the review rule of step4-plan.md section 5).
		const std::map<Role, std::string> want = {
			{Role::Owner,
			 "status.read quests.read content.read changes.read quests.test quests.reload changes.edit changes.submit "
			 "changes.publish changes.approve quests.edit content.apply audit.read audit.verify admins.manage "
			 "cluster.read cluster.manage deploy.read deploy.run deploy.rollback backups.read backups.run "
				 "players.read players.manage rules.read logs.read accounts.read accounts.manage live.positions.read live.actions.manage players.inspect live.inspect.read"},
			{Role::Admin,
			 "status.read quests.read content.read changes.read quests.test quests.reload changes.edit changes.submit "
			 "changes.publish changes.approve quests.edit content.apply audit.read admins.manage "
			 "cluster.read cluster.manage deploy.read deploy.run deploy.rollback backups.read backups.run "
				 "players.read players.manage rules.read logs.read accounts.read accounts.manage live.positions.read live.actions.manage players.inspect live.inspect.read"},
			{Role::Gm,
			 "status.read quests.read content.read changes.read quests.test quests.reload audit.read cluster.read "
				 "deploy.read players.read live.positions.read live.actions.manage players.inspect live.inspect.read"},
			{Role::ContentDeveloper,
			 "status.read quests.read content.read changes.read quests.test quests.reload changes.edit changes.submit "
			 "deploy.read"},
			{Role::ReadOnly, "status.read quests.read content.read changes.read deploy.read"},
		};
		for (const auto& [role, names] : want) {
			std::string got;
			for (const auto& n : PermissionNames(RolePermissions(role))) {
				got += (got.empty() ? "" : " ") + n;
			}
			TEST_ASSERT_EQUALS(names, got);
		}
		// quests.edit is owner and admin only until the step-5 sandbox (step4-plan.md answer 34): no other role gains
		// it, even with a grant stored, and no grant can be given.
		for (auto r : {Role::Owner, Role::Admin, Role::Gm, Role::ContentDeveloper, Role::ReadOnly}) {
			const bool may_edit = r == Role::Owner || r == Role::Admin;
			TEST_ASSERT_EQUALS(may_edit, (AccountPermissions(r, kGrantQuestsEdit) & kQuestsEdit) != 0);
			TEST_ASSERT_EQUALS(may_edit, (AccountPermissions(r, 0) & kQuestsEdit) != 0);
			TEST_ASSERT(!GrantAllowed(r, kGrantQuestsEdit));
			TEST_ASSERT(GrantAllowed(r, 0));
		}
		TEST_ASSERT(CanGrant(Role::Owner));
		TEST_ASSERT(!CanGrant(Role::Admin));
		// admins.manage: owner every account; admin gm, content_developer, read_only.
		for (auto t : {Role::Owner, Role::Admin, Role::Gm, Role::ContentDeveloper, Role::ReadOnly}) {
			TEST_ASSERT(CanManage(Role::Owner, t));
			TEST_ASSERT_EQUALS(t != Role::Owner && t != Role::Admin, CanManage(Role::Admin, t));
			TEST_ASSERT(!CanManage(Role::Gm, t));
			TEST_ASSERT(!CanManage(Role::ContentDeveloper, t));
			TEST_ASSERT(!CanManage(Role::ReadOnly, t));
		}
		// Names.
		for (auto r : {Role::Owner, Role::Admin, Role::Gm, Role::ContentDeveloper, Role::ReadOnly}) {
			TEST_ASSERT(*ParseRole(RoleName(r)) == r);
		}
		TEST_ASSERT(!ParseRole("root"));
		TEST_ASSERT_EQUALS(std::string("quests.edit"), GrantsText(ParseGrants("quests.edit")));
		TEST_ASSERT_EQUALS(uint32_t(0), ParseGrants(""));
		// Token roles: subsets only; gm and content_developer are not comparable.
		TEST_ASSERT(TokenRoleAllowed(Role::Admin, Role::Gm));
		TEST_ASSERT(TokenRoleAllowed(Role::Gm, Role::ReadOnly));
		TEST_ASSERT(!TokenRoleAllowed(Role::Gm, Role::ContentDeveloper));
		TEST_ASSERT(!TokenRoleAllowed(Role::Admin, Role::Owner));
		TEST_ASSERT(LowerRole(Role::Owner, Role::Gm) == Role::Gm);
		TEST_ASSERT(LowerRole(Role::Gm, Role::ContentDeveloper) == Role::ReadOnly);
		TEST_ASSERT_EQUALS(int64_t(30 * 86400), MaxTokenSeconds(Role::Owner));
		TEST_ASSERT_EQUALS(int64_t(30 * 86400), MaxTokenSeconds(Role::Admin));
		TEST_ASSERT_EQUALS(int64_t(90 * 86400), MaxTokenSeconds(Role::Gm));
	}

	void ReviewRuleTest()
	{
		using namespace hs::control::auth;
		// A content developer submits; admins and owners publish directly and approve; gm and read_only neither.
		TEST_ASSERT(PublishRouteFor(RolePermissions(Role::ContentDeveloper)) == PublishRoute::Review);
		TEST_ASSERT(PublishRouteFor(AccountPermissions(Role::ContentDeveloper, kGrantQuestsEdit)) == PublishRoute::Review);
		TEST_ASSERT(PublishRouteFor(RolePermissions(Role::Admin)) == PublishRoute::Direct);
		TEST_ASSERT(PublishRouteFor(RolePermissions(Role::Owner)) == PublishRoute::Direct);
		TEST_ASSERT(PublishRouteFor(RolePermissions(Role::Gm)) == PublishRoute::Denied);
		TEST_ASSERT(PublishRouteFor(RolePermissions(Role::ReadOnly)) == PublishRoute::Denied);
		TEST_ASSERT(MayApprove(RolePermissions(Role::Admin)));
		TEST_ASSERT(MayApprove(RolePermissions(Role::Owner)));
		TEST_ASSERT(!MayApprove(RolePermissions(Role::ContentDeveloper)));
		// A content developer's token with an admin's role is impossible; an admin's content_developer token
		// submits.
		TEST_ASSERT(PublishRouteFor(TokenPermissions(Role::ContentDeveloper, Role::Admin, 0)) == PublishRoute::Review);
	}

	void LoginTest()
	{
		Fixture f;
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("admin.create"));
		TEST_ASSERT_EQUALS(std::string("cli-local"), f.store.audit[0].source);
		auto l = f.Password("BOSS", true, "cli"); // names are case-insensitive
		TEST_ASSERT(l.outcome.ok());
		TEST_ASSERT_EQUALS(std::string("totp"), l.stage);
		TEST_ASSERT(!l.ticket.empty());
		auto t = f.auth.CompleteTotp(f.store, l.ticket, f.Code(f.owner_secret), f.info);
		TEST_ASSERT(t.outcome.ok());
		TEST_ASSERT_EQUALS(size_t(43), t.token.size());
		TEST_ASSERT_EQUALS(f.now + 12 * 3600, t.expires);
		TEST_ASSERT(t.caller.role == Role::Owner);
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("auth.login"));
		TEST_ASSERT_EQUALS(std::string("cli"), f.store.audit.back().source);

		auto c = f.auth.Authenticate(f.store, t.token);
		TEST_ASSERT(c.has_value());
		TEST_ASSERT_EQUALS(std::string("boss"), c->name);
		TEST_ASSERT_EQUALS(std::string("cli"), c->kind);
		TEST_ASSERT(c->perms == hs::control::auth::kAllPermissions);
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token + "x"));
		// The ticket is used up.
		auto again = f.auth.CompleteTotp(f.store, l.ticket, f.Code(f.owner_secret), f.info);
		TEST_ASSERT_EQUALS(std::string("ticket_invalid"), again.outcome.error);

		f.auth.Logout(f.store, *c, f.info);
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token));
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("auth.logout"));

		// A login ticket lives 2 minutes.
		auto late = f.Password("boss", true);
		f.now += 121;
		TEST_ASSERT_EQUALS(
			std::string("ticket_invalid"), f.auth.CompleteTotp(f.store, late.ticket, f.Code(f.owner_secret), f.info).outcome.error
		);
	}

	void UnknownNameTest()
	{
		Fixture f;
		auto    start = f.auth.BeginLogin(f.store, "nobody");
		TEST_ASSERT_EQUALS(uint32_t(0), start.account_id);
		TEST_ASSERT(start.verify_hash.rfind("$argon2id$", 0) == 0); // the dummy: same cost as a real check
		auto r     = f.auth.FinishLogin(f.store, start, true, "web", f.info);
		auto wrong = f.Password("boss", false);
		// Same answer for a wrong name and a wrong password.
		TEST_ASSERT_EQUALS(401, r.outcome.status);
		TEST_ASSERT_EQUALS(r.outcome.error, wrong.outcome.error);
		TEST_ASSERT_EQUALS(r.outcome.message, wrong.outcome.message);
		TEST_ASSERT_EQUALS(size_t(2), f.AuditCount("auth.login_failed"));
		// A name that is not a valid name never reaches the store.
		TEST_ASSERT_EQUALS(uint32_t(0), f.auth.BeginLogin(f.store, "x' OR 1=1").account_id);
		// ... and is audited as valid UTF-8 within 64 bytes, even when cut inside a character or not UTF-8 at all
		// (a utf8mb4 column refuses it and the row would be lost).
		auto cut = f.auth.BeginLogin(f.store, std::string(63, 'a') + "\xc3\xa9");
		TEST_ASSERT_EQUALS(std::string(63, 'a'), cut.name);
		auto bad = f.auth.BeginLogin(f.store, "ab\xff\xc3");
		TEST_ASSERT_EQUALS(std::string("ab??"), bad.name);
		f.auth.FinishLogin(f.store, bad, false, "web", f.info);
		TEST_ASSERT_EQUALS(std::string("ab??"), f.store.audit.back().admin_name);
	}

	void ReplayTest()
	{
		Fixture f;
		auto    l    = f.Password("boss", true);
		auto    code = f.Code(f.owner_secret);
		TEST_ASSERT(f.auth.CompleteTotp(f.store, l.ticket, code, f.info).outcome.ok());
		// The same code on a new ticket in the same step: refused.
		auto l2 = f.Password("boss", true);
		auto r  = f.auth.CompleteTotp(f.store, l2.ticket, code, f.info);
		TEST_ASSERT_EQUALS(std::string("wrong_code"), r.outcome.error);
		// The previous step's code is refused too (not above the last accepted step).
		TEST_ASSERT(!f.auth.CompleteTotp(f.store, l2.ticket, hs::control::auth::TotpAt(f.owner_secret, f.now - 30), f.info).outcome.ok());
		// The next step's code works on the same ticket.
		f.now += 30;
		TEST_ASSERT(f.auth.CompleteTotp(f.store, l2.ticket, f.Code(f.owner_secret), f.info).outcome.ok());
	}

	void TicketVoidTest()
	{
		Fixture f;
		auto    l = f.Password("boss", true);
		for (int i = 1; i <= 5; ++i) {
			auto r = f.auth.CompleteTotp(f.store, l.ticket, "000000", f.info);
			TEST_ASSERT_EQUALS(std::string("wrong_code"), r.outcome.error);
			TEST_ASSERT_EQUALS(i == 5, r.ticket_void);
		}
		// The sixth code, even the right one, is refused: the ticket is gone.
		auto sixth = f.auth.CompleteTotp(f.store, l.ticket, f.Code(f.owner_secret), f.info);
		TEST_ASSERT(!sixth.outcome.ok());
		TEST_ASSERT(sixth.ticket_void);
		TEST_ASSERT_EQUALS(size_t(5), f.AuditCount("auth.totp_failed"));
		// Five wrong codes count as five failures: the account now waits 30 s.
		auto acct = f.store.AccountByName("boss");
		TEST_ASSERT_EQUALS(5, acct->failed_logins);
		TEST_ASSERT_EQUALS(f.now + 30, acct->locked_until);
	}

	void LockoutTest()
	{
		Fixture f;
		for (int i = 1; i <= 4; ++i) {
			f.Password("boss", false);
		}
		TEST_ASSERT_EQUALS(int64_t(0), f.store.AccountByName("boss")->locked_until);
		f.Password("boss", false); // fifth: every further try waits 30 s
		TEST_ASSERT_EQUALS(f.now + 30, f.store.AccountByName("boss")->locked_until);
		// During the wait even the right password is refused, and the refusal is not counted.
		auto refused = f.Password("boss", true);
		TEST_ASSERT_EQUALS(std::string("login_failed"), refused.outcome.error);
		TEST_ASSERT_EQUALS(5, f.store.AccountByName("boss")->failed_logins);
		for (int i = 6; i <= 10; ++i) {
			f.now += 31;
			f.Password("boss", false);
		}
		// Tenth: locked for 15 minutes, the count starts again.
		auto acct = f.store.AccountByName("boss");
		TEST_ASSERT_EQUALS(f.now + 900, acct->locked_until);
		TEST_ASSERT_EQUALS(0, acct->failed_logins);
		f.now += 899;
		TEST_ASSERT(!f.Password("boss", true).outcome.ok());
		f.now += 2;
		auto ok = f.Password("boss", true);
		TEST_ASSERT(ok.outcome.ok());
		// A wrong TOTP code counts too; a full login clears the count.
		f.auth.CompleteTotp(f.store, ok.ticket, "000000", f.info);
		TEST_ASSERT_EQUALS(1, f.store.AccountByName("boss")->failed_logins);
		TEST_ASSERT(f.auth.CompleteTotp(f.store, ok.ticket, f.Code(f.owner_secret), f.info).outcome.ok());
		TEST_ASSERT_EQUALS(0, f.store.AccountByName("boss")->failed_logins);
	}

	void RecoveryLoginTest()
	{
		// Recovery codes are printed by admin:create-owner.
		hs::control::auth::MemoryAuthStore store;
		int64_t                            now = 1'800'000'000;
		AuthService                        auth(Key(), {}, [&] { return now; });
		auto                               b = auth.CreateOwner(store, "boss", "h");
		TEST_ASSERT_EQUALS(size_t(10), b.recovery_codes.size());
		hs::control::auth::RequestInfo info;
		auto start = auth.BeginLogin(store, "boss");
		auto l     = auth.FinishLogin(store, start, true, "web", info);
		auto t     = auth.CompleteTotp(store, l.ticket, b.recovery_codes[0], info);
		TEST_ASSERT(t.outcome.ok());
		TEST_ASSERT_EQUALS(size_t(9), hs::control::auth::RecoveryCodesLeft(store.AccountByName("boss")->recovery_codes));
		// Used up.
		auto l2 = auth.FinishLogin(store, auth.BeginLogin(store, "boss"), true, "web", info);
		TEST_ASSERT(!auth.CompleteTotp(store, l2.ticket, b.recovery_codes[0], info).outcome.ok());
		// A second owner cannot be bootstrapped.
		TEST_ASSERT_EQUALS(409, auth.CreateOwner(store, "boss2", "h").outcome.status);
	}

	void SessionExpiryTest()
	{
		Fixture f;
		auto    t = f.Login("boss", f.owner_secret);
		TEST_ASSERT(t.outcome.ok());
		// Idle: 30 minutes without a request ends it; requests keep it alive.
		for (int i = 0; i < 4; ++i) {
			f.now += 29 * 60;
			TEST_ASSERT(f.auth.Authenticate(f.store, t.token).has_value());
		}
		f.now += 30 * 60;
		std::string why;
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token, &why));
		TEST_ASSERT_EQUALS(std::string("session expired"), why);
		TEST_ASSERT(!f.store.SessionByHash(hs::control::auth::Sha256(t.token))); // deleted

		// Absolute: 12 hours, however busy.
		auto t2 = f.Login("boss", f.owner_secret);
		for (int i = 0; i < 25; ++i) {
			f.now += 29 * 60;
			f.auth.Authenticate(f.store, t2.token);
		}
		TEST_ASSERT(!f.auth.Authenticate(f.store, t2.token));
	}

	void EnrollTest()
	{
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		// A new account: temporary password, TOTP enrolled at the first login.
		auto created = f.auth.CreateAccount(f.store, boss, "dev", Role::ContentDeveloper, "temp-hash", f.info);
		TEST_ASSERT(created.outcome.ok());
		auto l = f.Password("dev", true);
		TEST_ASSERT_EQUALS(std::string("enroll"), l.stage);
		TEST_ASSERT(l.otpauth.find("otpauth://totp/hailstone-server:dev?secret=") == 0);
		const auto secret = *hs::control::auth::Base32Decode(l.secret);
		// A wrong code leaves it unenrolled.
		TEST_ASSERT(!f.auth.CompleteTotp(f.store, l.ticket, "000000", f.info).outcome.ok());
		TEST_ASSERT(f.store.AccountByName("dev")->totp_secret.empty());
		auto t = f.auth.CompleteTotp(f.store, l.ticket, f.Code(secret), f.info);
		TEST_ASSERT(t.outcome.ok());
		TEST_ASSERT_EQUALS(size_t(10), t.recovery_codes.size());
		TEST_ASSERT(!f.store.AccountByName("dev")->totp_secret.empty());
		TEST_ASSERT(f.store.AccountByName("dev")->totp_pending.empty());
		// The session works, but only for the password change until it is made.
		auto c = f.auth.Authenticate(f.store, t.token);
		TEST_ASSERT(c->must_change_password);
		TEST_ASSERT(f.auth.ChangePassword(f.store, *c, true, "new-hash", f.info).ok());
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token)->must_change_password);
		// A wrong old password is refused and counted.
		TEST_ASSERT_EQUALS(403, f.auth.ChangePassword(f.store, *c, false, "", f.info).status);
		TEST_ASSERT_EQUALS(1, f.store.AccountByName("dev")->failed_logins);

		// Re-enrollment: the old secret works until the new one is confirmed.
		auto e = f.auth.StartEnroll(f.store, *c, f.info);
		TEST_ASSERT(e.outcome.ok());
		f.now += 30;
		TEST_ASSERT(f.auth.CompleteTotp(f.store, f.Password("dev", true).ticket, f.Code(secret), f.info).outcome.ok());
		const auto fresh = *hs::control::auth::Base32Decode(e.secret);
		TEST_ASSERT_EQUALS(400, f.auth.ConfirmEnroll(f.store, *c, "000000", f.info).outcome.status);
		f.now += 30;
		auto confirmed = f.auth.ConfirmEnroll(f.store, *c, f.Code(fresh), f.info);
		TEST_ASSERT(confirmed.outcome.ok());
		TEST_ASSERT_EQUALS(size_t(10), confirmed.recovery_codes.size());
		f.now += 30;
		TEST_ASSERT(!f.auth.CompleteTotp(f.store, f.Password("dev", true).ticket, f.Code(secret), f.info).outcome.ok());
		f.now += 30;
		TEST_ASSERT(f.auth.CompleteTotp(f.store, f.Password("dev", true).ticket, f.Code(fresh), f.info).outcome.ok());

		// Changing a password ends the account's other sessions.
		f.now += 30;
		auto s2 = f.auth.CompleteTotp(f.store, f.Password("dev", true).ticket, f.Code(fresh), f.info);
		auto c2 = f.auth.Authenticate(f.store, s2.token);
		TEST_ASSERT(f.auth.ChangePassword(f.store, *c2, true, "newer-hash", f.info).ok());
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token));
		TEST_ASSERT(f.auth.Authenticate(f.store, s2.token).has_value());
	}

	void EnrollSameStepTest()
	{
		// Re-enrolling right after the login: the confirming code may be of the same 30 s step the login used (a
		// new secret, none of its codes used yet). It is accepted, and not counted as a failure.
		Fixture f;
		auto    t = f.Login("boss", f.owner_secret);
		auto    c = *f.auth.Authenticate(f.store, t.token);
		auto    e = f.auth.StartEnroll(f.store, c, f.info);
		TEST_ASSERT(e.outcome.ok());
		const auto fresh = *hs::control::auth::Base32Decode(e.secret);
		auto confirmed   = f.auth.ConfirmEnroll(f.store, c, f.Code(fresh), f.info);
		TEST_ASSERT(confirmed.outcome.ok());
		TEST_ASSERT_EQUALS(0, f.store.AccountByName("boss")->failed_logins);
		// The confirming code is used: a login in the same step with it is refused; the next step's works.
		TEST_ASSERT(!f.auth.CompleteTotp(f.store, f.Password("boss", true).ticket, f.Code(fresh), f.info).outcome.ok());
		f.now += 30;
		TEST_ASSERT(f.auth.CompleteTotp(f.store, f.Password("boss", true).ticket, f.Code(fresh), f.info).outcome.ok());
		// A confirmation with no pending enrollment: 409.
		TEST_ASSERT_EQUALS(409, f.auth.ConfirmEnroll(f.store, c, f.Code(fresh), f.info).outcome.status);
	}

	void ManageTest()
	{
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		auto    aid  = f.auth.CreateAccount(f.store, boss, "adm", Role::Admin, "h", f.info).id;
		auto    oid  = f.auth.CreateAccount(f.store, boss, "own2", Role::Owner, "h", f.info).id;
		auto    gid  = f.auth.CreateAccount(f.store, boss, "gm1", Role::Gm, "h", f.info).id;
		TEST_ASSERT(aid && oid && gid);
		TEST_ASSERT_EQUALS(409, f.auth.CreateAccount(f.store, boss, "ADM", Role::Gm, "h", f.info).outcome.status);
		TEST_ASSERT_EQUALS(400, f.auth.CreateAccount(f.store, boss, "bad name", Role::Gm, "h", f.info).outcome.status);

		auto admin = AuthService::CallerFor(*f.store.AccountById(aid), "web");
		AuthService::AccountChange disable;
		disable.disabled = true;
		// An admin may not touch an owner or another admin, nor create one.
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, admin, oid, disable, f.info).status);
		TEST_ASSERT_EQUALS(403, f.auth.ResetAccount(f.store, admin, oid, "h", f.info).status);
		TEST_ASSERT_EQUALS(403, f.auth.CreateAccount(f.store, admin, "adm2", Role::Admin, "h", f.info).outcome.status);
		AuthService::AccountChange promote;
		promote.role = Role::Admin;
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, admin, gid, promote, f.info).status);
		// ... but manages a gm.
		AuthService::AccountChange to_ro;
		to_ro.role = Role::ReadOnly;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, admin, gid, to_ro, f.info).ok());
		TEST_ASSERT(f.store.AccountById(gid)->role == Role::ReadOnly);
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("admin.role"));
		// A gm cannot manage at all.
		auto gm = AuthService::CallerFor(*f.store.AccountById(gid), "web");
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, gm, aid, disable, f.info).status);

		// Grants: none can be given before step 5 (answer 34), not even by the owner to a content developer.
		auto did = f.auth.CreateAccount(f.store, boss, "dev", Role::ContentDeveloper, "h", f.info).id;
		AuthService::AccountChange grant;
		grant.grants = hs::control::auth::kGrantQuestsEdit;
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, admin, did, grant, f.info).status);
		TEST_ASSERT_EQUALS(400, f.auth.ChangeAccount(f.store, boss, gid, grant, f.info).status);
		TEST_ASSERT_EQUALS(400, f.auth.ChangeAccount(f.store, boss, did, grant, f.info).status);
		TEST_ASSERT_EQUALS(uint32_t(0), f.store.AccountById(did)->grants);
		// A grant already stored (the column stays for step 5) adds nothing, the owner can clear it, and a role
		// change drops it.
		TEST_ASSERT(f.store.SetAccess(did, Role::ContentDeveloper, false, hs::control::auth::kGrantQuestsEdit) ==
		            hs::control::auth::AccessResult::Ok);
		TEST_ASSERT(!(AuthService::CallerFor(*f.store.AccountById(did), "web").perms & hs::control::auth::kQuestsEdit));
		AuthService::AccountChange ungrant;
		ungrant.grants = 0;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, did, ungrant, f.info).ok());
		TEST_ASSERT_EQUALS(uint32_t(0), f.store.AccountById(did)->grants);
		f.store.SetAccess(did, Role::ContentDeveloper, false, hs::control::auth::kGrantQuestsEdit);
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, did, to_ro, f.info).ok());
		TEST_ASSERT_EQUALS(uint32_t(0), f.store.AccountById(did)->grants);

		// An API token, even an owner's, does not manage accounts (it could make a login that outlives it).
		auto owner_token = f.auth.CreateToken(f.store, boss, "script", std::nullopt, 86400, f.info);
		auto via_token   = *f.auth.Authenticate(f.store, owner_token.token);
		TEST_ASSERT(via_token.perms & hs::control::auth::kAdminsManage);
		TEST_ASSERT_EQUALS(403, f.auth.CreateAccount(f.store, via_token, "x", Role::Owner, "h", f.info).outcome.status);
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, via_token, gid, promote, f.info).status);
		TEST_ASSERT_EQUALS(403, f.auth.ResetAccount(f.store, via_token, gid, "h", f.info).status);
		TEST_ASSERT_EQUALS(403, f.auth.MayManage(f.store, via_token, gid).status);
		TEST_ASSERT(!f.store.AccountByName("x"));

		// Not yourself; not the last enabled owner.
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, boss, boss.admin_id, disable, f.info).status);
		auto own2 = AuthService::CallerFor(*f.store.AccountById(oid), "web");
		TEST_ASSERT(f.auth.ChangeAccount(f.store, own2, boss.admin_id, disable, f.info).ok()); // two owners: allowed
		AuthService::AccountChange enable;
		enable.disabled = false;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, own2, boss.admin_id, enable, f.info).ok());
		AuthService::AccountChange demote;
		demote.role = Role::Admin;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, oid, demote, f.info).ok());
		// Now boss is the only owner: another owner (re-promoted) may not demote it below... make one to try.
		auto o3   = f.auth.CreateAccount(f.store, boss, "own3", Role::Owner, "h", f.info).id;
		auto own3 = AuthService::CallerFor(*f.store.AccountById(o3), "web");
		TEST_ASSERT(f.auth.ChangeAccount(f.store, own3, boss.admin_id, disable, f.info).ok());
		// own3 is now the last enabled owner: boss (disabled) cannot be the one to act, and own3 cannot disable itself.
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, own3, o3, disable, f.info).status);

		// Disabling ends the account's sessions; a reset clears TOTP and requires a new password.
		f.auth.ChangeAccount(f.store, own3, boss.admin_id, enable, f.info);
		auto session = f.Login("boss", f.owner_secret);
		TEST_ASSERT(f.auth.ChangeAccount(f.store, own3, boss.admin_id, disable, f.info).ok());
		TEST_ASSERT(!f.auth.Authenticate(f.store, session.token));
		TEST_ASSERT(f.auth.ResetAccount(f.store, own3, boss.admin_id, "fresh", f.info).ok());
		auto reset = *f.store.AccountById(boss.admin_id);
		TEST_ASSERT(reset.must_change_password);
		TEST_ASSERT(reset.totp_secret.empty());
		TEST_ASSERT_EQUALS(std::string("fresh"), reset.password_hash);
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("admin.reset"));
	}

	void DemotionTest()
	{
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		auto    aid  = f.auth.CreateAccount(f.store, boss, "adm", Role::Admin, "h", f.info).id;
		auto    adm  = AuthService::CallerFor(*f.store.AccountById(aid), "web");
		auto    tok  = f.auth.CreateToken(f.store, adm, "script", std::nullopt, 7 * 86400, f.info);
		TEST_ASSERT(tok.outcome.ok());
		TEST_ASSERT(tok.row.role == Role::Admin);
		auto c = f.auth.Authenticate(f.store, tok.token);
		TEST_ASSERT(c->via_token);
		TEST_ASSERT(c->perms & hs::control::auth::kAdminsManage);
		TEST_ASSERT_EQUALS(std::string("cli"), c->AuditSource());

		// Demoted to gm: the admin token is capped at once.
		AuthService::AccountChange to_gm;
		to_gm.role = Role::Gm;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, aid, to_gm, f.info).ok());
		c = f.auth.Authenticate(f.store, tok.token);
		TEST_ASSERT(c->role == Role::Gm);
		TEST_ASSERT(c->perms == hs::control::auth::RolePermissions(Role::Gm));

		// Disabled: the token is revoked, and enabling the account again does not bring it back.
		AuthService::AccountChange disable;
		disable.disabled = true;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, aid, disable, f.info).ok());
		std::string why;
		TEST_ASSERT(!f.auth.Authenticate(f.store, tok.token, &why));
		TEST_ASSERT_EQUALS(std::string("token revoked"), why);
		AuthService::AccountChange enable;
		enable.disabled = false;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, boss, aid, enable, f.info).ok());
		TEST_ASSERT(!f.auth.Authenticate(f.store, tok.token, &why));
		TEST_ASSERT_EQUALS(std::string("token revoked"), why);
	}

	void TokenTest()
	{
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		const int64_t day = 86400;
		// Expiry caps: owner and admin tokens 30 days, others 90.
		TEST_ASSERT_EQUALS(400, f.auth.CreateToken(f.store, boss, "t", std::nullopt, 31 * day, f.info).outcome.status);
		TEST_ASSERT(f.auth.CreateToken(f.store, boss, "t", std::nullopt, 30 * day, f.info).outcome.ok());
		TEST_ASSERT(f.auth.CreateToken(f.store, boss, "t", Role::Gm, 90 * day, f.info).outcome.ok());
		TEST_ASSERT_EQUALS(400, f.auth.CreateToken(f.store, boss, "t", Role::Gm, 91 * day, f.info).outcome.status);
		TEST_ASSERT_EQUALS(400, f.auth.CreateToken(f.store, boss, "t", Role::Gm, 0, f.info).outcome.status);
		// The shape: hst_ + 43 base64url characters, stored as a hash only.
		auto t = f.auth.CreateToken(f.store, boss, "probe", Role::ReadOnly, day, f.info);
		TEST_ASSERT(t.token.rfind("hst_", 0) == 0);
		TEST_ASSERT_EQUALS(size_t(47), t.token.size());
		TEST_ASSERT(t.row.token_hash == hs::control::auth::Sha256(t.token));
		auto c = f.auth.Authenticate(f.store, t.token);
		TEST_ASSERT(c->perms == hs::control::auth::RolePermissions(Role::ReadOnly));
		// Not above the account's role.
		auto gid = f.auth.CreateAccount(f.store, boss, "gm1", Role::Gm, "h", f.info).id;
		auto gm  = AuthService::CallerFor(*f.store.AccountById(gid), "web");
		TEST_ASSERT_EQUALS(403, f.auth.CreateToken(f.store, gm, "t", Role::ContentDeveloper, day, f.info).outcome.status);
		// Not made with another token.
		TEST_ASSERT_EQUALS(403, f.auth.CreateToken(f.store, *c, "t", std::nullopt, day, f.info).outcome.status);
		// Expiry and revocation.
		f.now += day;
		std::string why;
		TEST_ASSERT(!f.auth.Authenticate(f.store, t.token, &why));
		TEST_ASSERT_EQUALS(std::string("token expired"), why);
		auto t2 = f.auth.CreateToken(f.store, boss, "probe2", Role::ReadOnly, day, f.info);
		TEST_ASSERT_EQUALS(404, f.auth.RevokeToken(f.store, gm, t2.row.id, f.info).status); // not theirs
		TEST_ASSERT_EQUALS(403, f.auth.ListTokens(f.store, gm, boss.admin_id).outcome.status);
		TEST_ASSERT(f.auth.RevokeToken(f.store, boss, t2.row.id, f.info).ok());
		TEST_ASSERT_EQUALS(409, f.auth.RevokeToken(f.store, boss, t2.row.id, f.info).status);
		TEST_ASSERT(!f.auth.Authenticate(f.store, t2.token, &why));
		TEST_ASSERT_EQUALS(std::string("token revoked"), why);
		TEST_ASSERT_EQUALS(size_t(1), f.AuditCount("token.revoke"));
	}

	void ResetRevokesTokensTest()
	{
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		auto    gid  = f.auth.CreateAccount(f.store, boss, "gm1", Role::Gm, "h", f.info).id;
		auto    aid  = f.auth.CreateAccount(f.store, boss, "adm", Role::Admin, "h", f.info).id;
		auto    gm   = AuthService::CallerFor(*f.store.AccountById(gid), "web");
		auto    adm  = AuthService::CallerFor(*f.store.AccountById(aid), "web");
		auto    tok  = f.auth.CreateToken(f.store, gm, "script", std::nullopt, 86400, f.info);
		auto    tok2 = f.auth.CreateToken(f.store, gm, "script2", std::nullopt, 86400, f.info);
		TEST_ASSERT(f.auth.Authenticate(f.store, tok.token).has_value());

		// A manager sees and revokes another account's tokens.
		auto list = f.auth.ListTokens(f.store, adm, gid);
		TEST_ASSERT(list.outcome.ok());
		TEST_ASSERT_EQUALS(size_t(2), list.items.size());
		TEST_ASSERT(f.auth.RevokeToken(f.store, adm, tok2.row.id, f.info).ok());
		TEST_ASSERT(!f.auth.Authenticate(f.store, tok2.token));
		// ... but not an owner's (an admin does not manage owners).
		auto boss_tok = f.auth.CreateToken(f.store, boss, "b", Role::ReadOnly, 86400, f.info);
		TEST_ASSERT_EQUALS(404, f.auth.RevokeToken(f.store, adm, boss_tok.row.id, f.info).status);
		TEST_ASSERT_EQUALS(403, f.auth.ListTokens(f.store, adm, boss.admin_id).outcome.status);

		// A reset revokes the account's tokens for good.
		TEST_ASSERT(f.auth.ResetAccount(f.store, boss, gid, "fresh", f.info).ok());
		std::string why;
		TEST_ASSERT(!f.auth.Authenticate(f.store, tok.token, &why));
		TEST_ASSERT_EQUALS(std::string("token revoked"), why);
		TEST_ASSERT(f.store.audit.back().message.find("1 token(s) revoked") != std::string::npos);
	}

	void LastOwnerTest()
	{
		using hs::control::auth::AccessResult;
		Fixture f;
		auto    boss = f.Login("boss", f.owner_secret).caller;
		auto    oid  = f.auth.CreateAccount(f.store, boss, "own2", Role::Owner, "h", f.info).id;
		// The store checks and writes in one step: of two owners demoting each other, the second is refused.
		TEST_ASSERT(f.store.SetAccess(oid, Role::Admin, false, 0) == AccessResult::Ok);
		TEST_ASSERT(f.store.SetAccess(boss.admin_id, Role::Admin, false, 0) == AccessResult::LastOwner);
		TEST_ASSERT(f.store.SetAccess(boss.admin_id, Role::Owner, true, 0) == AccessResult::LastOwner);
		TEST_ASSERT(f.store.AccountById(boss.admin_id)->role == Role::Owner);
		TEST_ASSERT(f.store.SetAccess(9999, Role::Gm, false, 0) == AccessResult::Missing);
		// Through the service: 409.
		f.store.SetAccess(oid, Role::Owner, false, 0);
		auto own2 = AuthService::CallerFor(*f.store.AccountById(oid), "web");
		AuthService::AccountChange demote;
		demote.role = Role::Admin;
		TEST_ASSERT(f.auth.ChangeAccount(f.store, own2, boss.admin_id, demote, f.info).ok());
		auto boss_now = AuthService::CallerFor(*f.store.AccountById(boss.admin_id), "web");
		TEST_ASSERT_EQUALS(403, f.auth.ChangeAccount(f.store, boss_now, oid, demote, f.info).status); // admin vs owner
		f.store.SetAccess(boss.admin_id, Role::Owner, false, 0);
		f.store.SetAccess(oid, Role::Owner, true, 0); // own2 disabled: boss is the last enabled owner
		auto own3 = f.auth.CreateAccount(f.store, boss, "own3", Role::Owner, "h", f.info).id;
		f.store.SetAccess(own3, Role::Owner, true, 0);
		TEST_ASSERT(f.store.SetAccess(boss.admin_id, Role::Gm, false, 0) == AccessResult::LastOwner);
	}

	void WsTicketTest()
	{
		Fixture f;
		auto    t = f.Login("boss", f.owner_secret);
		auto    c = *f.auth.Authenticate(f.store, t.token);
		auto ticket = f.auth.IssueWsTicket(c);
		TEST_ASSERT_EQUALS(c.Key(), f.auth.UseWsTicket(ticket)->Key());
		TEST_ASSERT(!f.auth.UseWsTicket(ticket)); // used twice: refused
		auto late = f.auth.IssueWsTicket(c);
		f.now += 31;
		TEST_ASSERT(!f.auth.UseWsTicket(late)); // after 30 s
		TEST_ASSERT(!f.auth.UseWsTicket("made-up"));

		// The socket's re-check (slice M7): the caller as it stands, without touching last_seen_at.
		const auto seen = f.store.SessionByHash(c.session_hash)->last_seen_at;
		f.now += 120;
		auto again = f.auth.Revalidate(f.store, c);
		TEST_ASSERT(again.has_value());
		TEST_ASSERT_EQUALS(c.Key(), again->Key());
		TEST_ASSERT_EQUALS(seen, f.store.SessionByHash(c.session_hash)->last_seen_at);
		// logout drops the session's unused tickets (not another session's): none opens a socket afterwards
		auto other    = *f.auth.Authenticate(f.store, f.Login("boss", f.owner_secret).token);
		auto pending  = f.auth.IssueWsTicket(c);
		auto theirs   = f.auth.IssueWsTicket(other);
		TEST_ASSERT_EQUALS(size_t(2), f.auth.WsTicketCount());
		f.auth.Logout(f.store, c, f.info);
		TEST_ASSERT(!f.auth.Revalidate(f.store, c));
		TEST_ASSERT(!f.auth.UseWsTicket(pending));
		TEST_ASSERT_EQUALS(other.Key(), f.auth.UseWsTicket(theirs)->Key());

		// An API token: re-checked by its hash; revoked, it ends.
		auto boss = f.Login("boss", f.owner_secret).caller;
		auto tok  = f.auth.CreateToken(f.store, boss, "ws", std::nullopt, 86400, f.info);
		auto tc   = *f.auth.Authenticate(f.store, tok.token);
		TEST_ASSERT(!tc.token_hash.empty());
		TEST_ASSERT(f.auth.Revalidate(f.store, tc).has_value());
		TEST_ASSERT(f.auth.RevokeToken(f.store, boss, tc.token_id, f.info).ok());
		TEST_ASSERT(!f.auth.Revalidate(f.store, tc));
		hs::control::auth::Caller nothing;
		TEST_ASSERT(!f.auth.Revalidate(f.store, nothing));
	}

	void DurationTest()
	{
		using hs::control::auth::ParseDuration;
		TEST_ASSERT_EQUALS(int64_t(86400), *ParseDuration("1d"));
		TEST_ASSERT_EQUALS(int64_t(43200), *ParseDuration("12h"));
		TEST_ASSERT_EQUALS(int64_t(5400), *ParseDuration("90m"));
		TEST_ASSERT_EQUALS(int64_t(45), *ParseDuration("45"));
		TEST_ASSERT(!ParseDuration("0d"));
		TEST_ASSERT(!ParseDuration("-1d"));
		TEST_ASSERT(!ParseDuration("d"));
		TEST_ASSERT(!ParseDuration("1w"));
		TEST_ASSERT(hs::control::auth::ValidName("probe-1.a_b"));
		TEST_ASSERT(!hs::control::auth::ValidName(""));
		TEST_ASSERT(!hs::control::auth::ValidName(std::string(65, 'a')));
	}

	void RouterSessionTest()
	{
		using namespace hs::control::http;
		using hs::control::auth::Caller;
		Router router;
		std::string seen;
		router.AddSession("GET", "audit", hs::control::auth::kAuditRead, [&](Request& r, Reply reply) {
			seen = r.caller ? r.caller->name : "";
			reply(Response::Json(200, "{}"));
		});
		router.AddSession("POST", "auth/password", 0, [&](Request&, Reply reply) { reply(Response::Json(200, "{}")); }, true);

		std::map<std::string, Caller> sessions;
		Caller gm;
		gm.admin_id = 2;
		gm.name     = "gm1";
		gm.role     = Role::Gm;
		gm.perms    = hs::control::auth::RolePermissions(Role::Gm);
		gm.session_hash = "g";
		Caller ro = gm;
		ro.name   = "ro";
		ro.perms  = hs::control::auth::RolePermissions(Role::ReadOnly);
		ro.session_hash = "r";
		Caller temp = gm;
		temp.must_change_password = true;
		temp.session_hash = "t";
		sessions["tok-gm"]   = gm;
		sessions["tok-ro"]   = ro;
		sessions["tok-temp"] = temp;
		router.SetAuthenticator([&](const std::string& bearer, AuthDone done) {
			auto it = sessions.find(bearer);
			done(it == sessions.end() ? std::nullopt : std::optional<Caller>(it->second));
		});
		router.SetSessionRateLimiter(std::make_shared<KeyedRateLimiter>(20.0, 3.0, [] {
			return std::chrono::steady_clock::time_point(); // a frozen clock: no refill
		}));

		auto call = [&](const std::string& method, const std::string& path, std::optional<std::string> auth,
		                std::optional<std::string> cookie = std::nullopt) {
			Request r;
			r.method = method;
			r.path   = path;
			if (auth) r.headers["authorization"] = *auth;
			if (cookie) r.headers["cookie"] = *cookie;
			Response out;
			router.Dispatch(r, [&out](Response x) { out = std::move(x); });
			return out;
		};
		// No Authorization: 401, a cookie does not count.
		TEST_ASSERT_EQUALS(401, call("GET", "/api/v1/audit", std::nullopt, std::string("session=tok-gm")).status);
		TEST_ASSERT_EQUALS(401, call("GET", "/api/v1/audit", std::string("Basic tok-gm")).status);
		TEST_ASSERT_EQUALS(401, call("GET", "/api/v1/audit", std::string("Bearer nope")).status);
		// The role check.
		auto denied = call("GET", "/api/v1/audit", std::string("Bearer tok-ro"));
		TEST_ASSERT_EQUALS(403, denied.status);
		TEST_ASSERT_EQUALS(std::string("forbidden"), denied.error_code);
		TEST_ASSERT(denied.body.find("audit.read") != std::string::npos);
		TEST_ASSERT(seen.empty());
		TEST_ASSERT_EQUALS(200, call("GET", "/api/v1/audit", std::string("bearer   tok-gm ")).status);
		TEST_ASSERT_EQUALS(std::string("gm1"), seen);
		// A temporary password allows only the routes marked for it.
		TEST_ASSERT_EQUALS(std::string("password_change_required"),
		                   call("GET", "/api/v1/audit", std::string("Bearer tok-temp")).error_code);
		TEST_ASSERT_EQUALS(200, call("POST", "/api/v1/auth/password", std::string("Bearer tok-temp")).status);
		// Per-session rate limit (a burst of 3 here, the clock frozen): gm has used 1 of 3.
		TEST_ASSERT_EQUALS(200, call("GET", "/api/v1/audit", std::string("Bearer tok-gm")).status);
		TEST_ASSERT_EQUALS(200, call("GET", "/api/v1/audit", std::string("Bearer tok-gm")).status);
		TEST_ASSERT_EQUALS(429, call("GET", "/api/v1/audit", std::string("Bearer tok-gm")).status);
		// Another session has its own bucket.
		TEST_ASSERT_EQUALS(403, call("GET", "/api/v1/audit", std::string("Bearer tok-ro")).status);
	}
};
