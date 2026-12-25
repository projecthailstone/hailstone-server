#include "hs-control/api/common.h"
#include "hs-control/api/mercenary_copy.h"
#include "hs-control/api/transactional.h"
#include "hs-control/maintenance.h"
#include <charconv>
#include <cmath>
#include <fmt/format.h>

namespace hs::control::api {

static std::optional<std::string>
EditAssignments(Database &db, const json &changes, const json &current) {
  if (!changes.is_object() || changes.empty() || !current.is_object())
    return std::nullopt;
  static constexpr std::pair<const char *, uint32_t> fields[] = {
      {"Name", 0},
      {"TemplateID", UINT32_MAX},
      {"StanceID", 9},
      {"MercSize", 0},
      {"Gender", 2},
      {"HP", 2147483647u},
      {"Mana", 2147483647u},
      {"Endurance", 2147483647u},
      {"TimerRemaining", UINT32_MAX},
      {"DrakkinHeritage", UINT32_MAX},
      {"DrakkinTattoo", UINT32_MAX},
      {"DrakkinDetails", UINT32_MAX},
      {"Face", 255},
      {"LuclinHairStyle", 255},
      {"LuclinHairColor", 255},
      {"LuclinEyeColor", 255},
      {"LuclinEyeColor2", 255},
      {"LuclinBeardColor", 255},
      {"LuclinBeard", 255}};
  if (current.size() != std::size(fields))
    return std::nullopt;
  size_t matched = 0;
  std::string out;
  for (const auto &[key, limit] : fields) {
    const auto old = current.find(key);
    if (old == current.end() || !old->is_string())
      return std::nullopt;
    const auto edit = changes.find(key);
    if (edit == changes.end())
      continue;
    if (!edit->is_string() || *edit == *old)
      return std::nullopt;
    ++matched;
    const auto &s = edit->get_ref<const std::string &>();
    const char *end = s.data() + s.size();
    std::string value;
    if (std::string_view(key) == "Name") {
      if (s.empty() || s.size() > 63 || s.front() == ' ' || s.back() == ' ')
        return std::nullopt;
      unsigned char previous = 0;
      for (unsigned char c : s) {
        if (c < 32 || c == 127 || (previous == 0xC2 && c >= 0x80 && c <= 0x9F))
          return std::nullopt;
        previous = c;
      }
      value = fmt::format("'{}'", db.Escape(s));
    } else if (std::string_view(key) == "MercSize") {
      double number = 0;
      const auto parsed =
          std::from_chars(s.data(), end, number, std::chars_format::general);
      if (parsed.ec != std::errc{} || parsed.ptr != end ||
          !std::isfinite(number) || number < 0.01 || number > 255)
        return std::nullopt;
      value = fmt::format("{}", number);
    } else {
      uint32_t number = 0;
      const auto parsed = std::from_chars(s.data(), end, number);
      if (parsed.ec != std::errc{} || parsed.ptr != end || number > limit ||
          std::to_string(number) != s)
        return std::nullopt;
      value = s;
    }
    if (!out.empty())
      out += ", ";
    out += fmt::format("`{}`={}", key, value);
  }
  if (matched != changes.size())
    return std::nullopt;
  return out;
}

static std::optional<json> SavedFields(Database &db, uint32_t owner,
                                       uint32_t id) {
  static constexpr const char *keys[] = {
      "Name",           "TemplateID",      "StanceID",
      "MercSize",       "Gender",          "HP",
      "Mana",           "Endurance",       "TimerRemaining",
      "Face",           "LuclinHairStyle", "LuclinHairColor",
      "LuclinEyeColor", "LuclinEyeColor2", "LuclinBeardColor",
      "LuclinBeard",    "DrakkinHeritage", "DrakkinTattoo",
      "DrakkinDetails"};

  std::string columns;
  for (const char *key : keys) {
    if (!columns.empty())
      columns += ',';
    columns += key;
  }

  auto rows = db.QueryDatabase(
      fmt::format("SELECT {} FROM mercs WHERE OwnerCharacterID={} AND "
                  "MercID={} FOR UPDATE",
                  columns, owner, id),
      false);
  if (!rows.Success() || rows.RowCount() != 1)
    return std::nullopt;

  auto r = rows.begin();
  json fields = json::object();
  for (std::size_t i = 0; i < std::size(keys); ++i) {
    const char *value = r[i];
    if (!value)
      return std::nullopt;
    fields[keys[i]] = value;
  }
  return fields;
}

static std::optional<json> Preview(Database &db, uint32_t owner, uint32_t id,
                                   bool deleting, bool status, bool editing) {
  auto rows = [](auto &res) {
    json out = json::array();
    for (auto r = res.begin(); r != res.end(); ++r) {
      json row = json::array();
      for (decltype(res.ColumnCount()) c = 0; c < res.ColumnCount(); ++c) {
        const char *v = r[c];
        row.push_back(v ? json(std::string(v)) : json(nullptr));
      }
      out.push_back(std::move(row));
    }
    return out;
  };
  auto parse = [](const json &value, int minimum) -> std::optional<int> {
    if (!value.is_string())
      return std::nullopt;
    std::string_view s = value.get_ref<const std::string &>();
    int n{};
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc{} || p != s.data() + s.size() || n < minimum)
      return std::nullopt;
    return n;
  };

  auto ownerRes =
      db.QueryDatabase(fmt::format("SELECT name FROM character_data WHERE "
                                   "id={} AND deleted_at IS NULL FOR UPDATE",
                                   owner),
                       false);
  if (!ownerRes.Success() || ownerRes.RowCount() != 1)
    return std::nullopt;
  const json ownerRows = rows(ownerRes);
  if (ownerRows.size() != 1 || !ownerRows[0][0].is_string())
    return std::nullopt;

  auto rosterRes = db.QueryDatabase(
      fmt::format(
          "SELECT MercID,Slot,Name,IsSuspended,SuspendedTime FROM mercs WHERE "
          "OwnerCharacterID={} ORDER BY MercID FOR UPDATE",
          owner),
      false);
  if (!rosterRes.Success())
    return std::nullopt;
  const json roster = rows(rosterRes);

  const std::string key = std::to_string(id);
  std::optional<std::string> sourceName;
  std::vector<int> occupied;
  for (const auto &row : roster) {
    const auto slot = parse(row[1], 0);
    if (!slot)
      return std::nullopt;
    occupied.push_back(*slot);
    if (row[0] == key) {
      if (!row[2].is_string())
        return std::nullopt;
      sourceName = row[2].get<std::string>();
    }
  }
  if (!sourceName)
    return std::nullopt;

