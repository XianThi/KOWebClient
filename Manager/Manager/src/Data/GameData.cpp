#include "Data/GameData.h"
#include "Core/Logger.h"
#include "Data/SqliteDatabase.h"

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <format>
#include <fstream>
#include <cctype>
#include <cmath>
#include <map>
#include <mutex>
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

std::mutex& Npc1298Mutex()
{
    static std::mutex m;
    return m;
}

std::vector<NpcPositionRow>& NpcPositions1298Store()
{
    static std::vector<NpcPositionRow> rows;
    return rows;
}

std::filesystem::path& NpcPositions1298Path()
{
    static std::filesystem::path p;
    return p;
}

std::string LowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

void SaveNpcPositions1298Locked(const std::filesystem::path& path, const std::vector<NpcPositionRow>& rows)
{
    if (path.empty())
        return;
    json arr = json::array();
    for (const auto& r : rows)
    {
        arr.push_back({
            {"id", r.id},
            {"name", r.name},
            {"zone", r.zone},
            {"x", std::round(r.x * 100.f) / 100.f},
            {"y", std::round(r.y * 100.f) / 100.f},
            {"z", std::round(r.z * 100.f) / 100.f},
            {"ssid", r.ssid},
            {"type", r.type},
            {"tag", r.tag},
            {"eventId", r.eventId},
            {"objectId", r.objectId},
            {"nation", r.nation},
        });
    }
    const auto tmp = std::filesystem::path(path.wstring() + L".tmp");
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    out << arr.dump(2);
    out.close();
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::filesystem::remove(path, ec);
        std::filesystem::rename(tmp, path, ec);
    }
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
        "SELECT dwID, dwBaseID, siPriceMultiply, siMaxDurability, byMagicOrRare, ext_upgrade_raw, szHeader,"
        " c008, c014, c021 + c022 + c023 + c024, c030, c031, c032, c033, c034, c035, c036,"
        " c037 + c038 + c039 + c040 + c041 + c042,"
        " siNeedLevel, siNeedRank, siNeedTitle, siNeedStrength, siNeedStamina, siNeedDexterity, siNeedInteli, siNeedMagicAttack"
        " FROM \"{}\" ORDER BY dwID;", table));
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
        row.damage = static_cast<int>(stmt.GetInt(7));
        row.defense = static_cast<int>(stmt.GetInt(8));
        row.elementalDamage = static_cast<int>(stmt.GetInt(9));
        for (int i = 0; i < 5; ++i)
            row.bonusStats[i] = static_cast<int>(stmt.GetInt(10 + i));
        row.bonusHp = static_cast<int>(stmt.GetInt(15));
        row.bonusMp = static_cast<int>(stmt.GetInt(16));
        row.resistTotal = static_cast<int>(stmt.GetInt(17));
        row.needLevel = static_cast<int>(stmt.GetInt(18));
        row.needRank = static_cast<int>(stmt.GetInt(19));
        row.needTitle = static_cast<int>(stmt.GetInt(20));
        for (int i = 0; i < 5; ++i)
            row.needStats[i] = static_cast<int>(stmt.GetInt(21 + i));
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
        " COALESCE(c.Consumable, 0), o.szName, o.siAttackInterval, o.siAttackRange, o.byNeedRace,"
        " o.byAttachPoint, o.byNeedClass, o.c015, o.c022, o.cNeedLevel, o.byNeedRank, o.byNeedTitle,"
        " o.byNeedStrength, o.byNeedStamina, o.byNeedDexterity, o.byNeedInteli, o.byNeedMagicAttack"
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
        row.attach = static_cast<int>(basics.GetInt(12));
        row.needClass = static_cast<int>(basics.GetInt(13));
        row.damage = static_cast<int>(basics.GetInt(14));
        row.defense = static_cast<int>(basics.GetInt(15));
        row.needLevel = static_cast<int>(basics.GetInt(16));
        row.needRank = static_cast<int>(basics.GetInt(17));
        row.needTitle = static_cast<int>(basics.GetInt(18));
        for (int i = 0; i < 5; ++i)
            row.needStats[i] = static_cast<int>(basics.GetInt(19 + i));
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
        " m.required_item_id, COALESCE(t5.c001, 0), COALESCE(t8.c001, 0), COALESCE(t4.c005, 100)"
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
        row.buffMoveSpeed = static_cast<int>(skills.GetInt(21));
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
            row.attach = val.value("attach", -1);
            row.saleType = val.value("sale_type", 0);
            row.sellGroup = val.value("sell_group", 0);
            if (const auto it = baseConsumables.find(id); it != baseConsumables.end())
                row.consumable = it->second;
            else if (id == 910100000)
                row.consumable = 1;
            else if (id == 910101000)
                row.consumable = 2;
            row.attackInterval = val.value("interval", 0);
            row.attackRange = val.value("range", 0);
            row.damage = val.value("damage", 0);
            row.defense = val.value("defense", 0);
            row.needRace = val.value("need_race", 0);
            row.needClass = val.value("need_class", 0);
            row.needLevel = val.value("need_level", 0);
            row.needRank = val.value("need_rank", 0);
            row.needTitle = val.value("need_title", 0);
            row.needStats = {
                val.value("need_str", 0),
                val.value("need_sta", 0),
                val.value("need_dex", 0),
                val.value("need_intel", 0),
                val.value("need_cha", 0),
            };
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
            row.damage = val.value("damage", 0);
            row.defense = val.value("defense", 0);
            row.elementalDamage = val.value("dmg_fire", 0) + val.value("dmg_ice", 0)
                + val.value("dmg_thunder", 0) + val.value("dmg_poison", 0);
            row.bonusStats = {
                val.value("bonus_str", 0),
                val.value("bonus_sta", 0),
                val.value("bonus_dex", 0),
                val.value("bonus_intel", 0),
                val.value("bonus_cha", 0),
            };
            row.bonusHp = val.value("bonus_hp", 0);
            row.bonusMp = val.value("bonus_mp", 0);
            row.resistTotal = val.value("resist_fire", 0) + val.value("resist_ice", 0)
                + val.value("resist_elec", 0) + val.value("resist_magic", 0)
                + val.value("resist_poison", 0) + val.value("resist_curse", 0);
            row.needLevel = val.value("need_level", 0);
            row.needRank = val.value("need_rank", 0);
            row.needTitle = val.value("need_title", 0);
            row.needStats = {
                val.value("need_str", 0),
                val.value("need_sta", 0),
                val.value("need_dex", 0),
                val.value("need_intel", 0),
                val.value("need_cha", 0),
            };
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
            row.damage = val.value("damage", 0);
            row.defense = val.value("defense", 0);
            row.elementalDamage = val.value("dmg_fire", 0) + val.value("dmg_ice", 0)
                + val.value("dmg_thunder", 0) + val.value("dmg_poison", 0);
            row.bonusStats = {
                val.value("bonus_str", 0),
                val.value("bonus_sta", 0),
                val.value("bonus_dex", 0),
                val.value("bonus_intel", 0),
                val.value("bonus_cha", 0),
            };
            row.bonusHp = val.value("bonus_hp", 0);
            row.bonusMp = val.value("bonus_mp", 0);
            row.resistTotal = val.value("resist_fire", 0) + val.value("resist_ice", 0)
                + val.value("resist_elec", 0) + val.value("resist_magic", 0)
                + val.value("resist_poison", 0) + val.value("resist_curse", 0);
            row.needLevel = val.value("need_level", 0);
            row.needRank = val.value("need_rank", 0);
            row.needTitle = val.value("need_title", 0);
            row.needStats = {
                val.value("need_str", 0),
                val.value("need_sta", 0),
                val.value("need_dex", 0),
                val.value("need_intel", 0),
                val.value("need_cha", 0),
            };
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
                row.buffMoveSpeed = it->value("move_speed", 100);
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

    // 1298 dükkan kataloglarını items.json sell_group alanından kur (trade_id = sell_group * 1000)
    data.shops.clear();
    {
        std::map<uint32_t, std::vector<uint32_t>> grouped;
        for (const auto& b : data.itemBasics)
        {
            if (b.sellGroup <= 0)
                continue;
            const uint32_t extId = (b.id / 1000000000u) * 1000u + (b.id % 1000u);
            if (!data.FindItemExtExact(b.id) && !data.FindItemExt(b.extIndex, extId))
                continue;
            grouped[uint32_t(b.sellGroup) * 1000u].push_back(b.id);
        }
        for (auto& [groupId, ids] : grouped)
        {
            auto& pages = data.shops[groupId];
            for (size_t i = 0; i < ids.size(); i += 24)
            {
                std::array<uint32_t, 24> page{};
                for (size_t j = 0; j < 24 && i + j < ids.size(); ++j)
                    page[j] = ids[i + j];
                pages.push_back(page);
            }
        }
    }

    // 1298/1299'da USKO Yeni Moradon NPC konumları kullanılmaz; yalnızca data_1298/npc_positions.json yüklenir
    data.npcPositions.clear();
    const auto npcPosPath = root / "npc_positions.json";
    std::vector<NpcPositionRow> loadedNpcs1298;
    if (std::filesystem::is_regular_file(npcPosPath))
    {
        try
        {
            const json arr = ReadJsonFile(npcPosPath);
            if (arr.is_array())
            {
                for (const auto& v : arr)
                {
                    if (!v.is_object())
                        continue;
                    NpcPositionRow row;
                    row.id = v.value("id", 0u);
                    row.name = v.value("name", std::string());
                    row.zone = v.value("zone", 0);
                    row.x = v.value("x", 0.f);
                    row.y = v.value("y", 0.f);
                    row.z = v.value("z", 0.f);
                    row.ssid = v.value("ssid", 0u);
                    row.type = v.value("type", 0);
                    row.tag = v.value("tag", std::string("ko_1298"));
                    row.eventId = v.value("eventId", 0u);
                    row.objectId = v.value("objectId", 0u);
                    row.nation = v.value("nation", 0);
                    if (row.id && row.zone > 0 && row.type > 0)
                        loadedNpcs1298.push_back(std::move(row));
                }
            }
        }
        catch (const std::exception& ex)
        {
            LOG_WARN("1298 npc_positions.json okunamadı: {}", ex.what());
        }
    }
    data.npcPositions = loadedNpcs1298;
    {
        std::lock_guard<std::mutex> lock(Npc1298Mutex());
        NpcPositions1298Path() = npcPosPath;
        NpcPositions1298Store() = std::move(loadedNpcs1298);
    }

    data.loaded = true;
    LOG_INFO("1298 oyun verisi yüklendi: {} ({} eşya, {} uzantı, {} tam-ID uzantı, {} skill, {} metin, {} dönüşüm, {} NPC konumu)",
        dir, items1298, exts1298, data.itemExtExact.size(), skills1298, texts1298, data.disguises.size(), data.npcPositions.size());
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

