#include "Data/GameData.h"
#include "Core/Logger.h"
#include "Data/SqliteDatabase.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <numeric>
#include <string_view>

using nlohmann::json;

namespace
{
// ExtID -> satır tablosu bellekte doğrudan tutulduğu için üst sınırlar (bugün en büyük ExtID 2810, ExtIndex 44)
constexpr uint32_t kMaxExtId = 65535;
constexpr int kMaxExtIndex = 4095;

json EmptyCharacterCreation()
{
    return {
        {"format", "native-character-creation-v1"},
        {"attributeOrder", json::array()},
        {"slotCount", 4},
        {"nameMaxBytes", 20},
        {"choices", json::array()},
        {"createErrorTextIds", json::object()},
    };
}

GameData& Instance()
{
    static GameData data = [] {
        GameData empty;
        empty.characterCreation = EmptyCharacterCreation();
        return empty;
    }();
    return data;
}

GameData& Instance1298()
{
    static GameData data = [] {
        GameData empty;
        empty.characterCreation = EmptyCharacterCreation();
        return empty;
    }();
    return data;
}

json ReadJsonFile(const std::filesystem::path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in)
        throw std::runtime_error("Dosya acilamadi: " + file.string());
    return json::parse(in);
}

bool ParseU32(const std::string& s, uint32_t& out)
{
    unsigned long long v = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (ec != std::errc() || end != s.data() + s.size() || v > UINT32_MAX)
        return false;
    out = static_cast<uint32_t>(v);
    return true;
}

std::map<int, std::string> ReadNames(SqliteDatabase& db, const char* sql)
{
    std::map<int, std::string> names;
    auto stmt = db.Prepare(sql);
    while (stmt.Step())
        names[static_cast<int>(stmt.GetInt(0))] = stmt.GetText(1);
    return names;
}

// Item_Ext_<ExtIndex>_us tabloları: {ExtIndex, tablo adı}
std::vector<std::pair<int, std::string>> ItemExtensionTables(SqliteDatabase& db)
{
    constexpr std::string_view prefix = "Item_Ext_", suffix = "_us";
    std::vector<std::pair<int, std::string>> tables;
    auto stmt = db.Prepare("SELECT name FROM sqlite_master WHERE type = 'table' AND name GLOB 'Item_Ext_[0-9]*_us';");
    while (stmt.Step())
    {
        const std::string name = stmt.GetText(0);
        const char* first = name.data() + prefix.size();
        const char* last = name.data() + name.size() - suffix.size();
        int index = 0;
        const auto [end, ec] = std::from_chars(first, last, index);
        if (ec == std::errc() && end == last && index <= kMaxExtIndex)
            tables.emplace_back(index, name);
    }
    if (tables.empty())
        throw std::runtime_error("Item_Ext_<n>_us tabloları bulunamadı");
    return tables;
}

ItemExtGroup ReadItemExtGroup(SqliteDatabase& db, const std::string& table)
{
    ItemExtGroup group;
    // Kolonlar: SQLite/DataPak_Eslestirme.md (dwBaseID sahip temel eşya, ext_upgrade_raw % 100 artı seviyesi)
    auto stmt = db.Prepare(std::format(
        "SELECT dwID, dwBaseID, siPriceMultiply, siMaxDurability, byMagicOrRare, ext_upgrade_raw, szHeader FROM \"{}\" ORDER BY dwID;", table));
    while (stmt.Step())
    {
        ItemExtRow row;
        row.key = static_cast<uint32_t>(stmt.GetInt(0));
        row.owner = static_cast<uint32_t>(stmt.GetInt(1));
        row.multiplier = static_cast<int32_t>(stmt.GetInt(2));
        row.durability = static_cast<int32_t>(stmt.GetInt(3));
        row.rarity = static_cast<int>(stmt.GetInt(4));
        row.upgrade = static_cast<int>(static_cast<uint32_t>(stmt.GetInt(5)) % 100);
        row.name = stmt.GetText(6);
        if (row.key > kMaxExtId)
            throw std::runtime_error(std::format("{}: ExtID {} çok büyük (en fazla {})", table, row.key, kMaxExtId));
        group.rows.push_back(std::move(row));
    }
    if (group.rows.size() >= UINT16_MAX)
        throw std::runtime_error(table + ": satır sayısı çok büyük");

    group.slotById.assign(group.rows.empty() ? 0 : group.rows.back().key + 1, 0);
    for (size_t i = 0; i < group.rows.size(); ++i)
        group.slotById[group.rows[i].key] = static_cast<uint16_t>(i + 1);
    return group;
}