  auto sourceRes = db.QueryDatabase(
      fmt::format("SELECT * FROM mercs WHERE OwnerCharacterID={} AND MercID={} "
                  "FOR UPDATE",
                  owner, id),
      false);
  if (!sourceRes.Success() || sourceRes.RowCount() != 1)
    return std::nullopt;
  const json source = rows(sourceRes);
  if (source.size() != 1)
    return std::nullopt;

  auto buffRes =
      db.QueryDatabase(fmt::format("SELECT * FROM merc_buffs WHERE MercId={} "
                                   "ORDER BY MercBuffId FOR UPDATE",
                                   id),
                       false);
  if (!buffRes.Success())
    return std::nullopt;
  const json buffs = rows(buffRes);

  if (deleting || editing) {
    json review = {{"sourceName", *sourceName},
                   {"ownerName", ownerRows[0][0]},
                   {"buffs", buffRes.RowCount()},
                   {"snapshot",
                    {{"owner", owner},
                     {"id", id},
                     {"source", source},
                     {"roster", roster},
                     {"buffs", buffs}}}};
    if (editing) {
      auto fields = SavedFields(db, owner, id);
      if (!fields)
        return std::nullopt;
      review["fields"] = *fields;
    }
    return review;
  }

  auto ruleRes =
      db.QueryDatabase(fmt::format("SELECT rule_value FROM rule_values WHERE "
                                   "rule_name='Mercs:MaxMercSlots' FOR UPDATE"),
                       false);
  if (!ruleRes.Success())
    return std::nullopt;
  const json rules = rows(ruleRes);

  int limit = rules.empty() ? 6 : 11;
  for (const auto &row : rules) {
    const auto value = parse(row[0], 1);
    if (!value)
      return std::nullopt;
    if (*value < limit)
      limit = *value;
  }

  if (status) {
    std::string activeName, deadline;
    bool suspended = false;
    int activeCount = 0;
    for (const auto &row : roster) {
      if (!row[0].is_string() || !row[2].is_string() ||
          (row[3] != "1" && row[3] != "0"))
        return std::nullopt;
      if (row[3] == "0") {
        activeName = row[2].get<std::string>();
        ++activeCount;
      }
      if (row[0] == key) {
        if (!row[4].is_string())
          return std::nullopt;
        deadline = row[4].get<std::string>();
        suspended = row[3] == "1";
      }
    }
    if (activeCount > 1 || sourceName->empty())
      return std::nullopt;
    return json{{"sourceName", *sourceName},
                {"ownerName", ownerRows[0][0]},
                {"activeName", activeName},
                {"deadline", deadline},
                {"suspended", suspended},
                {"snapshot",
                 {{"owner", owner},
                  {"id", id},
                  {"source", source},
                  {"roster", roster},
                  {"buffs", buffs},
                  {"limit", limit}}}};
  }

  auto plan = hs::control::mercenary::PlanCopy(*sourceName, limit, occupied);
  if (!plan)
    return std::nullopt;

  return json{{"name", plan->name},
              {"slot", plan->slot},
              {"ownerName", ownerRows[0][0]},
              {"sourceName", *sourceName},
              {"buffs", buffRes.RowCount()},
              {"snapshot",
               {{"source", source},
                {"roster", roster},
                {"buffs", buffs},
                {"limit", limit}}}};
}

static std::optional<json> DestinationPreview(Database &db, uint32_t owner,
                                              uint32_t mercId,
                                              const json &input,
                                              bool creating) {
  auto u32 = [](const json &value) -> std::optional<uint32_t> {
    if (!value.is_string())
      return std::nullopt;
    const auto &s = value.get_ref<const std::string &>();
    uint32_t n{};
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc{} || p != s.data() + s.size())
      return std::nullopt;
    return n;
  };
  auto rows = [](auto &res) {
    json out = json::array();
    for (auto r = res.begin(); r != res.end(); ++r) {
      json row = json::array();
      for (decltype(res.ColumnCount()) c = 0; c < res.ColumnCount(); ++c) {
        const char *v = r[c];
        row.push_back(v ? json(std::string(v)) : json(nullptr));
      }
      out.push_back(std::move(row));
    }
    return out;
  };

  if (!input.is_object() || !input.contains("target") ||
      !input.contains("slot"))
    return std::nullopt;
  const auto target = u32(input.at("target"));
  const auto slot = u32(input.at("slot"));
  // Canonical form only; slot 0 is allowed.
  if (!target || *target == 0 || !slot ||
      input.at("target") != std::to_string(*target) ||
      input.at("slot") != std::to_string(*slot))
    return std::nullopt;

  std::optional<json> preview = json::object();
  if (!creating) {
    preview = Preview(db, owner, mercId, true, false, false);
    if (!preview)
      return std::nullopt;

    const std::string key = std::to_string(mercId);
    bool found = false;
    for (const auto &row : preview->at("snapshot").at("roster")) {
      if (row[0] != key)
        continue;
      if (row[3] != "1") // active source: suspend first
        return std::nullopt;
      if (*target == owner && u32(row[1]) == slot) // no-op
        return std::nullopt;
      found = true;
    }
    if (!found)
      return std::nullopt;
  }
  auto nameRes = db.QueryDatabase(
      fmt::format("SELECT name FROM character_data WHERE id={} "
                  "AND deleted_at IS NULL FOR UPDATE",
                  *target),
      false);
  if (!nameRes.Success() || nameRes.RowCount() != 1)
    return std::nullopt;
  const json names = rows(nameRes);
  if (names.size() != 1 || !names[0][0].is_string())
    return std::nullopt;

  auto rosterRes = db.QueryDatabase(
      fmt::format("SELECT MercID,Slot,IsSuspended FROM mercs WHERE "
                  "OwnerCharacterID={} ORDER BY MercID FOR UPDATE",
                  *target),
      false);
  if (!rosterRes.Success())
    return std::nullopt;
  const json roster = rows(rosterRes);

  auto ruleRes =
      db.QueryDatabase(std::string("SELECT rule_value FROM rule_values WHERE "
                                   "rule_name='Mercs:MaxMercSlots' FOR UPDATE"),
                       false);
  if (!ruleRes.Success())
    return std::nullopt;
  const json rules = rows(ruleRes);

  uint32_t limit = rules.empty() ? 6 : 11;
  for (const auto &row : rules) {
    const auto value = u32(row[0]);
    if (!value || *value == 0)
      return std::nullopt;
    if (*value < limit)
      limit = *value;
  }
  if (*slot >= limit)
    return std::nullopt;

  uint32_t others = 0;
  for (const auto &row : roster) {
    const auto id = u32(row[0]);
    const auto used = u32(row[1]);
    const auto suspended = u32(row[2]);
    if (!id || !used || !suspended || *suspended > 1)
      return std::nullopt;
    if (*id == mercId)
      continue;
    if (*used == *slot) // collision
      return std::nullopt;
    ++others;
  }
  // Extra guard: a cross-owner move must not exceed the roster cap.
  if ((creating || *target != owner) && others >= limit)
    return std::nullopt;

  (*preview)["targetName"] = names[0][0];
  (*preview)["target"] = std::to_string(*target);
  (*preview)["slot"] = std::to_string(*slot);
  (*preview)["snapshot"]["destinationRoster"] = roster;
  (*preview)["snapshot"]["rules"] = rules;
  return preview;
}