std::vector<uint32_t> GameData::ShopItems(uint32_t groupId, bool isKo1298) const
{
    std::vector<uint32_t> out;
    if (isKo1298 && groupId >= 1000)
    {
        const int grp = int(groupId / 1000);
        const uint32_t extOff = groupId % 1000;
        for (const auto& b : itemBasics)
        {
            if (b.sellGroup != grp)
                continue;
            const uint32_t fullId = b.id + extOff;
            const uint32_t extId = (fullId / 1000000000u) * 1000u + (fullId % 1000u);
            if (!FindItemExtExact(fullId) && !FindItemExt(b.extIndex, extId))
                continue;
            out.push_back(fullId);
        }
        return out;
    }
    const auto it = shops.find(groupId);
    if (it == shops.end())
        return out;
    for (const auto& page : it->second)
        for (uint32_t id : page)
            if (id)
                out.push_back(id);
    return out;
}

std::optional<GameData::ShopSlot> GameData::FindShopSlot(uint32_t group, uint32_t itemId) const
{
    if (const auto it = shops.find(group); it != shops.end())
    {
        for (size_t page = 0; page < it->second.size(); ++page)
            for (size_t slot = 0; slot < 24; ++slot)
                if (it->second[page][slot] == itemId)
                    return ShopSlot{uint8_t(page), uint8_t(slot)};
    }
    // 1298: uzantılı dükkanlar (trade_id = sell_group * 1000 + ext, ör. +1/+3 eşya satıcıları)
    if (group >= 1000)
    {
        const int grp = int(group / 1000);
        const uint32_t extOff = group % 1000;
        if (const auto* basic = FindItemBasic(itemId); basic && basic->sellGroup == grp && (itemId % 1000) == extOff)
        {
            const uint32_t extId = (itemId / 1000000000u) * 1000u + (itemId % 1000u);
            if (FindItemExtExact(itemId) || FindItemExt(basic->extIndex, extId))
                return ShopSlot{0, 0};
        }
    }
    return std::nullopt;
}