json ReadCharacterCreation(SqliteDatabase& db)
{
    json result = EmptyCharacterCreation();

    auto settings = db.Prepare("SELECT SettingKey, SettingValue FROM CharacterCreationSetting;");
    while (settings.Step())
    {
        const std::string key = settings.GetText(0);
        const std::string value = settings.GetText(1);
        if (key == "attributeOrder")
            result[key] = json::parse(value);
        else if (key == "slotCount" || key == "nameMaxBytes")
            result[key] = std::stoi(value);
        else if (key == "format")
            result[key] = value;
    }
    if (result["format"] != "native-character-creation-v1")
        throw std::runtime_error("CharacterCreationSetting.format desteklenmiyor: " + result["format"].dump());

    auto choices = db.Prepare(
        "SELECT ChoiceKey, Nation, Race, RaceName, ClassID, ClassName, MinStr, MinHp, MinDex, MinInt, MinMp, BonusPoints,"
        " FaceMin, FaceMax, FaceDefault, HairStyleMin, HairStyleMax, HairStyleDefault,"
        " HairColorMin, HairColorMax, HairColorDefault, DefaultHair FROM CharacterCreation ORDER BY ChoiceKey;");
    while (choices.Step())
    {
        const auto range = [&](int first) {
            return json{{"min", choices.GetInt(first)}, {"max", choices.GetInt(first + 1)}, {"default", choices.GetInt(first + 2)}};
        };
        result["choices"].push_back({
            {"key", choices.GetInt(0)},
            {"nation", choices.GetInt(1)},
            {"race", choices.GetInt(2)},
            {"raceName", choices.GetText(3)},
            {"classId", choices.GetInt(4)},
            {"className", choices.GetText(5)},
            {"minimumAttributes", {choices.GetInt(6), choices.GetInt(7), choices.GetInt(8), choices.GetInt(9), choices.GetInt(10)}},
            {"bonusPoints", choices.GetInt(11)},
            {"face", range(12)},
            {"hairStyle", range(15)},
            {"hairColor", range(18)},
            {"defaultHair", choices.GetInt(21)},
        });
    }

    auto errors = db.Prepare("SELECT ErrorCode, TextID FROM CharacterCreationErrorText;");
    while (errors.Step())
        result["createErrorTextIds"][std::to_string(errors.GetInt(0))] = errors.GetInt(1);
    return result;
}
} // namespace