static std::optional<uint32_t> InsertCopy(Database &db, uint32_t owner,
                                          uint32_t id, const json &preview) {
  auto slot = preview.at("slot").get<int>();
  auto name = preview.at("name").get<std::string>();
  auto count = preview.at("buffs").get<uint32_t>();

  // Create the merc copy (omit auto-increment MercID, provide new
  // OwnerCharacterID)
  auto result = db.QueryDatabase(
      fmt::format(
          "INSERT INTO mercs (OwnerCharacterID, Slot, Name, TemplateID, "
          "SuspendedTime, IsSuspended,"
          " TimerRemaining, Gender, MercSize, StanceID, HP, Mana, Endurance, "
          "Face,"
          " LuclinHairStyle, LuclinHairColor, LuclinEyeColor, LuclinEyeColor2,"
          " LuclinBeardColor, LuclinBeard, DrakkinHeritage, DrakkinTattoo, "
          "DrakkinDetails)"
          " SELECT OwnerCharacterID, {}, '{}', TemplateID, IF(IsSuspended = 1, "
          "SuspendedTime, 0), 1,"
          "        TimerRemaining, Gender, MercSize, StanceID, HP, Mana, "
          "Endurance, Face,"
          "        LuclinHairStyle, LuclinHairColor, LuclinEyeColor, "
          "LuclinEyeColor2,"
          "        LuclinBeardColor, LuclinBeard, DrakkinHeritage, "
          "DrakkinTattoo, DrakkinDetails"
          " FROM mercs WHERE MercID={} AND OwnerCharacterID={}",
          slot, db.Escape(name), id, owner),
      false);

  if (!result.Success() || result.RowsAffected() != 1)
    return std::nullopt;

  auto newId = result.LastInsertedID();
  if (newId <= 0)
    return std::nullopt;

  // Reject if the newly inserted merc already has any buffs
  auto check = db.QueryDatabase(
      fmt::format(
          "SELECT MercBuffId FROM merc_buffs WHERE MercId={} FOR UPDATE",
          newId),
      false);

  if (!check.Success() || check.RowCount() > 0)
    return std::nullopt;

  // Copy every buff from the source merc to the new merc
  auto copy = db.QueryDatabase(
      fmt::format(
          "INSERT INTO merc_buffs (MercId, SpellId, CasterLevel, "
          "DurationFormula,"
          " TicsRemaining, InitialDuration, PoisonCounters, DiseaseCounters,"
          " CurseCounters, CorruptionCounters, HitCount, MeleeRune,"
          " MagicRune, dot_rune, caston_x, caston_y, caston_z,"
          " Persistent, ExtraDIChance, instrument_mod)"
          " SELECT {}, SpellId, CasterLevel, DurationFormula,"
          "        TicsRemaining, InitialDuration, PoisonCounters, "
          "DiseaseCounters,"
          "        CurseCounters, CorruptionCounters, HitCount, MeleeRune,"
          "        MagicRune, dot_rune, caston_x, caston_y, caston_z,"
          "        Persistent, ExtraDIChance, instrument_mod"
          " FROM merc_buffs WHERE MercId={} ORDER BY MercBuffId",
          newId, id),
      false);

  if (!copy.Success() || copy.RowsAffected() != count)
    return std::nullopt;

  return static_cast<uint32_t>(newId);
}

static std::optional<http::Response>
TemplateError(Database &db, uint32_t owner, const std::string &templateId) {
  if (templateId == "0")
    return http::Response::Error(400, "invalid",
                                 "TemplateID must be greater than 0");

  // Exact clientlevel, as in the zone loader. Race comes from the
  // template's type, not the owner.
  auto loadable = db.QueryDatabase(
      fmt::format(
          "SELECT 1 FROM character_data c "
          "INNER JOIN merc_stats m_stats ON m_stats.clientlevel = c.level "
          "INNER JOIN merc_armorinfo m_armorinfo "
          "ON m_stats.merc_npc_type_id = m_armorinfo.merc_npc_type_id "
          "AND m_armorinfo.minlevel <= m_stats.level AND "
          "m_armorinfo.maxlevel >= m_stats.level "
          "INNER JOIN merc_weaponinfo m_weaponinfo "
          "ON m_stats.merc_npc_type_id = m_weaponinfo.merc_npc_type_id "
          "AND m_weaponinfo.minlevel <= m_stats.level AND "
          "m_weaponinfo.maxlevel >= m_stats.level "
          "INNER JOIN merc_templates m_templates "
          "ON m_templates.merc_npc_type_id = m_stats.merc_npc_type_id "
          "INNER JOIN merc_types m_types "
          "ON m_templates.merc_type_id = m_types.merc_type_id "
          "INNER JOIN merc_subtypes m_subtypes "
          "ON m_templates.merc_subtype_id = m_subtypes.merc_subtype_id "
          "WHERE c.id = {} AND m_templates.merc_template_id = {} "
          "LIMIT 1 FOR UPDATE",
          owner, templateId),
      false);

  if (!loadable.Success())
    return http::Response::Error(503, "unavailable",
                                 "template validation failed");
  if (loadable.RowCount() == 0)
    return http::Response::Error(400, "invalid",
                                 "template not loadable for current owner");
  return std::nullopt;
}

