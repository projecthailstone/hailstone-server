#pragma once

#include <string>
#include <string_view>
#include <optional>

namespace hs::control {

bool IsValidDiscordCrashWebhookUrl(std::string_view url) noexcept;
enum class DestinationWriteResult { Applied, Unchanged, Uncertain };
DestinationWriteResult SetDiscordCrashWebhookDestination(const std::string& absolute_path, std::string_view url) noexcept;
DestinationWriteResult ClearDiscordCrashWebhookDestination(const std::string& absolute_path) noexcept;
bool HasDiscordCrashWebhookDestination(const std::string& absolute_path) noexcept;
bool IsDiscordCrashWebhookDestinationPathUsable(const std::string& absolute_path) noexcept;
bool CleanupDiscordCrashWebhookTemporaryFiles(const std::string& absolute_path) noexcept;
// Empty fingerprint means no destination is configured; nullopt means the file or parent could not be inspected safely.
std::optional<std::string> DiscordCrashWebhookDestinationFingerprint(const std::string& absolute_path) noexcept;
std::string DiscordCrashWebhookUrlFingerprint(std::string_view url) noexcept;

} // namespace hs::control