void GameData::Load(const std::string& path)
{
    SqliteDatabase db;
    db.Open(path, true);
    auto lock = db.Lock();

    GameData data;
    data.path = path;

    // Kolonlar: SQLite/DataPak_Eslestirme.md; sarf malzemesi sınıfı ItemConsumable'dan (yoksa 0)
    auto basics = db.Prepare(
        "SELECT o.dwID, o.byExtIndex, o.iPrice, o.byContable, o.siMaxDurability, o.byKind, o.bySellingGroup,"
        " COALESCE(c.Consumable, 0), o.szName, o.siAttackInterval, o.siAttackRange, o.byNeedRace"
        " FROM Item_Org_us o LEFT JOIN ItemConsumable c ON c.ItemID = o.dwID ORDER BY o.dwID;");
    while (basics.Step())
    {
        ItemBasicRow row;
        row.id = static_cast<uint32_t>(basics.GetInt(0));
        row.extIndex = static_cast<int>(basics.GetInt(1));
        row.price = static_cast<int32_t>(basics.GetInt(2));
        row.countable = static_cast<int>(basics.GetInt(3));
        row.maxDurability = static_cast<int32_t>(basics.GetInt(4));
        row.kind = static_cast<int>(basics.GetInt(5));
        row.saleType = static_cast<int>(basics.GetInt(6));
        row.consumable = static_cast<int>(basics.GetInt(7));
        row.name = basics.GetText(8);
        row.attackInterval = static_cast<int>(basics.GetInt(9));
        row.attackRange = static_cast<int>(basics.GetInt(10));
        row.needRace = static_cast<int>(basics.GetInt(11));
        data.itemBasics.push_back(std::move(row));
    }

    for (const auto& [index, table] : ItemExtensionTables(db))
    {
        if (data.itemExtGroups.size() <= static_cast<size_t>(index))
            data.itemExtGroups.resize(static_cast<size_t>(index) + 1);
        data.itemExtGroups[index] = ReadItemExtGroup(db, table);
    }

    data.characterCreation = ReadCharacterCreation(db);
    data.nations = ReadNames(db, "SELECT NationID, NationName FROM Nation;");
    data.classBases = ReadNames(db, "SELECT BaseID, ClassName FROM ClassBase;");
    data.equipmentSlots = ReadNames(db, "SELECT SlotID, SlotName FROM EquipmentSlot;");
    auto texts = db.Prepare("SELECT dwID, szText FROM Texts_us;");
    while (texts.Step())
        data.texts[static_cast<uint32_t>(texts.GetInt(0))] = texts.GetText(1);
    auto readActorNames = [&](const char* sql, std::unordered_map<uint32_t, std::string>& out) {
        auto stmt = db.Prepare(sql);
        while (stmt.Step())
            out[static_cast<uint32_t>(stmt.GetInt(0))] = stmt.GetText(1);
    };
    readActorNames("SELECT dwID, szName FROM mob_us;", data.mobNames);
    readActorNames("SELECT dwID, szName FROM NPC_us;", data.npcNames);
    data.zoneNames = ReadNames(db, "SELECT ZoneID, ZoneName FROM ZoneInfo;");
    {
        std::string columns = "shop_group";
        for (int n = 1; n <= 24; ++n)
            columns += std::format(", item_{:02}", n);
        auto shops = db.Prepare("SELECT " + columns + " FROM itemsell_table ORDER BY rowId;");
        while (shops.Step())
        {
            std::array<uint32_t, 24> page{};
            for (int n = 0; n < 24; ++n)
                page[n] = static_cast<uint32_t>(shops.GetInt(n + 1));
            data.shops[static_cast<uint32_t>(shops.GetInt(0))].push_back(page);
        }
    }
    if (db.TableExists("NpcPosition"))
    {
        const bool gateColumns = db.ColumnExists("NpcPosition", "EventId");
        auto npcs = db.Prepare(std::string("SELECT Id, NpcName, NpcZone, XPosition, YPosition, ZPosition, SSID, NpcType, NpcTag")
            + (gateColumns ? ", EventId, ObjectId, Nation" : ", 0, 0, 0") + " FROM NpcPosition ORDER BY Id;");
        while (npcs.Step())
        {
            NpcPositionRow row;
            row.id = static_cast<uint32_t>(npcs.GetInt(0));
            row.name = npcs.GetText(1);
            row.zone = static_cast<int>(npcs.GetInt(2));
            row.x = static_cast<float>(npcs.GetDouble(3));
            row.y = static_cast<float>(npcs.GetDouble(4));
            row.z = static_cast<float>(npcs.GetDouble(5));
            row.ssid = static_cast<uint32_t>(npcs.GetInt(6));
            row.type = static_cast<int>(npcs.GetInt(7));
            row.tag = npcs.GetText(8);
            row.eventId = static_cast<uint32_t>(npcs.GetInt(9));
            row.objectId = static_cast<uint32_t>(npcs.GetInt(10));
            row.nation = static_cast<int>(npcs.GetInt(11));
            data.npcPositions.push_back(std::move(row));
        }
    }
    if (db.TableExists("NpcPositionType"))
        data.npcTypes = ReadNames(db, "SELECT TypeId, TypeName FROM NpcPositionType;");
    if (db.TableExists("WarpInfo"))
    {
        auto warps = db.Prepare("SELECT WarpId, WarpName FROM WarpInfo;");
        while (warps.Step())
            data.warpNames[static_cast<uint32_t>(warps.GetInt(0))] = warps.GetText(1);
    }
    if (db.TableExists("Quest_Helper"))
    {
        auto helpers = db.Prepare(
            "SELECT id, stored_parameter_012, stored_parameter_013, stored_parameter_007, stored_parameter_008, stored_parameter_011,"
            " stored_parameter_002, stored_parameter_003, stored_parameter_004, stored_parameter_005, zero_parameter_006,"
            " stored_parameter_009, stored_parameter_014, stored_parameter_016, stored_parameter_017, stored_parameter_019,"
            " COALESCE(resource_path_018, '')"
            " FROM Quest_Helper ORDER BY id;");
        while (helpers.Step())
        {
            QuestHelperRow row;
            row.id = static_cast<uint32_t>(helpers.GetInt(0));
            row.questId = static_cast<uint16_t>(helpers.GetInt(1));
            row.status = static_cast<uint8_t>(helpers.GetInt(2));
            row.classKey = static_cast<int>(helpers.GetInt(3));
            row.nation = static_cast<int>(helpers.GetInt(4));
            row.npcId = static_cast<int32_t>(helpers.GetInt(5));
            row.nativeType = static_cast<int>(helpers.GetInt(6));
            row.requiredLevel = static_cast<int>(helpers.GetInt(7));
            row.requiredExperience = helpers.GetInt(8);
            row.prerequisiteQuest = static_cast<uint32_t>(helpers.GetInt(9));
            row.exclusionGroup = static_cast<uint32_t>(helpers.GetInt(10));
            row.prerequisiteMode = static_cast<int>(helpers.GetInt(11));
            row.parameter014 = static_cast<int>(helpers.GetInt(12));
            row.exchangeId = static_cast<uint32_t>(helpers.GetInt(13));
            row.talkId = static_cast<uint32_t>(helpers.GetInt(14));
            row.guideId = static_cast<int32_t>(helpers.GetInt(15));
            row.script = helpers.GetText(16);
            data.questHelperIndex[row.id] = data.questHelpers.size();
            data.questHelpers.push_back(row);
        }
    }
    if (db.TableExists("Item_Exchange"))
    {
        std::string sql = "SELECT id, stored_parameter_002, stored_parameter_003";
        for (int n = 1; n <= 10; ++n)
            sql += std::format(", item_id_{0}, item_count_{0}", n);
        auto rows = db.Prepare(sql + " FROM Item_Exchange;");
        while (rows.Step())
        {
            QuestExchangeRow row;
            row.id = static_cast<uint32_t>(rows.GetInt(0));
            row.type = static_cast<uint32_t>(rows.GetInt(1));
            row.packed = static_cast<uint32_t>(rows.GetInt(2));
            for (int n = 0; n < 10; ++n)
                row.items[n] = {static_cast<uint32_t>(rows.GetInt(3 + 2 * n)), rows.GetInt(4 + 2 * n)};
            data.questExchanges.emplace(row.id, row);
        }
    }
    if (db.TableExists("Item_Exchange_exp"))
    {
        std::string sql = "SELECT id, stored_parameter_002";
        for (int n = 1; n <= 5; ++n)
            sql += std::format(", item_id_{0}, item_count_{0}", n);
        auto rows = db.Prepare(sql + " FROM Item_Exchange_exp;");
        while (rows.Step())
        {
            QuestExchangeRow row;
            row.id = static_cast<uint32_t>(rows.GetInt(0));
            row.type = static_cast<uint32_t>(rows.GetInt(1));
            for (int n = 0; n < 5; ++n)
                row.items[n] = {static_cast<uint32_t>(rows.GetInt(2 + 2 * n)), rows.GetInt(3 + 2 * n)};
            data.questBonusExchanges.emplace(row.id, row);
        }
    }
    if (db.TableExists("Quest_Monster_Exchange"))
    {
        // zero_parameter_024..027 / 031..036 sütunları her zaman 0: yalnız stored_ alanlar okunur
        std::string sql = "SELECT id";
        static const int ordinals[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 28, 29, 30, 37};
        for (int n : ordinals)
            sql += std::format(", stored_parameter_{:03}", n);
        auto rows = db.Prepare(sql + " FROM Quest_Monster_Exchange;");
        while (rows.Step())
        {
            std::map<int, int64_t> field;
            for (size_t i = 0; i < std::size(ordinals); ++i)
                field[ordinals[i]] = rows.GetInt(int(1 + i));
            std::array<QuestMonsterGroup, 4> groups{};
            for (int g = 0; g < 4; ++g)
            {
                const int base = 2 + g * 9;
                for (int v = 0; v < 4; ++v)
                {
                    const auto m = field.find(base + v * 2), n = field.find(base + v * 2 + 1);
                    groups[g].monsters[v] = m != field.end() ? int32_t(m->second) : 0;
                    groups[g].nations[v] = n != field.end() ? int32_t(n->second) : 0;
                }
                const auto r = field.find(base + 8);
                groups[g].required = r != field.end() ? int32_t(r->second) : 0;
            }
            data.questMonsterExchanges.emplace(static_cast<uint32_t>(rows.GetInt(0)), groups);
        }
    }
    if (db.TableExists("Quest_Menu_us"))
    {
        auto rows = db.Prepare("SELECT dwID FROM Quest_Menu_us;");
        while (rows.Step())
            data.questMenuIds.insert(static_cast<uint32_t>(rows.GetInt(0)));
    }
    if (db.TableExists("DisguiseRing_us"))
    {
        auto rings = db.Prepare(
            "SELECT record_id, display_name, transform_type, skill_id, item_id, description FROM DisguiseRing_us ORDER BY record_id;");
        while (rings.Step())
        {
            DisguiseRow row;
            row.id = static_cast<uint32_t>(rings.GetInt(0));
            row.name = rings.GetText(1);
            row.level = static_cast<int>(rings.GetInt(2));
            row.skillId = static_cast<uint32_t>(rings.GetInt(3));
            row.itemId = static_cast<uint32_t>(rings.GetInt(4));
            row.description = rings.GetText(5);
            data.disguises.push_back(std::move(row));
        }
    }
    if (db.TableExists("ACHIEVE_main"))
    {
        auto ids = db.Prepare("SELECT id FROM ACHIEVE_main ORDER BY id;");
        while (ids.Step())
            data.achievementIds.push_back(static_cast<uint16_t>(ids.GetInt(0)));
    }
    if (db.TableExists("ACHIEVE_title"))
    {
        auto titles = db.Prepare("SELECT id, achievementId FROM ACHIEVE_title;");
        while (titles.Step())
            data.titleAchievements[static_cast<uint32_t>(titles.GetInt(0))] = static_cast<uint16_t>(titles.GetInt(1));
    }
    auto skills = db.Prepare(
        "SELECT m.dwID, m.szName, m.iTarget, m.iNeedLevel, m.iExhaustMSP, m.iExhaustHP, m.consumed_item_id, m.cast_time,"
        " m.recast_time, m.primary_skill_type, m.secondary_skill_type, m.valid_distance, m.iFlyingFX,"
        " COALESCE(t2.c005, 1), COALESCE(t3.c002, 0), COALESCE(t3.c003, 0), COALESCE(t4.c001, 0), COALESCE(t4.c003, 0),"
        " m.required_item_id, COALESCE(t5.c001, 0), COALESCE(t8.c001, 0)"
        " FROM Skill_Magic_Main_us m"
        " LEFT JOIN Skill_Magic_2 t2 ON t2.c000 = m.dwID"
        " LEFT JOIN Skill_Magic_3 t3 ON t3.c000 = m.dwID"
        " LEFT JOIN Skill_Magic_4 t4 ON t4.c000 = m.dwID"
        " LEFT JOIN Skill_Magic_5 t5 ON t5.c000 = m.dwID"
        " LEFT JOIN Skill_Magic_8 t8 ON t8.c000 = m.dwID;");
    while (skills.Step())
    {
        SkillRow row;
        row.id = static_cast<uint32_t>(skills.GetInt(0));
        row.name = skills.GetText(1);
        row.target = static_cast<int>(skills.GetInt(2));
        row.needLevel = static_cast<int>(skills.GetInt(3));
        row.exhaustMp = static_cast<int>(skills.GetInt(4));
        row.exhaustHp = static_cast<int>(skills.GetInt(5));
        row.consumedItem = static_cast<uint32_t>(skills.GetInt(6));
        row.castTime = static_cast<int>(skills.GetInt(7));
        row.recastTime = static_cast<int>(skills.GetInt(8));
        row.primaryType = static_cast<int>(skills.GetInt(9));
        row.secondaryType = static_cast<int>(skills.GetInt(10));
        row.validDistance = static_cast<int>(skills.GetInt(11));
        row.flyingFx = static_cast<int>(skills.GetInt(12));
        row.arrows = std::clamp(static_cast<int>(skills.GetInt(13)), 1, 32);
        row.ddType = static_cast<int>(skills.GetInt(14));
        row.startDamage = static_cast<int>(skills.GetInt(15));
        row.buffType = static_cast<int>(skills.GetInt(16));
        row.buffDuration = static_cast<int>(skills.GetInt(17));
        row.requiredWeapon = static_cast<int>(skills.GetInt(18));
        row.cureType = row.HasType(5) ? static_cast<int>(skills.GetInt(19)) : 0;
        row.warpType = row.HasType(8) ? static_cast<int>(skills.GetInt(20)) : 0;
        // Aynı eşyayı tüketen birden çok skill varsa en küçük kimlikli olan (istemcinin eşya kullanımı)
        if (row.consumedItem)
        {
            auto [it, inserted] = data.itemSkills.try_emplace(row.consumedItem, row.id);
            if (!inserted && row.id < it->second)
                it->second = row.id;
        }
        data.skills.emplace(row.id, std::move(row));
    }
    data.loaded = true;

    LOG_INFO("Oyun verisi yüklendi: {} ({} eşya, {} grupta {} uzantı, {} metin, {} karakter seçeneği, {} yaratık, {} NPC, {} harita)",
        path, data.itemBasics.size(), data.itemExtGroups.size(), data.ItemExtCount(), data.texts.size(),
        data.characterCreation["choices"].size(), data.mobNames.size(), data.npcNames.size(), data.zoneNames.size());
    LOG_INFO("Skill verisi: {} skill, {} eşya skill'i, {} dükkan grubu, {} NPC/gate konumu, {} warp adı", data.skills.size(),
        data.itemSkills.size(), data.shops.size(), data.npcPositions.size(), data.warpNames.size());
    Instance() = std::move(data);
}