static json CreationFields() {
  return {{"Name", ""},
          {"TemplateID", "0"},
          {"StanceID", "0"},
          {"MercSize", "5"},
          {"Gender", "0"},
          {"HP", "1"},
          {"Mana", "0"},
          {"Endurance", "0"},
          {"TimerRemaining", "0"},
          {"DrakkinHeritage", "0"},
          {"DrakkinTattoo", "0"},
          {"DrakkinDetails", "0"},
          {"Face", "1"},
          {"LuclinHairStyle", "1"},
          {"LuclinHairColor", "1"},
          {"LuclinEyeColor", "1"},
          {"LuclinEyeColor2", "1"},
          {"LuclinBeardColor", "1"},
          {"LuclinBeard", "1"}};
}
static json BuffDefaults() {
  return json{{"SpellId", "0"},
              {"CasterLevel", "1"},
              {"DurationFormula", "0"},
              {"TicsRemaining", "0"},
              {"InitialDuration", "0"},
              {"PoisonCounters", "0"},
              {"DiseaseCounters", "0"},
              {"CurseCounters", "0"},
              {"CorruptionCounters", "0"},
              {"HitCount", "0"},
              {"MeleeRune", "0"},
              {"MagicRune", "0"},
              {"dot_rune", "0"},
              {"caston_x", "0"},
              {"Persistent", "0"},
              {"caston_y", "0"},
              {"caston_z", "0"},
              {"ExtraDIChance", "0"},
              {"instrument_mod", "10"}};
}

static std::optional<std::string> BuffAssignments(const json &fields) {
  const json defaults = BuffDefaults();

  // Equal size plus every default key present means the key set is exact.
  if (!fields.is_object() || fields.size() != defaults.size())
    return std::nullopt;

  std::string result;

  for (const auto &entry : defaults.items()) {
    const std::string &key = entry.key();
    const auto field = fields.find(key);
    if (field == fields.end() || !field->is_string())
      return std::nullopt;

    const std::string &text = field->get_ref<const std::string &>();
    const char *last = text.data() + text.size();
    std::int64_t value = 0;
    const auto [ptr, ec] = std::from_chars(text.data(), last, value);
    if (ec != std::errc{} || ptr != last)
      return std::nullopt;

    // Rejects leading zeros and "-0".
    const std::string canonical = std::to_string(value);
    if (canonical != text)
      return std::nullopt;

    std::int64_t low = 0;
    std::int64_t high = UINT32_MAX;

    if (key == "SpellId") {
      low = 2;
      high = INT32_MAX;
    } else if (key == "CasterLevel") {
      high = 255;
    } else if (key == "Persistent") {
      high = 1;
    } else if (key == "TicsRemaining" || key == "InitialDuration" ||
               key == "caston_x" || key == "caston_y" || key == "caston_z" ||
               key == "ExtraDIChance") {
      low = INT32_MIN;
      high = INT32_MAX;
    }

    if (value < low || value > high)
      return std::nullopt;

    if (!result.empty())
      result += ", ";
    result += "`" + key + "`=" + canonical;
  }

  return result;
}
static bool BuffPreview(Database &db, uint32_t mercId, json &preview) {
  const json defaults = BuffDefaults();
  std::string fieldList;
  for (const auto &item : defaults.items()) {
    fieldList += fmt::format(", `{}`", item.key());
  }

  std::optional<uint32_t> configured;
  auto rules = db.QueryDatabase(
      std::string("SELECT `rule_value` FROM `rule_values` "
                  "WHERE `rule_name`='Spells:MaxTotalSlotsNPC' FOR UPDATE"),
      false);
  if (!rules.Success())
    return false;
  for (auto row = rules.begin(); row != rules.end(); ++row) {
    const char *v = row[0];
    if (!v || *v < '1' || *v > '9')
      return false;
    const std::string_view text(v);
    uint32_t value = 0;
    const auto [end, ec] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (ec != std::errc() || end != text.data() + text.size())
      return false;
    if (!configured || value < *configured)
      configured = value;
  }

  auto res = db.QueryDatabase(
      fmt::format("SELECT `MercBuffId`{} FROM `merc_buffs` "
                  "WHERE `MercId`={} ORDER BY `MercBuffId` FOR UPDATE",
                  fieldList, mercId),
      false);
  if (!res.Success())
    return false;

  preview["records"] = json::array();
  for (auto row = res.begin(); row != res.end(); ++row) {
    json fields = json::object();
    int col = 1;
    for (const auto &item : defaults.items()) {
      const char *v = row[col++];
      fields[item.key()] = v ? v : "";
    }
    preview["records"].push_back(
        {{"id", std::string(row[0])}, {"fields", std::move(fields)}});
  }
  preview["defaults"] = defaults;
  preview["limit"] = configured.value_or(60);
  return true;
}

