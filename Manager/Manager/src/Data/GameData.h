#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

// Data.db (SQLite) içindeki sabit oyun verisi: eşya kataloğu, karakter oluşturma kuralları, metinler, isim tabloları.
// Tablo/kolon eşleştirmesi: SQLite/DataPak_Eslestirme.md
// Açılışta bir kez salt okunur yüklenir ve dosya kapatılır; çalışma sırasında yalnızca bellekten okunur.
// Load, karakterler çalışmaya başlamadan (ManagerApp::Start) çağrılmalıdır.

// Item_Org_us: eşya kimliği = temel kimlik (id / 1000 * 1000) + uzantı (id / 1e9 * 1000 + id % 1000)
struct ItemBasicRow
{
    uint32_t id = 0;
    int extIndex = 0;
    int32_t price = 0;
    int countable = 0;
    int32_t maxDurability = 0;
    int kind = 0;
    int attach = -1;        // byAttachPoint (0 dual, 1 sağ el, 2 sol el, 3 2H sağ, 4 2H sol, 5 kafa, 6 göğüs, 7 pantolon, 8 eldiven, 9 bot, 10 küpe, 11 kolye, 12 yüzük, 14 kemer)
    int saleType = 0;
    int sellGroup = 0;      // 1298 dükkan satış grubu (trade_id / 1000)
    int consumable = 0; // ItemConsumable/ConsumableType: 1 HP iksiri, 2 MP iksiri, 3 ok, 4 kurt
    int attackInterval = 0; // siAttackInterval (silah, yüzde: 100 = 1 sn)
    int attackRange = 0;    // siAttackRange (onda bir metre)
    int damage = 0;         // temel saldırı (AP)
    int defense = 0;        // temel savunma (AC)
    int needRace = 0;       // byNeedRace: ırk kısıtlaması
    int needClass = 0;      // byNeedClass (0 herkes, 1..4 ana sınıf, 5..12 uzmanlık, >12 tam classId)
    int needLevel = 0;
    int needRank = 0;
    int needTitle = 0;
    std::array<int, 5> needStats{}; // STR, HP(STA), DEX, INT, MP(CHA) temel stat gereksinimleri
    std::string name;
};

// Skill_Magic_Main_us + tür tabloları (Skill_Magic_2: ok sayısı, _3: iyileştirme/hasar, _4: buff).
// Tür tablolarının kolon adları TblCache şemasındandır (c001.. sırası): SQLite/DataPak_Eslestirme.md
struct SkillRow
{
    uint32_t id = 0;
    std::string name;
    int target = 0;          // iTarget (1 kendisi, 7 düşman, 6/13/15/27/37 kendi çevresi, 10/11/12/16 yer ...)
    int needLevel = 0;
    int exhaustMp = 0;       // iExhaustMSP
    int exhaustHp = 0;
    uint32_t consumedItem = 0;
    int requiredWeapon = 0;  // required_item_id: silah kategorisi (eşya türü / 10); 0 her silah, 9 / 254 koşulsuz
    int castTime = 0;        // onda bir saniye
    int recastTime = 0;      // onda bir saniye
    int primaryType = 0, secondaryType = 0;
    int validDistance = 0;   // metre (0: silah menzili)
    int flyingFx = 0;        // 0 değilse mermili (ok/büyü topu)
    int arrows = 1;          // Skill_Magic_2.iNumArrow
    int ddType = 0;          // Skill_Magic_3.iDDType
    int startDamage = 0;     // Skill_Magic_3.iStartDamage (pozitif: iyileştirme)
    int buffType = 0;        // Skill_Magic_4.iBuffType
    int buffDuration = 0;    // Skill_Magic_4.iDuration (saniye)
    int buffMoveSpeed = 100; // Skill_Magic_4.move_speed (100 normal, 150 Swift/Sprint, 200 Light Feet, <100 yavaşlatma)
    int cureType = 0;        // Skill_Magic_5 (1: hastalık/zehir kaldırır, 2: lanet kaldırır, 3: diriltme)
    int warpType = 0;        // Skill_Magic_8 (1: Escape / Gate, 12: Summon Friend)

    bool HasType(int type) const { return primaryType == type || secondaryType == type; }
};

// Item_Ext_<ExtIndex>_us
struct ItemExtRow
{
    uint32_t key = 0; // dwID (ExtID)
    uint32_t owner = 0;
    int32_t multiplier = 0;
    int32_t durability = 0;
    int rarity = 0;
    int upgrade = 0; // ext_upgrade_raw % 100
    int damage = 0;
    int defense = 0;
    int elementalDamage = 0;         // fire + ice + thunder + poison
    int bonusHp = 0;
    int bonusMp = 0;
    int resistTotal = 0;             // fire + ice + elec + magic + poison + curse
    std::array<int, 5> bonusStats{}; // STR, HP(STA), DEX, INT, MP(CHA)
    int needLevel = 0;
    int needRank = 0;
    int needTitle = 0;
    std::array<int, 5> needStats{};  // STR, HP(STA), DEX, INT, MP(CHA) ek gereksinimler
    std::string name;
};