void GameData::Load1298(const std::string& dir)
{
    const std::filesystem::path root = std::filesystem::path(std::u8string(dir.begin(), dir.end()));
    if (!std::filesystem::is_directory(root))
        throw std::runtime_error("1298 tablo klasoru bulunamadi: " + dir);

    // USKO Data.db tabanini miras al (ulus/sinif/bolge/NPC/dukkan/sarf siniflandirmasi vb.),
    // uzerine 1298 esya/uzanti/skill/metin/donusum tablolarini katman olarak yaz.
    GameData data = Instance();
    data.path = dir;

    std::unordered_map<uint32_t, int> baseConsumables;
    baseConsumables.reserve(data.itemBasics.size());
    for (const auto& b : data.itemBasics)
        if (b.consumable)
            baseConsumables.emplace(b.id, b.consumable);

    std::unordered_map<uint32_t, std::pair<int, int>> baseSkillTypes;
    baseSkillTypes.reserve(data.skills.size());
    for (const auto& [id, s] : data.skills)
        if (s.cureType || s.warpType)
            baseSkillTypes.emplace(id, std::make_pair(s.cureType, s.warpType));

    size_t items1298 = 0;
    if (const auto path = root / "items.json"; std::filesystem::is_regular_file(path))
    {
        const json j = ReadJsonFile(path);
        std::unordered_map<uint32_t, ItemBasicRow> merged;
        merged.reserve(data.itemBasics.size() + j.size());
        for (auto& b : data.itemBasics)
            merged.emplace(b.id, std::move(b));
        for (const auto& [key, val] : j.items())
        {
            uint32_t id = 0;
            if (!val.is_object() || !ParseU32(key, id))
                continue;
            ItemBasicRow row;
            row.id = id;
            row.extIndex = val.value("ext", 0);
            row.price = val.value("price", 0);
            row.countable = val.value("contable", 0);
            row.maxDurability = val.value("durability", 0);
            row.kind = val.value("class", 0);
            row.saleType = val.value("sale_type", 0);
            if (const auto it = baseConsumables.find(id); it != baseConsumables.end())
                row.consumable = it->second;
            else if (id == 910100000)
                row.consumable = 1;
            else if (id == 910101000)
                row.consumable = 2;
            row.attackInterval = val.value("interval", 0);
            row.attackRange = val.value("range", 0);
            row.needRace = val.value("need_race", 0);
            row.name = val.value("name", std::string());
            merged[id] = std::move(row);
            ++items1298;
        }
        data.itemBasics.clear();
        data.itemBasics.reserve(merged.size());
        for (auto& [id, row] : merged)
            data.itemBasics.push_back(std::move(row));
        std::sort(data.itemBasics.begin(), data.itemBasics.end(),
            [](const ItemBasicRow& a, const ItemBasicRow& b) { return a.id < b.id; });
    }

    size_t exts1298 = 0;
    if (const auto path = root / "item_ext.json"; std::filesystem::is_regular_file(path))
    {
        const json j = ReadJsonFile(path);
        std::map<int, std::vector<ItemExtRow>> byGroup;
        for (const auto& [key, val] : j.items())
        {
            if (!val.is_object())
                continue;
            const size_t colon = key.find(':');
            if (colon == std::string::npos)
                continue;
            uint32_t groupIdx = 0, extId = 0;
            if (!ParseU32(key.substr(0, colon), groupIdx) || !ParseU32(key.substr(colon + 1), extId))
                continue;
            if (static_cast<int>(groupIdx) > kMaxExtIndex || extId > kMaxExtId)
                continue;
            ItemExtRow row;
            row.key = extId;
            row.owner = 0;
            row.multiplier = val.value("price_multiply", 0);
            row.durability = val.value("durability", 0);
            row.rarity = val.value("magic_or_rare", 0);
            row.upgrade = static_cast<int>(extId % 10);
            row.name = val.value("header", std::string());
            byGroup[static_cast<int>(groupIdx)].push_back(std::move(row));
            ++exts1298;
        }
        for (auto& [groupIdx, rows] : byGroup)
        {
            std::sort(rows.begin(), rows.end(),
                [](const ItemExtRow& a, const ItemExtRow& b) { return a.key < b.key; });
            if (data.itemExtGroups.size() <= static_cast<size_t>(groupIdx))
                data.itemExtGroups.resize(static_cast<size_t>(groupIdx) + 1);
            ItemExtGroup group;
            group.rows = std::move(rows);
            group.slotById.assign(group.rows.empty() ? 0 : group.rows.back().key + 1, 0);
            for (size_t i = 0; i < group.rows.size(); ++i)
                group.slotById[group.rows[i].key] = static_cast<uint16_t>(i + 1);
            data.itemExtGroups[groupIdx] = std::move(group);
        }
    }

    data.itemExtExact.clear();
    if (const auto path = root / "item_ext_exact.json"; std::filesystem::is_regular_file(path))
    {
        const json j = ReadJsonFile(path);
        for (const auto& [key, val] : j.items())
        {
            uint32_t itemId = 0;
            if (!val.is_object() || !ParseU32(key, itemId))
                continue;
            ItemExtRow row;
            row.key = itemId % 1000;
            row.owner = 0;
            row.multiplier = val.value("price_multiply", 0);
            row.durability = val.value("durability", 0);
            row.rarity = val.value("magic_or_rare", 0);
            row.upgrade = static_cast<int>(row.key % 10);
            row.name = val.value("header", std::string());
            data.itemExtExact.emplace(itemId, std::move(row));
        }
    }

    size_t skills1298 = 0;
    if (const auto path = root / "skills.json"; std::filesystem::is_regular_file(path))
    {
        const json j = ReadJsonFile(path);
        const json emptyObj = json::object();
        const json& mainTbl = j.contains("main") && j["main"].is_object() ? j["main"] : emptyObj;
        const json& t2Tbl = j.contains("t2") && j["t2"].is_object() ? j["t2"] : emptyObj;
        const json& t3Tbl = j.contains("t3") && j["t3"].is_object() ? j["t3"] : emptyObj;
        const json& t4Tbl = j.contains("t4") && j["t4"].is_object() ? j["t4"] : emptyObj;

        for (const auto& [key, val] : mainTbl.items())
        {
            uint32_t id = 0;
            if (!val.is_object() || !ParseU32(key, id))
                continue;
            SkillRow row;
            row.id = id;
            row.name = val.value("name", std::string());
            row.target = val.value("target", 0);
            row.needLevel = val.value("need_level", 0);
            row.exhaustMp = val.value("mp", 0);
            row.exhaustHp = val.value("hp", 0);
            row.consumedItem = static_cast<uint32_t>(std::max<int64_t>(0, val.value<int64_t>("exhaust_item", 0)));
            row.requiredWeapon = val.value("need_item", 0);
            row.castTime = val.value("cast_time", 0);
            row.recastTime = val.value("cooldown", 0);
            row.primaryType = val.value("type1", 0);
            row.secondaryType = val.value("type2", 0);
            row.validDistance = val.value("range", 0);
            row.flyingFx = val.value("flying_fx", 0);

            if (const auto it = t2Tbl.find(key); it != t2Tbl.end() && it->is_object())
                row.arrows = std::clamp(it->value("arrows", 1), 1, 32);
            if (const auto it = t3Tbl.find(key); it != t3Tbl.end() && it->is_object())
            {
                row.ddType = it->value("dd_type", 0);
                row.startDamage = it->value("start_damage", 0);
            }
            if (const auto it = t4Tbl.find(key); it != t4Tbl.end() && it->is_object())
            {
                row.buffType = it->value("buff_type", 0);
                row.buffDuration = it->value("duration", 0);
            }
            if (const auto it = baseSkillTypes.find(id); it != baseSkillTypes.end())
            {
                row.cureType = row.HasType(5) ? it->second.first : 0;
                row.warpType = row.HasType(8) ? it->second.second : 0;
            }
            data.skills[id] = std::move(row);
            ++skills1298;
        }

        // itemSkills'i 1298 skill tablosu uzerinden yeniden kur
        data.itemSkills.clear();
        for (const auto& [id, row] : data.skills)
        {
            if (!row.consumedItem)
                continue;
            auto [it, inserted] = data.itemSkills.try_emplace(row.consumedItem, id);
            if (!inserted && id < it->second)
                it->second = id;
        }

        if (j.contains("disguise") && j["disguise"].is_object() && !j["disguise"].empty())
        {
            data.disguises.clear();
            for (const auto& [key, val] : j["disguise"].items())
            {
                uint32_t id = 0;
                if (!val.is_object() || !ParseU32(key, id))
                    continue;
                DisguiseRow row;
                row.id = id;
                row.name = val.value("name", std::string());
                row.level = val.value("level", 0);
                row.skillId = static_cast<uint32_t>(std::max<int64_t>(0, val.value<int64_t>("skill", 0)));
                row.itemId = static_cast<uint32_t>(std::max<int64_t>(0, val.value<int64_t>("item", 0)));
                row.description = val.value("note", std::string());
                data.disguises.push_back(std::move(row));
            }
            std::sort(data.disguises.begin(), data.disguises.end(),
                [](const DisguiseRow& a, const DisguiseRow& b) { return a.id < b.id; });
        }
    }

    size_t texts1298 = 0;
    if (const auto path = root / "texts.json"; std::filesystem::is_regular_file(path))
    {
        const json j = ReadJsonFile(path);
        for (const auto& [key, val] : j.items())
        {
            uint32_t id = 0;
            if (!val.is_string() || !ParseU32(key, id))
                continue;
            data.texts[id] = val.get<std::string>();
            ++texts1298;
        }
    }

    data.loaded = true;
    LOG_INFO("1298 oyun verisi yüklendi: {} ({} eşya, {} uzantı, {} tam-ID uzantı, {} skill, {} metin, {} dönüşüm)",
        dir, items1298, exts1298, data.itemExtExact.size(), skills1298, texts1298, data.disguises.size());
    Instance1298() = std::move(data);
}