static http::Response ChangeMercenary(WorkerContext &ctx, const json &input,
                                      hs::audit::Entry e) {
  const bool buffing = e.action == "mercenary.buff";
  const bool creating = e.action == "mercenary.create";
  const bool moving = e.action == "mercenary.move";
  const bool editing = e.action == "mercenary.edit";
  const bool deleting = e.action == "mercenary.delete";
  const bool status = e.action == "mercenary.status";
  auto ownerStr = StringField(input, "owner").value_or("");
  auto idStr = StringField(input, "id").value_or("");
  auto action = StringField(input, "action").value_or("");

  uint32_t owner{}, mercId{};
  if (ownerStr.empty() ||
      std::from_chars(ownerStr.data(), ownerStr.data() + ownerStr.size(), owner)
              .ec != std::errc{} ||
      owner == 0)
    return http::Response::Error(
        400, "invalid", "owner must be a positive canonical decimal uint32_t");
  {
    char buf[16];
    auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), owner);
    if (ec != std::errc{} ||
        std::string_view(buf, p) != std::string_view(ownerStr))
      return http::Response::Error(
          400, "invalid",
          "owner must be a positive canonical decimal uint32_t");
  }

  if (creating && input.contains("id"))
    return http::Response::Error(400, "invalid", "creation assigns a new ID");
  if (!creating) {
    if (idStr.empty() ||
        std::from_chars(idStr.data(), idStr.data() + idStr.size(), mercId).ec !=
            std::errc{} ||
        mercId == 0)
      return http::Response::Error(
          400, "invalid", "id must be a positive canonical decimal uint32_t");
    {
      char buf[16];
      auto [p, ec] = std::to_chars(buf, buf + sizeof(buf), mercId);
      if (ec != std::errc{} ||
          std::string_view(buf, p) != std::string_view(idStr))
        return http::Response::Error(
            400, "invalid", "id must be a positive canonical decimal uint32_t");
    }
  }
  if (action != "preview" &&
      (buffing ? action != "add" && action != "update" && action != "remove"
       : status
           ? action != "activate" && action != "suspend" && action != "deadline"
           : action != (creating   ? "create"
                        : moving   ? "move"
                        : editing  ? "edit"
                        : deleting ? "delete"
                                   : "copy")))
    return http::Response::Error(400, "invalid", "Invalid mercenary action");

  std::string reason;
  if (action != "preview") {
    auto rawReason = StringField(input, "reason").value_or("");
    while (!rawReason.empty() && rawReason.front() == ' ')
      rawReason.erase(rawReason.begin());
    while (!rawReason.empty() && rawReason.back() == ' ')
      rawReason.pop_back();
    reason = rawReason;

    if (reason.size() < 8 || reason.size() > 200)
      return http::Response::Error(
          400, "invalid", "reason must be 8..200 bytes after trimming");

    for (size_t i = 0; i < reason.size(); ++i) {
      const auto c = static_cast<unsigned char>(reason[i]);
      const auto n =
          i + 1 < reason.size() ? static_cast<unsigned char>(reason[i + 1]) : 0;
      if (c < 0x20 || c == 0x7F || (c == 0xC2 && n >= 0x80 && n <= 0x9F))
        return http::Response::Error(
            400, "invalid", "reason contains forbidden control characters");
    }
  }

  Database &db = ctx.db;
  MaintenanceGuard guard{db};

  if (!ctx.store)
    return http::Response::Error(503, "unavailable", "store unavailable");
  if (!guard.Acquire())
    return http::Response::Error(409, "busy", "server busy");
  if (!db.TransactionBeginStrict().Success())
    return http::Response::Error(503, "unavailable",
                                 "transaction begin failed");

  struct Rollback {
    Database &db;
    bool open = true;
    ~Rollback() {
      if (open)
        db.TransactionRollbackStrict();
    }
  } rollback{db};

  for (auto *table : {"mercs", "merc_buffs", "character_data"}) {
    if (!Transactional(db, table))
      return http::Response::Error(503, "unavailable",
                                   "table not transactional");
  }

  auto preview =
      creating ? DestinationPreview(
                     db, owner, 0,
                     json{{"target", ownerStr},
                          {"slot", StringField(input, "slot").value_or("")}},
                     true)
      : moving
          ? DestinationPreview(db, owner, mercId, input, false)
          : Preview(db, owner, mercId, deleting || buffing, status, editing);

  if (db.TransactionStrictFailed())
    return http::Response::Error(503, "unavailable",
                                 "Cannot read mercenary records.");
  if (!preview.has_value())
    return http::Response::Error(409, "conflict",
                                 "mercenary not found or preview failed");

  if (buffing && !BuffPreview(db, mercId, *preview))
    return http::Response::Error(503, "unavailable", "cannot load saved buffs");
  std::optional<std::string> insertFields;
  json creation;
  if (creating) {
    if (!input.contains("fields") || !input.at("fields").is_object() ||
        !input.at("fields").contains("Name") ||
        !input.at("fields").contains("TemplateID"))
      return http::Response::Error(400, "invalid",
                                   "Name and TemplateID required");

    creation = CreationFields();
    json blanks = creation;
    for (auto &value : blanks)
      value = "";

    for (const auto &item : input.at("fields").items()) {
      if (!creation.contains(item.key()))
        return http::Response::Error(400, "invalid", "unknown field");
      creation[item.key()] = item.value();
    }

    insertFields = EditAssignments(db, creation, blanks);
    if (!insertFields)
      return http::Response::Error(400, "invalid", "invalid fields");

    if (auto error = TemplateError(
            db, owner,
            creation.at("TemplateID").get_ref<const std::string &>()))
      return *error;
  }
  if (creating)
    (*preview)["fields"] = creation;
  if (action == "preview")
    return Ok(*preview);

  if (!input.contains("before") || input.at("before") != *preview)
    return http::Response::Error(409, "conflict", "state has changed");

  json result;
  e.message = reason;
  if (buffing) {
    const auto &records = preview->at("records");
    json old = nullptr;
    std::string buffId;

    if (action == "add") {
      if (input.contains("buffId")) {
        return http::Response::Error(400, "invalid",
                                     "buffId is not allowed for add");
      }
      if (records.size() >= preview->at("limit").get<uint32_t>()) {
        return http::Response::Error(409, "conflict",
                                     "Buff slot limit reached");
      }
    } else {
      if (!input.contains("buffId") || !input.at("buffId").is_string()) {
        return http::Response::Error(400, "invalid",
                                     "Missing or invalid buffId");
      }
      buffId = input.at("buffId").get<std::string>();
      for (const auto &record : records) {
        if (record.at("id").get<std::string>() == buffId) {
          old = record;
          break;
        }
      }
      if (old.is_null()) {
        return http::Response::Error(409, "conflict", "Buff not found");
      }
      // buffId exactly matches an ID read from the database.
    }

    std::string sql;
    if (action == "remove") {
      if (!input.contains("confirmation") ||
          !input.at("confirmation").is_string() ||
          input.at("confirmation") != old.at("fields").at("SpellId")) {
        return http::Response::Error(400, "invalid",
                                     "Confirmation does not match SpellId");
      }
      sql = fmt::format(
          "DELETE FROM `merc_buffs` WHERE `MercBuffId`={} AND `MercId`={}",
          buffId, mercId);
    } else {
      if (!input.contains("fields")) {
        return http::Response::Error(400, "invalid", "Missing fields");
      }
      auto assignments = BuffAssignments(input.at("fields"));
      if (!assignments) {
        return http::Response::Error(400, "invalid", "Invalid buff fields");
      }

      const auto &spell = input.at("fields").at("SpellId");
      const auto &spellId = spell.get_ref<const std::string &>();
      auto spellRes = db.QueryDatabase(
          fmt::format(
              "SELECT `id` FROM `spells_new` "
              "WHERE `id`={} AND LENGTH(`player_1`)>0 LIMIT 1 FOR UPDATE",
              spellId),
          false);
      if (!spellRes.Success()) {
        return http::Response::Error(503, "unavailable",
                                     "Could not validate spell");
      }
      if (spellRes.RowCount() != 1) {
        return http::Response::Error(400, "invalid",
                                     "Spell not found or unavailable");
      }

      if (action == "add") {
        sql = fmt::format("INSERT INTO `merc_buffs` SET `MercId`={}, {}",
                          mercId, *assignments);
      } else {
        if (input.at("fields") == old.at("fields")) {
          return http::Response::Error(409, "conflict", "Buff is unchanged");
        }
        sql = fmt::format(
            "UPDATE `merc_buffs` SET {} WHERE `MercBuffId`={} AND `MercId`={}",
            *assignments, buffId, mercId);
      }
    }

    auto mutation = db.QueryDatabase(sql, false);
    if (!mutation.Success()) {
      return http::Response::Error(503, "unavailable", "Could not change buff");
    }
    if (mutation.RowsAffected() != 1) {
      return http::Response::Error(409, "conflict", "Buff was not changed");
    }
    if (action == "add") {
      if (mutation.LastInsertedID() == 0) {
        return http::Response::Error(503, "unavailable",
                                     "Missing inserted buff ID");
      }
      buffId = std::to_string(mutation.LastInsertedID());
    }

    e.target_key = std::to_string(mercId);
    e.action = "mercenary.buff." + action;
    e.before = old.dump();

    result = {{"id", std::to_string(mercId)},
              {"buffId", buffId},
              {"fields", nullptr}};
    if (action != "remove")
      result["fields"] = input.at("fields");
  } else if (creating) {
    const auto &slot = preview->at("slot");
    const auto &slotText = slot.get_ref<const std::string &>();
    auto inserted = db.QueryDatabase(
        fmt::format("INSERT INTO mercs SET OwnerCharacterID={},Slot={},"
                    "IsSuspended=1,SuspendedTime=0,{}",
                    owner, slotText, *insertFields),
        false);
    if (!inserted.Success() || inserted.RowsAffected() != 1)
      return http::Response::Error(503, "unavailable", "insert failed");

    const auto rawId = static_cast<uint64_t>(inserted.LastInsertedID());
    if (rawId == 0 || rawId > UINT32_MAX)
      return http::Response::Error(503, "unavailable", "invalid id");
    const auto newId = static_cast<uint32_t>(rawId);

    auto check = db.QueryDatabase(
        fmt::format(
            "SELECT MercBuffId FROM merc_buffs WHERE MercId={} FOR UPDATE",
            newId),
        false);

    if (!check.Success() || check.RowCount())
      return http::Response::Error(409, "conflict",
                                   "new ID already has saved buffs");
    const auto saved = SavedFields(db, owner, newId);
    if (!saved)
      return http::Response::Error(503, "unavailable", "readback failed");

    e.target_key = std::to_string(newId);
    e.before = json{{"owner", ownerStr}, {"slot", slotText}}.dump();
    result = json{{"id", std::to_string(newId)},
                  {"owner", ownerStr},
                  {"slot", slotText},
                  {"suspended", true},
                  {"fields", *saved}};

  } else if (moving) {
    // target and slot are canonical strings produced by MovePreview.
    const auto &target = preview->at("target").get_ref<const std::string &>();
    const auto &slot = preview->at("slot").get_ref<const std::string &>();
    const std::string key = std::to_string(mercId);

    json before;
    for (const auto &row : preview->at("snapshot").at("roster")) {
      if (row[0] == key)
        before = {
            {"owner", std::to_string(owner)}, {"id", key}, {"slot", row[1]}};
    }

    auto update = db.QueryDatabase(
        fmt::format("UPDATE mercs SET OwnerCharacterID={}, Slot={} "
                    "WHERE OwnerCharacterID={} AND MercID={} AND IsSuspended=1",
                    target, slot, owner, mercId),
        false);
    if (!update.Success() || update.RowsAffected() != 1)
      return http::Response::Error(503, "unavailable", "move failed");

    e.target_key = key;
    e.before = before.dump();
    result = json{{"id", key}, {"owner", target}, {"slot", slot}};
  } else if (editing) {
    if (!input.contains("changes"))
      return http::Response::Error(400, "invalid", "missing changes");

    auto assignments =
        EditAssignments(db, input.at("changes"), preview->at("fields"));
    if (!assignments)
      return http::Response::Error(400, "invalid", "invalid field assignments");

    const auto &changes = input.at("changes");
    if (changes.contains("TemplateID")) {
      const auto &templateId =
          changes.at("TemplateID").get_ref<const std::string &>();
      if (auto error = TemplateError(db, owner, templateId))
        return *error;
    }
    auto update = db.QueryDatabase(
        fmt::format(
            "UPDATE mercs SET {} WHERE OwnerCharacterID={} AND MercID={}",
            *assignments, owner, mercId),
        false);
    if (!update.Success() || update.RowsAffected() != 1)
      return http::Response::Error(503, "unavailable", "update failed");

    auto saved = SavedFields(db, owner, mercId);
    if (!saved)
      return http::Response::Error(503, "unavailable",
                                   "post-update read failed");

    e.target_key = std::to_string(mercId);
    e.before = preview->at("fields").dump();
    result = json{{"id", std::to_string(mercId)},
                  {"owner", std::to_string(owner)},
                  {"fields", *saved}};
  } else if (status) {
    const auto &snapshot = preview->at("snapshot");
    const std::string id = std::to_string(mercId);
    std::string previous, name;
    std::optional<bool> suspended;
    int activeCount = 0, slot = -1;

    for (const auto &row : snapshot.at("roster")) {
      const auto rowId = row.at(0).get<std::string>();
      const auto flag = row.at(3).get<std::string>();
      if (flag != "0" && flag != "1")
        return http::Response::Error(409, "conflict",
                                     "invalid suspension flag");
      if (flag == "0") {
        ++activeCount;
        previous = rowId;
      }
      if (rowId == id) {
        slot = std::stoi(row.at(1).get<std::string>());
        name = row.at(2).get<std::string>();
        suspended = flag == "1";
      }
    }

    if (!suspended || name.empty())
      return http::Response::Error(409, "conflict",
                                   "target mercenary missing or empty");
    if (activeCount > 1)
      return http::Response::Error(409, "conflict",
                                   "multiple active mercenaries");

    const auto confirmation = StringField(input, "confirmation").value_or("");
    if (confirmation.empty() ||
        confirmation != preview->at("sourceName").get<std::string>())
      return http::Response::Error(409, "conflict", "confirmation mismatch");

    if (action == "deadline") {

      if (!*suspended)
        return http::Response::Error(409, "conflict",
                                     "target is not suspended");

      const auto deadline = StringField(input, "deadline").value_or("");
      std::uint32_t seconds = 0;
      const char *const end = deadline.data() + deadline.size();
      const auto [ptr, ec] = std::from_chars(deadline.data(), end, seconds);
      if (ec != std::errc{} || ptr != end ||
          (deadline.size() > 1 && deadline.front() == '0'))
        return http::Response::Error(400, "bad_request", "invalid deadline");

      const auto oldDeadline = preview->at("deadline").get<std::string>();
      if (deadline == oldDeadline)
        return http::Response::Error(409, "conflict", "deadline unchanged");

      auto res = db.QueryDatabase(
          fmt::format(
              "UPDATE mercs SET SuspendedTime={} "
              "WHERE OwnerCharacterID={} AND MercID={} AND IsSuspended=1",
              seconds, owner, mercId),
          false);
      if (!res.Success())
        return http::Response::Error(503, "service_unavailable",
                                     "database error");
      if (res.RowsAffected() != 1)
        return http::Response::Error(409, "conflict", "target state changed");

      e.action = "mercenary.deadline";
      e.target_key = id;
      e.before = json{{"owner", std::to_string(owner)},
                      {"id", id},
                      {"deadline", oldDeadline}}
                     .dump();
      result = json{
          {"owner", std::to_string(owner)}, {"id", id}, {"deadline", deadline}};
    } else {
      const bool activate = *suspended;
      if (activate != (action == "activate"))
        return http::Response::Error(409, "conflict",
                                     "Mercenary status changed.");
      if (activate && slot >= snapshot.at("limit").get<int>())
        return http::Response::Error(409, "conflict",
                                     "mercenary slot exceeds roster limit");

      // For suspend, the sole active row is the selected target.
      if (!previous.empty()) {
        auto res = db.QueryDatabase(
            fmt::format("UPDATE mercs SET IsSuspended=1,SuspendedTime=0 "
                        "WHERE OwnerCharacterID={} AND IsSuspended=0",
                        owner),
            false);
        if (!res.Success() || res.RowsAffected() != 1)
          return http::Response::Error(409, "conflict",
                                       "failed to suspend active mercenary");
      }

      if (activate) {
        auto res = db.QueryDatabase(
            fmt::format(
                "UPDATE mercs SET IsSuspended=0,SuspendedTime=0 "
                "WHERE OwnerCharacterID={} AND MercID={} AND IsSuspended=1 "
                "AND SuspendedTime<=UNIX_TIMESTAMP()",
                owner, mercId),
            false);
        if (!res.Success() || res.RowsAffected() != 1)
          return http::Response::Error(
              409, "conflict", "target state changed or suspension remaining");
      }

      e.action = activate ? "mercenary.activate" : "mercenary.suspend";
      e.target_key = id;
      e.before = json{
          {"owner", std::to_string(owner)},
          {"old_active_id",
           previous}}.dump();
      result = json{{"id", id},
                    {"owner", std::to_string(owner)},
                    {"active", activate},
                    {"previous", previous}};
    }
  } else if (deleting) {
    const auto sourceName = preview->at("sourceName").get<std::string>();
    if (sourceName.empty() ||
        StringField(input, "confirmation").value_or("") != sourceName)
      return http::Response::Error(409, "conflict",
                                   "Type the exact mercenary name.");

    const auto buffs = preview->at("buffs").get<uint32_t>();

    {
      auto deletion = db.QueryDatabase(
          fmt::format("DELETE FROM merc_buffs WHERE MercId={}", mercId), false);
      if (!deletion.Success() || deletion.RowsAffected() != buffs)
        return http::Response::Error(503, "unavailable",
                                     "Failed to delete mercenary buffs.");
    }

    {
      auto deletion = db.QueryDatabase(
          fmt::format(
              "DELETE FROM mercs WHERE MercID={} AND OwnerCharacterID={}",
              mercId, owner),
          false);
      if (!deletion.Success() || deletion.RowsAffected() != 1)
        return http::Response::Error(503, "unavailable",
                                     "Failed to delete mercenary.");
    }

    result = {
        {"id", std::to_string(mercId)}, {"deleted", true}, {"buffs", buffs}};

    e.action = "mercenary.delete";
    e.target_key = std::to_string(mercId);
    e.before = json{
        {"owner_id", owner},
        {"merc_id", mercId},
        {"name", sourceName},
        {"buff_count",
         buffs}}.dump();
  } else {
    auto created = InsertCopy(db, owner, mercId, *preview);
    if (!created.has_value())
      return http::Response::Error(503, "unavailable", "copy insert failed");

    result["id"] = std::to_string(*created);
    result["slot"] = preview->at("slot");
    result["name"] = preview->at("name");
    result["buffs"] = preview->at("buffs");

    e.target_key = std::to_string(*created);
    {
      json before;
      before["owner"] = ownerStr;
      before["id"] = idStr;
      e.before = before.dump();
    }
  }
  e.after = result.dump();

  if (!ctx.store->WriteAudit(e))
    return http::Response::Error(503, "unavailable", "audit write failed");
  if (!guard.Drained(true))
    return http::Response::Error(503, "unavailable", "guard drain failed");

  if (!db.TransactionCommitStrict().Success())
    return http::Response::Error(
        503, "unavailable",
        "Commit uncertain. Check the roster before retrying.");
  rollback.open = false;

  return Ok(result);
}

