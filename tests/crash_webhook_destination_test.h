#pragma once

#include "hs-control/crash_webhook_destination.h"
#include "hs-control/control_config.h"
#include "cppunit/cpptest.h"

#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <string>

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hs::control {

class CrashWebhookDestinationTest : public Test::Suite {
public:
	CrashWebhookDestinationTest()
	{
		TEST_ADD(CrashWebhookDestinationTest::Validation);
		TEST_ADD(CrashWebhookDestinationTest::ConfigPath);
		TEST_ADD(CrashWebhookDestinationTest::PrivateFileLifecycle);
	}

private:
	void Validation()
	{
		const std::string prefix = "https://discord.com/api/webhooks/";
		TEST_ASSERT(IsValidDiscordCrashWebhookUrl(prefix + "1/" + std::string(16, 'a')));
		TEST_ASSERT(IsValidDiscordCrashWebhookUrl(prefix + std::string(24, '9') + "/" + std::string(256, '-')));
		for (const auto& value : {
			prefix + "/" + std::string(16, 'a'),
			prefix + std::string(25, '9') + "/" + std::string(16, 'a'),
			prefix + "1/" + std::string(15, 'a'),
			prefix + "1/" + std::string(257, 'a'),
			prefix + "1/" + std::string(15, 'a') + ">",
			prefix + "1/" + std::string(16, 'a') + "?x=1",
			prefix + "1/" + std::string(16, 'a') + "\n",
		}) TEST_ASSERT(!IsValidDiscordCrashWebhookUrl(value));
	}

	void ConfigPath()
	{
		ControlConfig config;
		ConfigProblems problems;
		ParseControlConfig(R"({"control":{"crash_alert_destination_file":"/var/lib/hs-private/hook"}})", config, problems);
		TEST_ASSERT(problems.errors.empty());
		TEST_ASSERT_EQUALS(std::string("/var/lib/hs-private/hook"), config.crash_alert_destination_file);
		ControlConfig invalid;
		ConfigProblems invalid_problems;
		ParseControlConfig(R"({"control":{"crash_alert_destination_file":"relative/hook"}})", invalid, invalid_problems);
		TEST_ASSERT(!invalid_problems.errors.empty());
		for (const auto& unsafe : {"/var/lib/hs-private/../hook", "/var/lib/hs-private/./hook"}) {
			ControlConfig rejected;
			ConfigProblems rejected_problems;
			const std::string document = std::string(R"({"control":{"crash_alert_destination_file":")") + unsafe + R"("}})";
			ParseControlConfig(document, rejected, rejected_problems);
			TEST_ASSERT(!rejected_problems.errors.empty());
		}
		ControlConfig reserved;
		ConfigProblems reserved_problems;
		ParseControlConfig(R"({"control":{"crash_alert_destination_file":"/var/lib/hs-private/.hs-crash-webhook-user"}})",
		                   reserved, reserved_problems);
		TEST_ASSERT(!reserved_problems.errors.empty());
		for (const auto* unsafe : {"/var/lib/hs-private/.HS-CRASH-WEBHOOK-user", "/var/lib/hs-private/hook/"}) {
			ControlConfig rejected;
			ConfigProblems rejected_problems;
			const std::string document = std::string(R"({"control":{"crash_alert_destination_file":")") + unsafe + R"("}})";
			ParseControlConfig(document, rejected, rejected_problems);
			TEST_ASSERT(!rejected_problems.errors.empty());
		}
	}

	void PrivateFileLifecycle()
	{
#ifdef _WIN32
		TEST_ASSERT(SetDiscordCrashWebhookDestination("C:\\private\\hook", "https://discord.com/api/webhooks/1/aaaaaaaaaaaaaaaa") ==
		            DestinationWriteResult::Unchanged);
#else
		char pattern[] = "/tmp/hs-crash-webhook-test-XXXXXX";
		char* directory = ::mkdtemp(pattern);
		TEST_ASSERT(directory != nullptr);
		const std::filesystem::path root(directory);
		const auto file = (root / "destination").string();
		const std::string url = "https://discord.com/api/webhooks/123/abcdefghijklmnop";
		const auto stale_temp = root / ".hs-crash-webhook-stale-7";
		{ std::ofstream out(stale_temp); out << url << '\n'; }
		TEST_ASSERT(::chmod(stale_temp.c_str(), 0600) == 0);
		TEST_ASSERT(!HasDiscordCrashWebhookDestination(file));
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file, url) == DestinationWriteResult::Applied);
		TEST_ASSERT(!std::filesystem::exists(stale_temp));
		TEST_ASSERT(SetDiscordCrashWebhookDestination((root / ".hs-crash-webhook-destination").string(), url) ==
		            DestinationWriteResult::Unchanged);
		TEST_ASSERT(SetDiscordCrashWebhookDestination((root / ".HS-CRASH-WEBHOOK-destination").string(), url) ==
		            DestinationWriteResult::Unchanged);
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file + "/", url) == DestinationWriteResult::Unchanged);
		TEST_ASSERT(HasDiscordCrashWebhookDestination(file));
		const auto first_fingerprint = DiscordCrashWebhookDestinationFingerprint(file);
		TEST_ASSERT(first_fingerprint && !first_fingerprint->empty());
		TEST_ASSERT(first_fingerprint->find(url) == std::string::npos);
		const std::string replacement = "https://discord.com/api/webhooks/124/qrstuvwxyzabcdef";
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file, replacement) == DestinationWriteResult::Applied);
		const auto replacement_fingerprint = DiscordCrashWebhookDestinationFingerprint(file);
		TEST_ASSERT(replacement_fingerprint && *replacement_fingerprint != *first_fingerprint);
		struct stat info{};
		TEST_ASSERT(::lstat(file.c_str(), &info) == 0);
		TEST_ASSERT(S_ISREG(info.st_mode) && (info.st_mode & 07777) == 0600 && info.st_nlink == 1);
		std::ifstream saved(file);
		std::string contents;
		std::getline(saved, contents);
		TEST_ASSERT_EQUALS(replacement, contents);
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(file) == DestinationWriteResult::Applied);
		const auto startup_stale = root / ".hs-crash-webhook-stale-8";
		{ std::ofstream out(startup_stale); out << url << '\n'; }
		TEST_ASSERT(::chmod(startup_stale.c_str(), 0600) == 0);
		TEST_ASSERT(CleanupDiscordCrashWebhookTemporaryFiles(file));
		TEST_ASSERT(!std::filesystem::exists(startup_stale));
		TEST_ASSERT(!HasDiscordCrashWebhookDestination(file));
		const auto absent_fingerprint = DiscordCrashWebhookDestinationFingerprint(file);
		TEST_ASSERT(absent_fingerprint && absent_fingerprint->empty());
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(file) == DestinationWriteResult::Applied);
		{ std::ofstream out(file); out << "malformed destination"; }
		TEST_ASSERT(::chmod(file.c_str(), 0600) == 0);
		TEST_ASSERT(IsDiscordCrashWebhookDestinationPathUsable(file));
		TEST_ASSERT(!DiscordCrashWebhookDestinationFingerprint(file));
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file, url) == DestinationWriteResult::Applied);
		TEST_ASSERT(HasDiscordCrashWebhookDestination(file));
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(file) == DestinationWriteResult::Applied);

		const auto target = root / "target";
		{ std::ofstream out(target); out << "private"; }
		::chmod(target.c_str(), 0600);
		const auto link = root / "link";
		TEST_ASSERT(::symlink(target.c_str(), link.c_str()) == 0);
		TEST_ASSERT(SetDiscordCrashWebhookDestination(link.string(), url) == DestinationWriteResult::Unchanged);
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(link.string()) == DestinationWriteResult::Unchanged);
		const auto hardlink = root / "hardlink";
		TEST_ASSERT(::link(target.c_str(), hardlink.c_str()) == 0);
		TEST_ASSERT(!HasDiscordCrashWebhookDestination(hardlink.string()));
		TEST_ASSERT(SetDiscordCrashWebhookDestination(hardlink.string(), url) == DestinationWriteResult::Unchanged);
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(hardlink.string()) == DestinationWriteResult::Unchanged);
		const auto fifo = root / "fifo";
		TEST_ASSERT(::mkfifo(fifo.c_str(), 0600) == 0);
		TEST_ASSERT(!HasDiscordCrashWebhookDestination(fifo.string()));
		TEST_ASSERT(SetDiscordCrashWebhookDestination(fifo.string(), url) == DestinationWriteResult::Unchanged);

		const auto linked_parent = root / "parent-link";
		TEST_ASSERT(::symlink(root.c_str(), linked_parent.c_str()) == 0);
		TEST_ASSERT(SetDiscordCrashWebhookDestination((linked_parent / "other").string(), url) == DestinationWriteResult::Unchanged);
		const auto traverse = root / "traverse";
		const auto private_dir = traverse / "private";
		TEST_ASSERT(std::filesystem::create_directory(traverse));
		TEST_ASSERT(::chmod(traverse.c_str(), 0711) == 0);
		TEST_ASSERT(std::filesystem::create_directory(private_dir));
		TEST_ASSERT(::chmod(private_dir.c_str(), 0700) == 0);
		const auto searched_path = (private_dir / "destination").string();
		TEST_ASSERT(SetDiscordCrashWebhookDestination(searched_path, url) == DestinationWriteResult::Applied);
		TEST_ASSERT(HasDiscordCrashWebhookDestination(searched_path));
		TEST_ASSERT(ClearDiscordCrashWebhookDestination(searched_path) == DestinationWriteResult::Applied);

		TEST_ASSERT(::chmod(root.c_str(), 0755) == 0);
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file, url) == DestinationWriteResult::Unchanged);
		TEST_ASSERT(::chmod(root.c_str(), 0500) == 0);
		TEST_ASSERT(!IsDiscordCrashWebhookDestinationPathUsable(file));
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file, url) == DestinationWriteResult::Unchanged);
		TEST_ASSERT(::chmod(root.c_str(), 0700) == 0);
		TEST_ASSERT(SetDiscordCrashWebhookDestination(file + std::string("\0tail", 5), url) == DestinationWriteResult::Unchanged);
		std::filesystem::remove_all(root);
#endif
	}
};

} // namespace hs::control