const GameData& GameData::Get(bool isKo1298)
{
    if (isKo1298 && Instance1298().loaded)
        return Instance1298();
    return Instance();
}

size_t GameData::ItemExtCount() const
{
    return std::accumulate(itemExtGroups.begin(), itemExtGroups.end(), size_t(0),
        [](size_t sum, const ItemExtGroup& group) { return sum + group.rows.size(); });
}

std::string GameData::Text(uint32_t id, const std::string& fallback) const
{
    const auto it = texts.find(id);
    return it != texts.end() ? it->second : fallback;
}

std::string GameData::NationName(int nation) const
{
    const auto it = nations.find(nation);
    return it != nations.end() ? it->second : "";
}

std::string GameData::ClassName(int classId) const
{
    // Temel sınıf ve iki meslek ilerlemesi (x01/x05/x06 savaşçı, x02/x07/x08 rogue ...)
    const auto it = classBases.find(classId % 100);
    if (it != classBases.end())
        return it->second;
    return classId ? "Sınıf " + std::to_string(classId) : "";
}

std::string GameData::EquipmentSlotName(int slot) const
{
    const auto it = equipmentSlots.find(slot);
    return it != equipmentSlots.end() ? it->second : std::format("Slot {}", slot);
}

std::string GameData::ActorName(bool monster, uint32_t ssid) const
{
    const auto& names = monster ? mobNames : npcNames;
    const auto it = names.find(ssid);
    return it != names.end() ? it->second : "";
}

