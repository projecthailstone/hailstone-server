#pragma once

#include <string>

namespace hs::control::quests {

std::string RunSource(const std::string& helper, const std::string& kind,
                      const std::string& repo, const std::string& ref, bool legacy);

} // namespace hs::control::quests