// Bir ExtIndex grubunun uzantıları. ExtID değerleri küçük (en fazla birkaç bin) olduğundan
// ExtID -> satır tablosu tutulur; arama dolaşmadan tek adımda yapılır.
struct ItemExtGroup
{
    std::vector<ItemExtRow> rows;   // ExtID'ye göre sıralı
    std::vector<uint16_t> slotById; // ExtID -> rows indeksi + 1 (0: yok)

    const ItemExtRow* Find(uint32_t extId) const
    {
        if (extId >= slotById.size() || slotById[extId] == 0)
            return nullptr;
        return &rows[slotById[extId] - 1];
    }
};

// NpcPosition: haritadaki sabit NPC ve gate konumları (NpcZone: oyundaki bölge, ZoneInfo kimliğinin onda biri).
// NpcType: 1 Misc/Rpr, 2 Premium Misc, 3 Banka, 4 Potcu, 5 Gate (NpcPositionType). Gate'lerde EventId/ObjectId dolu.
struct NpcPositionRow
{
    uint32_t id = 0;
    std::string name;
    int zone = 0;
    float x = 0, y = 0, z = 0;
    uint32_t ssid = 0;
    int type = 0;
    std::string tag;
    uint32_t eventId = 0;
    uint32_t objectId = 0;
    int nation = 0;
};

// Quest_Helper (eski ManagerApp SyncTables kolon adları): görev paketleri soru kimliği değil yardımcı satır kimliği taşır.
// Satır: questId (stored_parameter_012), uygulandığı görev durumu (_013), sınıf ailesi (_007; 5 hepsi), ulus (_008; 3 hepsi)
// Quest_Helper (eski Tools/SyncTables.py takma adları): _002 nativeType, _003 seviye, _004 EXP, _005 önceki görev,
// zero_006 dışlama grubu, _007 sınıf ailesi, _008 ulus, _009 önkoşul kipi, _011 NPC SSID, _012 görev, _013 durum,
// _014 bildirim parametresi, _016 Item_Exchange, _017 konuşma, _019 Quest_guide, resource_path_018 betik
struct QuestHelperRow
{
    uint32_t id = 0;
    uint16_t questId = 0;
    uint8_t status = 0;
    int classKey = 0;
    int nation = 0;
    int32_t npcId = 0;
    int nativeType = 0;
    int requiredLevel = 0;
    int64_t requiredExperience = 0;
    uint32_t prerequisiteQuest = 0;
    uint32_t exclusionGroup = 0;
    int prerequisiteMode = 0;
    int parameter014 = 0;
    uint32_t exchangeId = 0;
    uint32_t talkId = 0;
    int32_t guideId = -1;
    std::string script;
};

// Item_Exchange (yerel item_exchange.tbl): _002 tür, _003 sayfalı düzen, 1-5 girdi, 6-10 ödül
struct QuestExchangeRow
{
    uint32_t id = 0;
    uint32_t type = 0;
    uint32_t packed = 0;
    std::array<std::pair<uint32_t, int64_t>, 10> items{};
};

// Quest_Monster_Exchange: 4 grup, grup g tabanı 2+9g: (yaratık, ulus) x 4, gereken sayı taban+8
struct QuestMonsterGroup
{
    std::array<int32_t, 4> monsters{};
    std::array<int32_t, 4> nations{};
    int32_t required = 0;
};

// DisguiseRing_us: dönüşüm halkası/parşömeni seçenekleri (skill_id: Skill_Magic_6 dönüşüm skill'i)
struct DisguiseRow
{
    uint32_t id = 0;
    std::string name;
    int level = 0;          // transform_type: gereken seviye
    uint32_t skillId = 0;
    uint32_t itemId = 0;    // dönüşümü veren eşya (halka / parşömen)
    std::string description;
};

class GameData
{
public:
    // Hata durumunda SqliteError/runtime_error fırlatır; önceki veri korunur.
    static void Load(const std::string& path);
    static void Load1298(const std::string& dir);
    static const GameData& Get(bool isKo1298 = false);
    // 1298/1299 hizmet NPC konumları (USKO Data.db'den ayrı; canlı oyunda otomatik öğrenilir ve data_1298/npc_positions.json'a yazılır)
    static std::vector<NpcPositionRow> NpcPositions(bool isKo1298);
    static std::optional<NpcPositionRow> FindNpcPositionById(uint32_t id, bool isKo1298);
    static bool RecordNpcPosition1298(const NpcPositionRow& row);

    bool loaded = false;
    std::string path;