std::string GameData::ZoneName(int zoneId) const
{
    const auto it = zoneNames.find(zoneId);
    return it != zoneNames.end() ? it->second : "";
}

const ItemBasicRow* GameData::FindItemBasic(uint32_t itemId) const
{
    // Item_Org_us kimliği: temel kimlik (id / 1000 * 1000)
    const uint32_t base = itemId / 1000 * 1000;
    const auto it = std::lower_bound(itemBasics.begin(), itemBasics.end(), base,
        [](const ItemBasicRow& row, uint32_t id) { return row.id < id; });
    return it != itemBasics.end() && it->id == base ? &*it : nullptr;
}

std::optional<GameData::ShopSlot> GameData::FindShopSlot(uint32_t group, uint32_t itemId) const
{
    const auto it = shops.find(group);
    if (it == shops.end())
        return std::nullopt;
    for (size_t page = 0; page < it->second.size(); ++page)
        for (size_t slot = 0; slot < 24; ++slot)
            if (it->second[page][slot] == itemId)
                return ShopSlot{uint8_t(page), uint8_t(slot)};
    return std::nullopt;
}

const NpcPositionRow* GameData::FindNpcPosition(uint32_t id) const
{
    for (const auto& row : npcPositions)
        if (row.id == id)
            return &row;
    return nullptr;
}