static http::Response MercenaryHistory(WorkerContext &ctx,
                                       const std::string &id,
                                       const std::string &before) {
  const auto canonical = [](const std::string &text, auto &value) {
    const char *end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    return ec == std::errc{} && ptr == end && value != 0 && text.front() != '0';
  };

  std::uint32_t mercenaryId{};
  if (!canonical(id, mercenaryId))
    return http::Response::Error(400, "invalid", "Invalid mercenary ID");

  std::string cursor;
  if (!before.empty()) {
    std::uint64_t beforeId{};
    if (!canonical(before, beforeId))
      return http::Response::Error(400, "invalid", "Invalid history cursor");
    cursor = fmt::format(" WHERE id<{}", beforeId);
  }

  auto result = ctx.db.QueryDatabase(
      fmt::format(
          "SELECT "
          "id,`at`,admin_name,action,result,message,target_key,`before`,`after`"
          ",total"
          " FROM ("
          "SELECT "
          "id,`at`,admin_name,action,result,message,target_key,`before`,`after`"
          ","
          "COUNT(*) OVER() AS total"
          " FROM hs_audit_log"
          " WHERE target_type='mercs' AND action LIKE 'mercenary.%' AND ("
          "BINARY target_key='{0}'"
          " OR (action='mercenary.copy' AND BINARY JSON_UNQUOTE(JSON_EXTRACT("
          "IF(JSON_VALID(`before`),`before`,'{{}}'),'$.id'))='{0}')"
          " OR (action='mercenary.activate' AND BINARY "
          "JSON_UNQUOTE(JSON_EXTRACT("
          "IF(JSON_VALID(`before`),`before`,'{{}}'),'$.old_active_id'))='{0}')"
          ")"
          ") AS history{1}"
          " ORDER BY id DESC LIMIT 26",
          mercenaryId, cursor),
      false);

  if (!result.Success())
    return http::Response::Error(503, "unavailable",
                                 "Mercenary history is unavailable");

  json rows = json::array();
  std::string total = "0";
  std::string last;

  for (auto r = result.begin(); r != result.end() && rows.size() < 25; ++r) {
    const auto field = [&r](int index) -> std::string {
      const char *value = r[index];
      return value ? value : "";
    };

    if (rows.empty())
      total = field(9);
    last = field(0);

    rows.push_back({{"id", last},
                    {"at", field(1)},
                    {"actor", field(2)},
                    {"action", field(3)},
                    {"result", field(4)},
                    {"reason", field(5)},
                    {"target", field(6)},
                    {"before", field(7)},
                    {"after", field(8)}});
  }

  return Ok({{"rows", rows},
             {"total", total},
             {"next", result.RowCount() > 25 ? last : std::string{}}});
}

