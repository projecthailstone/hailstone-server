#include "hs-control/api/mercenary_copy.h"
#undef NDEBUG
#include <cassert>
#include <string>
#include <vector>

using hs::control::mercenary::CopyPlan;
using hs::control::mercenary::PlanCopy;

int main() {
  assert(!PlanCopy("Hero", 0, {}));
  assert(!PlanCopy("Hero", -1, {}));
  assert(!PlanCopy("Hero", -100, {}));

  {
    auto r = PlanCopy("Knight", 5, {});
    assert(r.has_value());
    assert(r->slot == 0);
    assert(r->name == "Knight Copy");
  }

  {
    auto r = PlanCopy("Archer", 5, {0});
    assert(r.has_value());
    assert(r->slot == 1);
    assert(r->name == "Archer Copy");
  }

  {
    auto r = PlanCopy("Mage", 5, {0, 1});
    assert(r.has_value());
    assert(r->slot == 2);
    assert(r->name == "Mage Copy");
  }

  {
    std::vector<int> all11 = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    assert(!PlanCopy("Full", 20, all11));
  }

  {
    auto r = PlanCopy("Rogue", 15, {0, 1, 2});
    assert(r.has_value());
    assert(r->slot == 3);
  }

  {
    auto r = PlanCopy("Cleric", 3, {0, 1, 2});
    assert(!r.has_value()); // All effective slots (0..2) are occupied
  }

  {
    auto r = PlanCopy("Druid", 2, {0, 1});
    assert(!r.has_value());
  }

  assert(!PlanCopy("X", 5, {11}));
  assert(!PlanCopy("X", 5, {-1}));
  assert(!PlanCopy("X", 5, {100}));

  assert(!PlanCopy("X", 5, {2, 2}));
  assert(!PlanCopy("X", 5, {0, 0, 1}));

  assert(!PlanCopy(std::string_view("He\x00lo", 5), 5, {})); // NUL in middle
  assert(!PlanCopy(std::string_view("A\x1F"
                                    "B",
                                    3),
                   5, {})); // US (control)
  assert(!PlanCopy(
      std::string_view("\x7F"), 5,
      {})); // DEL only -> also empty after trim? No, DEL is not space. Reject.

  {
    auto r = PlanCopy("   Warrior   ", 5, {});
    assert(r.has_value());
    assert(r->name == "Warrior Copy");
  }

  assert(!PlanCopy("", 5, {}));
  assert(!PlanCopy("     ", 5, {}));
  assert(!PlanCopy("   ", 5, {}));

  {
    auto r = PlanCopy(" A ", 5, {});
    assert(r.has_value());
    assert(r->name == "A Copy");
  }

  {
    std::string multibyte_name;
    for (int i = 0; i < 19; ++i) {
      multibyte_name += "\xE4\xB8\x96"; // 世, 3 bytes each -> 57 bytes total
    }
    multibyte_name += "\xE4\xB8\x96"; // now 60 bytes

    auto r = PlanCopy(multibyte_name, 5, {});
    assert(r.has_value());
    assert(r->name.size() <= 63);
    assert(r->name.size() >= 5);
    assert(r->name.substr(r->name.size() - 5) == " Copy");
    std::string name_part = r->name.substr(0, r->name.size() - 5);
    assert(name_part.size() == 57);
  }

  {
    std::string mb2;
    for (int i = 0; i < 28; ++i) {
      mb2 += "\xC3\xA9"; // é, 2 bytes each -> 56 bytes
    }
    mb2 += "\xF0\x9F\x98\x80"; // total 60 bytes

    auto r = PlanCopy(mb2, 5, {});
    assert(r.has_value());
    std::string name_part = r->name.substr(0, r->name.size() - 5);
    assert(name_part.size() == 56);
    assert(r->name.size() <= 63);
  }

  {
    std::string exact58(58, 'A');
    auto r = PlanCopy(exact58, 5, {});
    assert(r.has_value());
    assert(r->name.size() == 63); // 58 + 5 = 63
    assert(r->name.substr(0, 58) == exact58);
    assert(r->name.substr(58) == " Copy");
  }

  {
    std::string over59(59, 'B');
    auto r = PlanCopy(over59, 5, {});
    assert(r.has_value());
    assert(r->name.size() == 63);
    assert(r->name.substr(0, 58) == std::string(58, 'B'));
  }

  {
    std::string big(100, 'Z');
    auto r = PlanCopy(big, 5, {});
    assert(r.has_value());
    assert(r->name.size() == 63);
    assert(r->name.substr(0, 58) == std::string(58, 'Z'));
    assert(r->name.substr(58) == " Copy");
  }

  {
    const std::string with_nul("Hello\0World", 11);
    assert(!PlanCopy(with_nul, 5, {}));
  }

  {
    auto r = PlanCopy("Nobody", 11, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
    assert(!r.has_value());
  }

  {
    auto r = PlanCopy("Nobody", 4, {0, 1, 2, 3});
    assert(!r.has_value());
  }

  {
    auto r = PlanCopy("Solo", 1, {});
    assert(r.has_value());
    assert(r->slot == 0);
    assert(r->name == "Solo Copy");
  }

  {
    auto r = PlanCopy("Solo", 1, {0});
    assert(!r.has_value());
  }

  {
    auto r = PlanCopy("Test", 3, {0, 1, 5});
    assert(r.has_value());
    assert(r->slot == 2); // slot 2 is free within effective range
  }

  {

    auto r = PlanCopy(std::string(57, 'C') + " D", 5, {});
    assert(r && r->name == std::string(57, 'C') + " Copy");
  }
  {
    std::string mb_name = "\xC3\xA9\xE4\xB8\x96"; // é + 世
    auto r = PlanCopy(mb_name, 5, {});
    assert(r.has_value());
    assert(r->name == "é世 Copy");
  }

  {
    std::vector<int> occ = {0, 2, 4, 6, 8, 10};
    auto r = PlanCopy("Partial", 11, occ);
    assert(r.has_value());
    assert(r->slot == 1); // first free is slot 1
  }

  {
    std::string with_del = "Good\x7F"
                           "Bad";
    assert(!PlanCopy(with_del, 5, {}));
  }

  {
    assert(!PlanCopy("  \x01  ", 5, {}));
  }

  return 0;
}