    std::vector<ItemBasicRow> itemBasics;   // id'ye göre sıralı
    std::vector<ItemExtGroup> itemExtGroups; // ExtIndex ile doğrudan erişilir (Item_Ext_<ExtIndex>_us)
    std::unordered_map<uint32_t, ItemExtRow> itemExtExact; // 1298 tam itemId uzanti gecersiz kilmalari

    const ItemExtRow* FindItemExtExact(uint32_t itemId) const
    {
        const auto it = itemExtExact.find(itemId);
        return it != itemExtExact.end() ? &it->second : nullptr;
    }

    const ItemExtRow* FindItemExt(int extIndex, uint32_t extId) const
    {
        if (extIndex < 0 || static_cast<size_t>(extIndex) >= itemExtGroups.size())
            return nullptr;
        return itemExtGroups[extIndex].Find(extId);
    }
    size_t ItemExtCount() const;

    // CharacterCreation* tablolarından kurulur (eski CharacterCreation.json biçimi):
    // {format, attributeOrder, slotCount, nameMaxBytes, choices[], createErrorTextIds{}}
    nlohmann::json characterCreation;

    std::map<int, std::string> nations;        // Nation
    std::map<int, std::string> classBases;     // ClassBase (classId % 100)
    std::map<int, std::string> equipmentSlots; // EquipmentSlot
    std::unordered_map<uint32_t, std::string> texts; // Texts_us (dwID -> szText)
    // Çevredeki aktörlerin adları: NPC_INOUT kind 1 ise mob_us, değilse NPC_us (anahtar: SSID / dwID)
    std::unordered_map<uint32_t, std::string> mobNames;
    std::unordered_map<uint32_t, std::string> npcNames;
    std::map<int, std::string> zoneNames; // ZoneInfo (ZoneID -> ZoneName)
    std::unordered_map<uint32_t, SkillRow> skills;
    std::unordered_map<uint32_t, uint32_t> itemSkills; // kullanılan eşya -> skill (consumed_item_id)
    // NPC dükkanları (itemsell_table): grup -> sayfalar (rowId sırasıyla), her sayfa 24 ürün yuvası
    std::unordered_map<uint32_t, std::vector<std::array<uint32_t, 24>>> shops;

    struct ShopSlot
    {
        uint8_t page = 0;
        uint8_t slot = 0;
    };
    std::optional<ShopSlot> FindShopSlot(uint32_t group, uint32_t itemId) const;
    // 1298 trade_id (= sell_group * 1000 + extension) veya USKO itemsell_table ürün listesi
    std::vector<uint32_t> ShopItems(uint32_t groupId, bool isKo1298) const;

    std::vector<NpcPositionRow> npcPositions;
    std::map<int, std::string> npcTypes;               // NpcPositionType
    std::unordered_map<uint32_t, std::string> warpNames; // WarpInfo
    std::vector<QuestHelperRow> questHelpers;          // Quest_Helper (satır sırasıyla)
    std::unordered_map<uint32_t, size_t> questHelperIndex;
    std::unordered_map<uint32_t, QuestExchangeRow> questExchanges;              // Item_Exchange
    std::unordered_map<uint32_t, QuestExchangeRow> questBonusExchanges;         // Item_Exchange_exp (1-5 ödül)
    std::unordered_map<uint32_t, std::array<QuestMonsterGroup, 4>> questMonsterExchanges;
    std::unordered_set<uint32_t> questMenuIds;                                  // Quest_Menu_us
    std::vector<DisguiseRow> disguises;                // DisguiseRing_us
    std::unordered_map<uint32_t, uint16_t> titleAchievements; // ACHIEVE_title: unvan -> gereken başarım
    std::vector<uint16_t> achievementIds;              // ACHIEVE_main
    const QuestHelperRow* FindQuestHelper(uint32_t id) const
    {
        const auto it = questHelperIndex.find(id);
        return it != questHelperIndex.end() ? &questHelpers[it->second] : nullptr;
    }
    const NpcPositionRow* FindNpcPosition(uint32_t id) const;

    const SkillRow* FindSkill(uint32_t id) const
    {
        const auto it = skills.find(id);
        return it != skills.end() ? &it->second : nullptr;
    }
    const SkillRow* ItemSkill(uint32_t itemId) const
    {
        const auto it = itemSkills.find(itemId);
        return it != itemSkills.end() ? FindSkill(it->second) : nullptr;
    }
    const ItemBasicRow* FindItemBasic(uint32_t itemId) const;

    std::string Text(uint32_t id, const std::string& fallback = {}) const;

    std::string NationName(int nation) const;
    std::string ClassName(int classId) const;
    std::string EquipmentSlotName(int slot) const;
    std::string ActorName(bool monster, uint32_t ssid) const;
    std::string ZoneName(int zoneId) const;
};
