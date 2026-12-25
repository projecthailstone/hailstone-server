#ifndef HS_CONTROL_MERCENARY_COPY_H
#define HS_CONTROL_MERCENARY_COPY_H

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::control::mercenary {

struct CopyPlan {
  int slot;
  std::string name;
};

inline std::optional<CopyPlan> PlanCopy(std::string_view name,
                                        int configured_slots,
                                        const std::vector<int> &occupied) {
  if (configured_slots <= 0)
    return std::nullopt;

  const int effective_slots = std::min(11, configured_slots);

  {
    std::vector<bool> seen(11, false);
    for (int s : occupied) {
      if (s < 0 || s > 10)
        return std::nullopt;
      if (seen[s])
        return std::nullopt;
      seen[s] = true;
    }
  }

  int chosen_slot = -1;
  for (int s = 0; s < effective_slots; ++s) {
    bool is_occupied = false;
    for (int o : occupied) {
      if (o == s) {
        is_occupied = true;
        break;
      }
    }
    if (!is_occupied) {
      chosen_slot = s;
      break;
    }
  }

  if (chosen_slot < 0)
    return std::nullopt;

  for (unsigned char ch : name) {
    if (ch <= 0x1F || ch == 0x7F)
      return std::nullopt;
  }

  std::string_view trimmed = name;
  while (!trimmed.empty() && trimmed.front() == ' ')
    trimmed.remove_prefix(1);
  while (!trimmed.empty() && trimmed.back() == ' ')
    trimmed.remove_suffix(1);

  if (trimmed.empty())
    return std::nullopt;

  constexpr std::string_view suffix{" Copy"};
  constexpr std::size_t max_name_bytes = 63 - suffix.size(); // 58

  std::string base(trimmed);

  if (base.size() > max_name_bytes) {
    std::size_t cut = max_name_bytes;
    while (cut > 0 && (static_cast<unsigned char>(base[cut]) & 0xC0) == 0x80) {
      --cut;
    }
    base.resize(cut);
  }

  while (!base.empty() && base.back() == ' ')
    base.pop_back();

  std::string result = base;
  result.append(suffix);
  return CopyPlan{chosen_slot, std::move(result)};
}

} // namespace hs::control::mercenary

#endif // HS_CONTROL_MERCENARY_COPY_H