static http::Response MercenaryReference(WorkerContext &ctx, std::string kind,
                                         std::string q) {
  if (kind != "owner" && kind != "spell")
    return http::Response::Error(400, "bad_request",
                                 "kind must be owner or spell");

  const char *whitespace = " \t\n\r\f\v";
  const auto first = q.find_first_not_of(whitespace);
  if (first == std::string::npos)
    return Ok(json{{"rows", json::array()}});
  q = q.substr(first, q.find_last_not_of(whitespace) - first + 1);

  if (q.size() > 100)
    return http::Response::Error(400, "bad_request", "query exceeds 100 bytes");

  for (unsigned char c : q) {
    if (c < 0x20 || c == 0x7F)
      return http::Response::Error(400, "bad_request",
                                   "invalid characters in query");
  }

  uint32_t id{};
  const auto [ptr, ec] = std::from_chars(q.data(), q.data() + q.size(), id);
  const bool is_id = ec == std::errc{} && ptr == q.data() + q.size();
  const std::string id_filter =
      is_id ? fmt::format(" OR id = {}", id) : std::string{};
  const std::string escaped = ctx.db.Escape(q);
  const bool owner = kind == "owner";

  std::string sql;
  if (owner) {
    sql = fmt::format(
        "SELECT id, name, account_id, level, class, race, gender, "
        "(SELECT COUNT(*) FROM mercs WHERE mercs.OwnerCharacterID = "
        "character_data.id) AS merc_count "
        "FROM character_data "
        "WHERE deleted_at IS NULL AND (LOCATE(LOWER('{}'), LOWER(name)) > 0{}) "
        "ORDER BY name ASC, id ASC LIMIT 20",
        escaped, id_filter);
  } else {
    sql = fmt::format("SELECT id, name, new_icon AS icon, buffdurationformula "
                      "AS duration_formula, "
                      "buffduration AS duration, goodEffect AS good_effect, "
                      "resisttype AS resist_type, "
                      "targettype AS target_type "
                      "FROM spells_new "
                      "WHERE LOCATE(LOWER('{}'), LOWER(name)) > 0{} "
                      "ORDER BY name ASC, id ASC LIMIT 20",
                      escaped, id_filter);
  }

  auto res = ctx.db.QueryDatabase(sql, false);
  if (!res.Success())
    return http::Response::Error(503, "unavailable", "database query failed");

  // Order must match the SELECT lists above.
  static constexpr const char *owner_keys[] = {
      "id",    "name", "account_id", "level",
      "class", "race", "gender",     "merc_count"};
  static constexpr const char *spell_keys[] = {
      "id",       "name",        "icon",        "duration_formula",
      "duration", "good_effect", "resist_type", "target_type"};
  const auto &keys = owner ? owner_keys : spell_keys;

  json rows = json::array();
  for (auto r = res.begin(); r != res.end(); ++r) {
    json row = json::object();
    for (int i = 0; i < 8; ++i) {
      const char *value = r[i];
      row[keys[i]] = value ? value : "";
    }
    rows.push_back(std::move(row));
  }

  return Ok(json{{"rows", std::move(rows)}});
}