const NpcPositionRow* GameData::FindNpcPosition(uint32_t id) const
{
    for (const auto& row : npcPositions)
        if (row.id == id)
            return &row;
    return nullptr;
}

std::vector<NpcPositionRow> GameData::NpcPositions(bool isKo1298)
{
    if (!isKo1298)
        return Instance().npcPositions;
    std::lock_guard<std::mutex> lock(Npc1298Mutex());
    return NpcPositions1298Store();
}

std::optional<NpcPositionRow> GameData::FindNpcPositionById(uint32_t id, bool isKo1298)
{
    if (!isKo1298)
    {
        if (const auto* row = Instance().FindNpcPosition(id))
            return *row;
        return std::nullopt;
    }
    std::lock_guard<std::mutex> lock(Npc1298Mutex());
    for (const auto& row : NpcPositions1298Store())
        if (row.id == id)
            return row;
    return std::nullopt;
}

bool GameData::RecordNpcPosition1298(const NpcPositionRow& incoming)
{
    if (incoming.zone <= 0 || incoming.type <= 0 || incoming.name.empty())
        return false;
    std::lock_guard<std::mutex> lock(Npc1298Mutex());
    auto& store = NpcPositions1298Store();
    const std::string lowName = LowerAscii(incoming.name);
    for (auto& existing : store)
    {
        if (existing.zone != incoming.zone || existing.type != incoming.type)
            continue;
        const float d = float(std::hypot(double(existing.x) - incoming.x, double(existing.z) - incoming.z));
        const bool sameSsid = incoming.ssid != 0 && existing.ssid == incoming.ssid;
        const bool sameName = LowerAscii(existing.name) == lowName && d <= 25.f;
        if (!sameSsid && !sameName)
            continue;
        const bool needUpdate = (existing.ssid == 0 && incoming.ssid != 0) || d > 8.f;
        if (!needUpdate)
            return false;
        existing.x = incoming.x;
        existing.y = incoming.y;
        existing.z = incoming.z;
        if (incoming.ssid)
            existing.ssid = incoming.ssid;
        SaveNpcPositions1298Locked(NpcPositions1298Path(), store);
        return true;
    }
    NpcPositionRow added = incoming;
    if (added.id == 0)
    {
        uint32_t nextId = 800001;
        for (const auto& r : store)
            if (r.id >= nextId)
                nextId = r.id + 1;
        added.id = nextId;
    }
    if (added.tag.empty())
        added.tag = "ko_1298";
    store.push_back(added);
    SaveNpcPositions1298Locked(NpcPositions1298Path(), store);
    return true;
}