void RegisterMercenary(http::Router &router, Services &s) {
  router.AddSession(
      "GET", "mercenary-reference",
      auth::kPlayersRead | auth::kLogsRead | auth::kPlayersManage,
      [&s](http::Request &req, http::Reply reply) {
        s.workers.Then<http::Response>(
            s.loop,
            [kind = req.QueryParam("kind").value_or(""),
             q = req.QueryParam("q").value_or("")](WorkerContext &ctx) {
              return MercenaryReference(ctx, kind, q);
            },
            reply);
      });
  router.AddSession("GET", "mercenary-history",
                    auth::kPlayersRead | auth::kLogsRead | auth::kAuditRead,
                    [&s](http::Request &req, http::Reply reply) {
                      s.workers.Then<http::Response>(
                          s.loop,
                          [id = req.QueryParam("id").value_or(""),
                           before = req.QueryParam("before").value_or("")](
                              WorkerContext &ctx) {
                            return MercenaryHistory(ctx, id, before);
                          },
                          reply);
                    });
  for (std::string operation :
       {"copy", "delete", "status", "edit", "move", "create", "buff"})
    router.AddSession(
        "POST", "mercenary-" + operation,
        auth::kPlayersRead | auth::kLogsRead | auth::kPlayersManage,
        [&s, operation](http::Request &req, http::Reply reply) {
          auto body = BodyObject(req, reply);
          if (!body)
            return;

          if (!s.offline_maintenance) {
            reply(http::Response::Error(409, "maintenance",
                                        "This operation requires standalone "
                                        "hs-control --offline-maintenance."));
            return;
          }

          hs::audit::Entry e;
          e.source = req.caller->AuditSource();
          e.admin_id = req.caller->admin_id;
          e.admin_name = req.caller->name;
          e.role = auth::RoleName(req.caller->role);
          e.request_id = req.request_id;
          e.action = "mercenary." + operation;
          e.target_type = "mercs";

          s.workers.Then<http::Response>(
              s.loop,
              [input = *body, e](WorkerContext &ctx) {
                return ChangeMercenary(ctx, input, e);
              },
              reply);
        });
}

} // namespace hs::control::api
