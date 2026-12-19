// ============================================================================
//  El ile eşya işlemleri: envanter/ekipman/kostüm arası taşıma (giyme, çıkarma), silme, banka ve VIP depo
//  (eşya + Noah koyma/alma), NPC dükkanı (aç, al, sat, tamir). Her işlem tek tek gönderilir; envanter yalnızca
//  sunucu onayından sonra değişir. Dükkan ürünleri Data.db itemsell_table'dan (grup -> sayfa -> 24 yuva) gelir.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/ItemCatalog.h"
#include "Game/PacketReader.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <set>

namespace
{
constexpr int64_t kItemTimeoutMs = 8000;
constexpr int64_t kBankDirectMs = 2500; // Inn menüsü bu sürede gelmezse depo doğrudan istenir
constexpr float kNpcRange = 9.f;
constexpr size_t kBankPage = 24;
constexpr size_t kVipPage = 48;
constexpr uint32 kStackLimit = 9999; // yığılan eşyada hedef + eklenen adet en fazla
// Kostüm dizisi (MYINFO sırası) -> istemci kostüm yuvası (6 yoktur)
constexpr uint8 kCostumeClient[9] = {0, 1, 2, 3, 4, 5, 7, 8, 9};

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

size_t Capacity(const std::string& store)
{
    if (store == "inventory")
        return CharacterState::InventorySlots;
    if (store == "equipment")
        return CharacterState::EquipmentSlots;
    if (store == "costume")
        return CharacterState::CostumeSlots;
    if (store == "bank")
        return CharacterState::BankSlots;
    if (store == "vip")
        return CharacterState::VipStorageSlots;
    return 0;
}

ItemSlot& At(CharacterState& s, const std::string& store, size_t index)
{
    if (store == "inventory")
        return s.inventory.at(index);
    if (store == "equipment")
        return s.equipment.at(index);
    if (store == "costume")
        return s.costume.at(index);
    if (store == "bank")
        return s.bank.at(index);
    return s.vipStorage.at(index);
}

size_t RequireIndex(const nlohmann::json& args, const char* key, const std::string& store)
{
    const auto v = args.value(key, nlohmann::json());
    if (!v.is_number_integer() || v.get<int64_t>() < 0 || size_t(v.get<int64_t>()) >= Capacity(store))
        throw std::runtime_error(std::format("{} geçersiz ({} için 0-{})", key, store, Capacity(store) - 1));
    return size_t(v.get<int64_t>());
}

bool Stackable(uint32 itemId, bool isKo1298 = false)
{
    return LookupItem(itemId, isKo1298).stackable;
}

// Hedef yuva: aynı eşyanın yeri olan yığını, yoksa ilk boş yuva (yoksa -1)
template <size_t N> int PlaceIn(const std::array<ItemSlot, N>& slots, uint32 itemId, uint32 count, uint32 stackLimit, bool isKo1298 = false)
{
    if (Stackable(itemId, isKo1298))
        for (size_t i = 0; i < N; ++i)
            if (slots[i].id == itemId && uint32(std::max<int>(0, slots[i].count)) + count <= stackLimit)
                return int(i);
    for (size_t i = 0; i < N; ++i)
        if (!slots[i].id)
            return int(i);
    return -1;
}

// İstenen yuva eşyayı alabiliyorsa o, değilse türe göre ilk uygun yuva (aynı eşyanın yeri olan yığını, yoksa boş)
template <size_t N>
size_t FitSlot(const std::array<ItemSlot, N>& slots, const nlohmann::json& args, const char* key, const std::string& store, uint32 itemId,
    uint32 count, const char* noRoom, bool isKo1298 = false)
{
    if (args.contains(key))
    {
        const size_t index = RequireIndex(args, key, store);
        const ItemSlot& t = slots[index];
        if (!t.id || (t.id == itemId && Stackable(itemId, isKo1298) && uint32(std::max<int>(0, t.count)) + count <= kStackLimit))
            return index;
    }
    const int place = PlaceIn(slots, itemId, count, kStackLimit, isKo1298);
    if (place < 0)
        throw std::runtime_error(noRoom);
    return size_t(place);
}

uint32 Amount(const nlohmann::json& args, const ItemSlot& source, bool isKo1298 = false)
{
    const int have = std::max<int>(1, source.count);
    const int64_t count = args.value("count", int64_t(have));
    if (count <= 0 || count > have)
        throw std::runtime_error(std::format("Adet 1-{} olmalı", have));
    if (!Stackable(source.id, isKo1298) && count != have)
        throw std::runtime_error("Yığılmayan eşya bölünemez");
    return uint32(count);
}
} // namespace

// ------------------------------------------------------------------------------------------------
// NPC'ye yaklaşma ve işlem kuyruğu
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::ApproachNpc(uint32 npcId, std::function<void(std::string error)> ready)
{
    auto it = m_world.npcs.find(npcId);
    if (it == m_world.npcs.end())
        throw std::runtime_error(std::format("NPC çevrede değil: {}", npcId));
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    const Position at = it->second.pos;
    if (Flat(at, m_world.pos) <= kNpcRange)
    {
        if (IsMoving())
            StopMoving(true, "NPC");
        ready({});
        return;
    }
    // NPC'nin 3 m önüne yürünür, varınca işlem yapılır
    const float d = Flat(at, m_world.pos);
    const float t = (d - 3.f) / d;
    const Position goal{m_world.pos.x + (at.x - m_world.pos.x) * t, at.y, m_world.pos.z + (at.z - m_world.pos.z) * t};
    MoveTo(goal, "npc", [ready](bool arrived, const std::string& reason) { ready(arrived ? std::string() : "NPC'ye gidilemedi: " + reason); });
}

void PlayerCharacter::BeginItemOp(int64_t now)
{
    using Kind = ItemOp::Kind;
    ItemOp& op = m_itemOp;
    op.waitUntil = now + kItemTimeoutMs;
    switch (op.kind)
    {
    case Kind::Move:
    {
        const uint8 src = op.from == "costume" ? kCostumeClient[op.fromIndex] : uint8(op.fromIndex);
        const uint8 dst = op.to == "costume" ? kCostumeClient[op.toIndex] : uint8(op.toIndex);
        Packet p(WIZ_ITEM_MOVE);
        if (m_world.isKo1298)
            p << op.direction << op.itemId << src << dst; // 1298 (ingame.gd:19065): baştaki 1 yok
        else
            p << uint8(1) << op.direction << op.itemId << src << dst;
        SendGame(p);
        break;
    }
    case Kind::BankItem:
    {
        // 2 koy: kaynak envanter, hedef banka | 3 al: kaynak banka, hedef envanter. Sayfa banka tarafındandır.
        const size_t bankIndex = op.sub == 2 ? op.toIndex : op.fromIndex;
        const uint8 page = uint8(bankIndex / kBankPage);
        const uint8 src = op.sub == 2 ? uint8(op.fromIndex) : uint8(op.fromIndex % kBankPage);
        const uint8 dst = op.sub == 2 ? uint8(op.toIndex % kBankPage) : uint8(op.toIndex);
        Packet p(WIZ_WAREHOUSE);
        if (m_world.isKo1298)
            p << op.sub << op.itemId << page << src << dst << op.count;
        else
            p << op.sub << m_npc.npcId << op.itemId << page << src << dst << op.count;
        SendGame(p);
        break;
    }
    case Kind::BankCoins:
    {
        Packet p(WIZ_WAREHOUSE);
        if (m_world.isKo1298)
            p << op.sub << kCoinItem << uint8(255) << uint8(255) << uint8(255) << op.count;
        else
            p << op.sub << m_npc.npcId << kCoinItem << uint8(255) << uint8(255) << uint8(255) << op.count;
        SendGame(p);
        break;
    }
    case Kind::VipItem:
    {
        const size_t vipIndex = op.sub == 2 ? op.toIndex : op.fromIndex;
        const uint8 page = uint8(vipIndex / kVipPage);
        const uint8 src = op.sub == 2 ? uint8(op.fromIndex) : uint8(op.fromIndex % kVipPage);
        const uint8 dst = op.sub == 2 ? uint8(op.toIndex % kVipPage) : uint8(op.toIndex);
        Packet p(WIZ_VIP_STORAGE);
        p << op.sub << uint32(0) << op.itemId << page << src << dst << uint16(op.count);
        SendGame(p);
        break;
    }
    case Kind::ShopBuy:
    {
        const auto shopSlot = GameData::Get(m_world.isKo1298).FindShopSlot(m_npc.groupId, op.itemId);
        const uint8 page = shopSlot ? shopSlot->page : 0;
        const uint8 slot = shopSlot ? shopSlot->slot : 0;
        if (m_world.isKo1298 && m_npc.npcId && m_world.target.id != int32(m_npc.npcId))
            SendGame(MakeTargetSelectPacket(int32(m_npc.npcId), true, true));
        SendGame(MakeShopBuyPacket(m_npc.groupId, m_npc.npcId, op.itemId, uint8(op.toIndex), uint16(op.count), page, slot, m_world.isKo1298));
        break;
    }
    case Kind::ShopSell:
        // 1298 WIZ_ITEM_TRADE satış paketi npcId taşımaz; sunucu m_sTargetID üzerinden NPC'yi doğrular
        if (m_world.isKo1298 && m_npc.npcId && m_world.target.id != int32(m_npc.npcId))
            SendGame(MakeTargetSelectPacket(int32(m_npc.npcId), true, true));
        SendGame(MakeShopSellPacket(m_npc.groupId, m_npc.npcId, op.itemId, uint8(op.fromIndex), uint16(op.count), m_world.isKo1298));
        break;
    case Kind::Repair:
        // 1298 WIZ_ITEM_REPAIR paketi npcId taşımaz; sunucu m_sTargetID üzerinden tamirci NPC'yi doğrular
        if (m_world.isKo1298 && m_npc.npcId && m_world.target.id != int32(m_npc.npcId))
            SendGame(MakeTargetSelectPacket(int32(m_npc.npcId), true, true));
        SendGame(MakeRepairPacket(op.from == "equipment" ? 1 : 2, uint8(op.fromIndex), m_npc.npcId, op.itemId, m_world.isKo1298));
        break;
    case Kind::None:
        break;
    }
    LOG_DEBUG("[{}] Eşya işlemi: {}", GetName(), op.label);
}

void PlayerCharacter::TickItems(int64_t now)
{
    if (m_itemOp.kind != ItemOp::Kind::None && now > m_itemOp.waitUntil)
    {
        LOG_WARN("[{}] Eşya işlemine yanıt gelmedi: {}", GetName(), m_itemOp.label);
        m_npc.lastResult = "yanıt gelmedi: " + m_itemOp.label;
        m_itemOp = {};
        m_itemQueue.clear();
        ++m_world.revision;
    }
    // Banka: Inn menüsü gelmedi (sunucu NPC olayına menü göndermiyor) -> depo doğrudan istenir
    if (m_npc.kind == "bank" && m_npc.waiting && m_npc.bankDirectAt && now >= m_npc.bankDirectAt)
    {
        m_npc.bankDirectAt = 0;
        m_npc.waitUntil = now + kItemTimeoutMs;
        m_npc.lastResult = "banka açılıyor";
        SendGame(MakeWarehouseOpenPacket(m_npc.npcId, m_world.isKo1298));
        ++m_world.revision;
    }
    if (m_npc.waiting && now > m_npc.waitUntil)
    {
        m_npc.waiting = false;
        m_npc.bankDirectAt = 0;
        m_npc.lastResult = "NPC yanıt vermedi";
        ++m_world.revision;
    }
    if (m_itemOp.kind == ItemOp::Kind::None && !m_itemQueue.empty())
    {
        m_itemOp = m_itemQueue.front();
        m_itemQueue.pop_front();
        BeginItemOp(now);
        return;
    }
    TickAutoEquip(now);
}

namespace
{
// 1299 istemci (game_data.gd) ana sınıf ailesi: 0 Warrior, 1 Rogue, 2 Mage, 3 Priest
int RepresentClass(int classId)
{
    switch (classId % 100)
    {
    case 1: case 5: case 6: return 0;
    case 2: case 7: case 8: return 1;
    case 3: case 9: case 10: return 2;
    case 4: case 11: case 12: return 3;
    default: return -1;
    }
}

bool ClassSatisfiesNeed(int classId, int needClass, int itemKind)
{
    if (needClass == 0)
        return true;
    if (needClass >= 1 && needClass <= 4)
        return RepresentClass(classId) == needClass - 1;
    if (needClass >= 5 && needClass <= 12)
        return (classId % 100) == needClass;
    return classId == needClass || classId == itemKind;
}

bool WeaponFitsClass(int rep, int kind)
{
    const int cat = kind / 10;
    switch (rep)
    {
    case 0: return cat == 2 || cat == 3 || cat == 4 || cat == 5 || cat == 6; // Warrior: Sword, Axe, Club, Spear, Shield
    case 1: return cat == 1 || cat == 7;                                     // Rogue: Dagger, Bow
    case 2: return cat == 11;                                                // Mage: Staff
    case 3: return cat == 4 || cat == 6;                                     // Priest: Club/Mace, Shield
    default: return false;
    }
}

const ItemExtRow* FindExtForItem(const GameData& gd, const ItemBasicRow& basic, uint32 itemId)
{
    if (const auto* exact = gd.FindItemExtExact(itemId))
        return exact;
    const uint32 extId = (itemId / 1000000000u) * 1000u + (itemId % 1000u);
    return gd.FindItemExt(basic.extIndex, extId);
}

bool IsWeaponAttach(int attach)
{
    return attach >= 0 && attach <= 4;
}

bool IsTwoHandAttach(int attach)
{
    return attach == 3 || attach == 4;
}

int ScoreEquipItem(const GameData& gd, uint32 itemId, int rep)
{
    if (!itemId)
        return -1;
    const ItemBasicRow* basic = gd.FindItemBasic(itemId);
    if (!basic)
        return -1;
    const ItemExtRow* ext = FindExtForItem(gd, *basic, itemId);
    const int totalDmg = basic->damage + (ext ? ext->damage : 0);
    const int elemDmg = ext ? ext->elementalDamage : 0;
    const int totalDef = basic->defense + (ext ? ext->defense : 0);
    const int bonusHp = ext ? ext->bonusHp : 0;
    const int bonusMp = ext ? ext->bonusMp : 0;
    const int resists = ext ? ext->resistTotal : 0;
    int statBonus = 0;
    if (ext)
    {
        const auto& b = ext->bonusStats; // 0:STR, 1:STA(HP), 2:DEX, 3:INT, 4:CHA(MP)
        switch (rep)
        {
        case 0: statBonus = b[0] * 4 + b[1] * 3 + b[2]; break;
        case 1: statBonus = b[2] * 4 + b[1] * 3 + b[0]; break;
        case 2: statBonus = b[3] * 3 + b[4] * 3 + b[1] * 3; break;
        case 3: statBonus = b[3] * 3 + b[0] * 3 + b[1] * 3; break;
        default: statBonus = b[0] + b[1] + b[2] + b[3] + b[4]; break;
        }
    }
    const bool isShield = (basic->kind / 10) == 6;
    if (IsWeaponAttach(basic->attach) && !isShield)
        return totalDmg * 12 + elemDmg * 6 + statBonus * 2 + totalDef * 2 + bonusHp / 10;
    return totalDef * 10 + statBonus * 3 + bonusHp / 5 + bonusMp / 10 + resists / 2;
}
} // namespace

void PlayerCharacter::TickAutoEquip(int64_t now)
{
    const auto& cfg = m_assistant.Profile().autoEquip;
    if (!cfg.enabled || !m_assistant.Running() || !m_state.loaded || m_world.dead)
        return;
    if (m_itemOp.kind != ItemOp::Kind::None || !m_itemQueue.empty() || m_trip.active || m_captcha.active)
        return;
    if (m_world.zone == 37 || m_world.zone == 38 || m_world.zone == 39 || m_world.zone == 76)
        return;
    if (now < m_autoEquipNextAt)
        return;
    m_autoEquipNextAt = now + 2000;

    const int rep = RepresentClass(m_state.classId);
    if (rep < 0)
        return;
    const GameData& gd = GameData::Get(m_world.isKo1298);

    // 1299 ingame.gd sabit slot eşleştirmesi:
    // 0:SağKüpe, 1:Kafa, 2:SolKüpe, 3:Kolye, 4:Göğüs, 5:Pelerin, 6:SağEl, 7:Kemer, 8:SolEl, 9:SağYüzük, 10:Pantolon, 11:SolYüzük, 12:Eldiven, 13:Bot
    auto fixedSlotForAttach = [](int attach) -> int {
        switch (attach)
        {
        case 5:  return 4;  // ATTACH_UPPER -> SLOT_BREAST
        case 6:  return 10; // ATTACH_LOWER -> SLOT_LEG
        case 7:  return 1;  // ATTACH_HEAD -> SLOT_HEAD
        case 8:  return 12; // ATTACH_ARM -> SLOT_GLOVE
        case 9:  return 13; // ATTACH_FOOT -> SLOT_FOOT
        case 11: return 3;  // ATTACH_NECK -> SLOT_NECK
        case 13: return 5;  // ATTACH_CLOAK -> SLOT_SHOULDER
        case 14: return 7;  // ATTACH_BELT -> SLOT_WAIST
        default: return -1;
        }
    };

    auto equipAttach = [&](size_t eqSlot) -> int {
        const uint32 id = m_state.equipment[eqSlot].id;
        if (!id)
            return -1;
        const auto* b = gd.FindItemBasic(id);
        return b ? b->attach : -1;
    };

    int bestInvSlot = -1;
    int bestEqSlot = -1;
    int bestGain = 0;
    uint32 bestItemId = 0;

    for (size_t inv = 0; inv < CharacterState::InventorySlots; ++inv)
    {
        const ItemSlot& slot = m_state.inventory[inv];
        if (!slot.id)
            continue;
        if (const auto fit = m_autoEquipFailUntil.find(slot.id); fit != m_autoEquipFailUntil.end() && now < fit->second)
            continue;
        const ItemBasicRow* basic = gd.FindItemBasic(slot.id);
        if (!basic || basic->countable != 0 || basic->consumable != 0)
            continue;
        if (basic->attach < 0 || basic->attach > 14)
            continue;
        if (basic->maxDurability > 0 && slot.durability == 0)
            continue; // kırık eşyayı giyme

        const bool isWeapon = IsWeaponAttach(basic->attach);
        if (isWeapon && !cfg.weapons)
            continue;
        if (!isWeapon && !cfg.armor)
            continue;

        // Irk, sınıf, job kontrolü (1299 game_data.gd ile birebir)
        if (basic->needRace != 0 && basic->needRace != int(m_state.race))
            continue;
        if (!ClassSatisfiesNeed(m_state.classId, basic->needClass, basic->kind))
            continue;
        if (isWeapon && !WeaponFitsClass(rep, basic->kind))
            continue;

        const ItemExtRow* ext = FindExtForItem(gd, *basic, slot.id);
        const int reqLevel = basic->needLevel > 0 ? basic->needLevel + (ext ? ext->needLevel : 0) : 0;
        if (reqLevel > 0 && int(m_state.level) < reqLevel)
            continue;
        if (basic->needRank + (ext ? ext->needRank : 0) > 0)
            continue;
        if (basic->needTitle + (ext ? ext->needTitle : 0) > 0)
            continue;

        // Temel stat kontrolü (yalnızca base stat: m_state.stats[0..4]; eşya ext bonusları dahil edilmez!)
        bool statOk = true;
        for (int i = 0; i < 5; ++i)
        {
            const int req = basic->needStats[i] != 0 ? (basic->needStats[i] + (ext ? ext->needStats[i] : 0)) : 0;
            if (req > 0 && int(m_state.stats[i]) < req)
            {
                statOk = false;
                break;
            }
        }
        if (!statOk)
            continue;

        const int candScore = ScoreEquipItem(gd, slot.id, rep);
        if (candScore <= 0)
            continue;

        // Hedef ekipman yuvasını belirle
        int targetSlot = -1;
        if (basic->attach == 10) // Küpe: 0 veya 2
        {
            if (!m_state.equipment[0].id) targetSlot = 0;
            else if (!m_state.equipment[2].id) targetSlot = 2;
            else targetSlot = ScoreEquipItem(gd, m_state.equipment[0].id, rep) <= ScoreEquipItem(gd, m_state.equipment[2].id, rep) ? 0 : 2;
        }
        else if (basic->attach == 12) // Yüzük: 9 veya 11
        {
            if (!m_state.equipment[9].id) targetSlot = 9;
            else if (!m_state.equipment[11].id) targetSlot = 11;
            else targetSlot = ScoreEquipItem(gd, m_state.equipment[9].id, rep) <= ScoreEquipItem(gd, m_state.equipment[11].id, rep) ? 9 : 11;
        }
        else if (isWeapon)
        {
            const int rAttach = equipAttach(6);
            const int lAttach = equipAttach(8);
            const bool rFull = m_state.equipment[6].id != 0;
            const bool lFull = m_state.equipment[8].id != 0;
            if (basic->attach == 3) // 2H sağ el (Staff, 2H Sword/Axe/Spear/Club)
            {
                if (lFull)
                    continue; // sol el doluyken tek paketle 2H giyilemez
                targetSlot = 6;
            }
            else if (basic->attach == 4) // 2H sol el (Bow)
            {
                if (rFull)
                    continue; // sağ el doluyken tek paketle 2H sol giyilemez
                targetSlot = 8;
            }
            else if (basic->attach == 1) // Tek el sağ
            {
                if (lAttach == 4)
                    continue; // sol elde 2H (Bow) var
                targetSlot = 6;
            }
            else if (basic->attach == 2) // Tek el sol (Kalkan vb.)
            {
                if (rAttach == 3)
                    continue; // sağ elde 2H var
                targetSlot = 8;
            }
            else if (basic->attach == 0) // Dual (Dagger / tek el kılıç)
            {
                if (lAttach == 4)
                    continue; // Okçu yayı varken dual silah takma
                if (rAttach == 3)
                {
                    if (cfg.sameWeaponType)
                        continue;
                    targetSlot = 6;
                }
                else if (!rFull)
                    targetSlot = 6;
                else if (!lFull)
                    targetSlot = 8;
                else
                    targetSlot = ScoreEquipItem(gd, m_state.equipment[6].id, rep) <= ScoreEquipItem(gd, m_state.equipment[8].id, rep) ? 6 : 8;
            }

            if (targetSlot >= 0 && m_state.equipment[targetSlot].id && cfg.sameWeaponType)
            {
                const auto* curBasic = gd.FindItemBasic(m_state.equipment[targetSlot].id);
                if (!curBasic || (curBasic->kind / 10) != (basic->kind / 10) || IsTwoHandAttach(curBasic->attach) != IsTwoHandAttach(basic->attach))
                    continue;
            }
        }
        else
        {
            targetSlot = fixedSlotForAttach(basic->attach);
        }

        if (targetSlot < 0 || size_t(targetSlot) >= CharacterState::EquipmentSlots)
            continue;

        const uint32 curId = m_state.equipment[targetSlot].id;
        if (curId == slot.id)
            continue;
        const int curScore = ScoreEquipItem(gd, curId, rep);
        const int gain = candScore - curScore;
        if (gain > bestGain)
        {
            bestGain = gain;
            bestInvSlot = int(inv);
            bestEqSlot = targetSlot;
            bestItemId = slot.id;
        }
    }

    if (bestInvSlot < 0 || bestEqSlot < 0)
        return;

    ItemOp op;
    op.kind = ItemOp::Kind::Move;
    op.direction = 1; // inventory -> equipment
    op.from = "inventory";
    op.to = "equipment";
    op.fromIndex = size_t(bestInvSlot);
    op.toIndex = size_t(bestEqSlot);
    op.itemId = bestItemId;
    op.autoEquip = true;
    op.label = std::format("oto-giy {} (env {} -> ekp {})", LookupItem(bestItemId, m_world.isKo1298).name, bestInvSlot, bestEqSlot);
    m_itemOp = op;
    BeginItemOp(now);
}

// ------------------------------------------------------------------------------------------------
// Sunucu yanıtları
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvManualService(Packet& packet)
{
    if (packet.size() == 0)
        return;
    using Kind = ItemOp::Kind;
    PacketReader r(packet);
    auto done = [&](bool ok, const std::string& text) {
        m_npc.lastResult = (ok ? "" : "başarısız: ") + text;
        if (!ok)
            m_itemQueue.clear();
        m_itemOp = {};
        RefreshInfo();
        ++m_world.revision;
    };
    try
    {
        switch (packet.GetOpcode())
        {
        case WIZ_ITEM_MOVE:
        {
            if (m_itemOp.kind != Kind::Move)
                return;
            bool ok = false;
            if (m_world.isKo1298)
                ok = r.get<uint8>() == 1; // 1298 (ingame.gd:19392): tek bayt sonuç
            else
            {
                if (r.get<uint8>() != 1)
                    return;
                ok = r.get<uint8>() != 0;
            }
            if (ok)
            {
                std::swap(At(m_state, m_itemOp.from, m_itemOp.fromIndex), At(m_state, m_itemOp.to, m_itemOp.toIndex));
                if (m_itemOp.autoEquip)
                    LOG_INFO("[{}] Otomatik eşya giyildi: {}", GetName(), m_itemOp.label);
            }
            else if (m_itemOp.autoEquip)
            {
                m_autoEquipFailUntil[m_itemOp.itemId] = SteadyMs() + 60000;
                LOG_WARN("[{}] Otomatik eşya giyilemedi (60 sn beklenecek): {}", GetName(), m_itemOp.label);
            }
            done(ok, m_itemOp.label);
            return;
        }
        case WIZ_WAREHOUSE:
        {
            const uint8 sub = r.get<uint8>();
            // 16: Inn menüsü (içeriksiz). Bankacıya tıklanınca (Banka düğmesi ya da sağ tık konuşma) gelir;
            // istemcinin "Depo" düğmesi gibi depo açma isteği gönderilir.
            if (sub == 16)
            {
                if ((m_npc.kind == "bank" || m_npc.kind == "talk") && m_npc.npcId)
                {
                    if (m_npc.kind == "talk")
                        m_progress.dialog = {};
                    m_npc.kind = "bank";
                    m_npc.open = false;
                    m_npc.waiting = true;
                    m_npc.waitUntil = SteadyMs() + kItemTimeoutMs;
                    m_npc.bankDirectAt = 0;
                    m_npc.lastResult = "banka açılıyor";
                    SendGame(MakeWarehouseOpenPacket(m_npc.npcId, m_world.isKo1298));
                    ++m_world.revision;
                }
                return;
            }
            const uint8 status = r.get<uint8>();
            if (sub == 1 && m_npc.waiting && m_npc.kind == "bank")
            {
                m_npc.waiting = false;
                m_npc.bankDirectAt = 0;
                const bool opened = m_world.isKo1298 ? (r.remaining() >= 4 + CharacterState::BankSlots * 8) : (status == 1);
                m_npc.open = opened;
                // 0 / 2: istemci metinleri 10411 / 10412 (depo kullanılamıyor / şifre)
                m_npc.lastResult = opened ? "banka açık"
                    : std::format("banka açılamadı ({})", status == 2 ? "depo şifresi gerekli" : status == 0 ? "sunucu reddetti" : std::to_string(status));
                LOG_INFO("[{}] Banka açılış yanıtı: durum {}", GetName(), status);
                ++m_world.revision;
                return;
            }
            if ((sub != 2 && sub != 3) || (m_itemOp.kind != Kind::BankItem && m_itemOp.kind != Kind::BankCoins) || sub != m_itemOp.sub)
                return;
            if (status == 1)
            {
                if (m_itemOp.kind == Kind::BankCoins)
                {
                    const int64_t amount = m_itemOp.count;
                    m_state.coins = uint32(std::max<int64_t>(0, int64_t(m_state.coins) + (sub == 2 ? -amount : amount)));
                    m_state.bankCoins = uint32(std::max<int64_t>(0, int64_t(m_state.bankCoins) + (sub == 2 ? amount : -amount)));
                }
                else
                {
                    ItemSlot& source = At(m_state, m_itemOp.from, m_itemOp.fromIndex);
                    ItemSlot& target = At(m_state, m_itemOp.to, m_itemOp.toIndex);
                    if (target.id != m_itemOp.itemId)
                        target = source, target.count = 0;
                    target.count = int16(target.count + m_itemOp.count);
                    source.count = int16(source.count - m_itemOp.count);
                    if (source.count <= 0 || !Stackable(m_itemOp.itemId, m_world.isKo1298))
                        source = {};
                }
            }
            done(status == 1, m_itemOp.label);
            return;
        }
        case WIZ_VIP_STORAGE:
        {
            const uint8 sub = r.get<uint8>();
            const uint8 status = r.get<uint8>();
            if (sub == 1 && m_npc.vipWaiting)
            {
                m_npc.vipWaiting = false;
                m_npc.lastResult = status == 1 ? "VIP depo açık" : "VIP depo açılamadı";
                ++m_world.revision;
                return;
            }
            if ((sub != 2 && sub != 3) || m_itemOp.kind != Kind::VipItem || sub != m_itemOp.sub)
                return;
            if (status == 1)
            {
                ItemSlot& source = At(m_state, m_itemOp.from, m_itemOp.fromIndex);
                ItemSlot& target = At(m_state, m_itemOp.to, m_itemOp.toIndex);
                if (target.id != m_itemOp.itemId)
                    target = source, target.count = 0;
                target.count = int16(target.count + m_itemOp.count);
                source.count = int16(source.count - m_itemOp.count);
                if (source.count <= 0 || !Stackable(m_itemOp.itemId, m_world.isKo1298))
                    source = {};
            }
            done(status == 1, m_itemOp.label);
            return;
        }
        case WIZ_TRADE_NPC:
        case WIZ_REPAIR_NPC:
            if (m_npc.waiting && (m_npc.kind == "shop" || m_npc.kind == "talk"))
            {
                if (m_npc.kind == "talk")
                {
                    // NPC ile konuşma dükkan / tamirci açtı
                    m_npc.kind = "shop";
                    m_progress.dialog = {};
                }
                m_npc.groupId = r.get<uint32>();
                m_npc.waiting = false;
                m_npc.open = true;
                const bool hasItems = !GameData::Get(m_world.isKo1298).ShopItems(m_npc.groupId, m_world.isKo1298).empty();
                m_npc.lastResult = hasItems ? "dükkan açık" : "dükkan açık (ürün listesi tabloda yok)";
                ++m_world.revision;
            }
            return;
        case WIZ_ITEM_TRADE:
        {
            if (m_itemOp.kind != Kind::ShopBuy && m_itemOp.kind != Kind::ShopSell)
                return;
            const uint8 status = r.get<uint8>();
            if (status != 1)
            {
                done(false, std::format("{} (dükkan kodu {})", m_itemOp.label, status == 0 && !r.empty() ? r.get<uint8>() : status));
                return;
            }
            m_state.coins = r.get<uint32>();
            if (m_itemOp.kind == Kind::ShopSell)
            {
                ItemSlot& slot = m_state.inventory[m_itemOp.fromIndex];
                slot.count = int16(slot.count - m_itemOp.count);
                if (slot.count <= 0 || !Stackable(slot.id, m_world.isKo1298))
                    slot = {};
            }
            else
            {
                ItemSlot& slot = m_state.inventory[m_itemOp.toIndex];
                if (slot.id != m_itemOp.itemId)
                    slot = ItemSlot{m_itemOp.itemId, int16(LookupItem(m_itemOp.itemId, m_world.isKo1298).maxDurability), 0};
                slot.count = int16(slot.count + m_itemOp.count);
            }
            done(true, m_itemOp.label);
            return;
        }
        case WIZ_ITEM_REPAIR:
        {
            if (m_itemOp.kind != Kind::Repair)
                return;
            const bool ok = r.get<uint8>() == 1;
            if (ok)
            {
                m_state.coins = r.get<uint32>();
                ItemSlot& item = At(m_state, m_itemOp.from, m_itemOp.fromIndex);
                item.durability = int16(LookupItem(item.id, m_world.isKo1298).maxDurability);
            }
            else
            {
                LOG_WARN("[{}] Tamir reddedildi: {} (npc={}, hedef={}, yuva={}[{}], item={}, noah={}, ham={})",
                    GetName(), m_itemOp.label, m_npc.npcId, m_world.target.id, m_itemOp.from, m_itemOp.fromIndex,
                    m_itemOp.itemId, m_state.coins, packet.ToHex());
            }
            done(ok, m_itemOp.label);
            return;
        }
        default:
            return;
        }
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] 0x{:02X} eşya yanıtı okunamadı: {} ({})", GetName(), packet.GetOpcode(), ex.what(), packet.ToHex());
    }
}

nlohmann::json PlayerCharacter::ItemsJson() const
{
    nlohmann::json npc = {{"kind", m_npc.kind}, {"npcId", m_npc.npcId}, {"open", m_npc.open}, {"waiting", m_npc.waiting},
        {"result", m_npc.lastResult}, {"busy", m_itemOp.kind != ItemOp::Kind::None || !m_itemQueue.empty()}};
    if (m_npc.kind == "shop" && m_npc.open)
    {
        npc["groupId"] = m_npc.groupId;
        auto items = nlohmann::json::array();
        const auto& gd = GameData::Get(m_world.isKo1298);
        if (m_world.isKo1298)
        {
            const auto shopItems = gd.ShopItems(m_npc.groupId, true);
            for (size_t i = 0; i < shopItems.size(); ++i)
            {
                const uint32 id = shopItems[i];
                const ItemMeta meta = LookupItem(id, true);
                items.push_back({{"id", id}, {"page", i / 24}, {"slot", i % 24}, {"name", meta.name}, {"price", meta.buyPrice},
                    {"stackable", meta.stackable}});
            }
        }
        else if (auto it = gd.shops.find(m_npc.groupId); it != gd.shops.end())
            for (size_t page = 0; page < it->second.size(); ++page)
                for (size_t slot = 0; slot < 24; ++slot)
                    if (const uint32 id = it->second[page][slot])
                    {
                        const ItemMeta meta = LookupItem(id, false);
                        items.push_back({{"id", id}, {"page", page}, {"slot", slot}, {"name", meta.name}, {"price", meta.buyPrice},
                            {"stackable", meta.stackable}});
                    }
        npc["items"] = std::move(items);
    }
    return {{"npc", std::move(npc)}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

namespace
{
void RequireIdle(bool busy)
{
    if (busy)
        throw std::runtime_error("Önceki eşya işleminin sonucu bekleniyor");
}
} // namespace

nlohmann::json PlayerCharacter::ActionItemMove(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::Move;
    op.from = args.value("from", std::string("inventory"));
    op.to = args.value("to", std::string("inventory"));
    static const std::map<std::pair<std::string, std::string>, uint8> directions = {
        {{"inventory", "equipment"}, 1}, {{"equipment", "inventory"}, 2}, {{"inventory", "inventory"}, 3},
        {{"equipment", "equipment"}, 4}, {{"inventory", "costume"}, 7}, {{"costume", "inventory"}, 8},
    };
    const auto dir = directions.find({op.from, op.to});
    if (dir == directions.end())
        throw std::runtime_error(std::format("Bu taşıma desteklenmiyor: {} -> {}", op.from, op.to));
    if (m_world.isKo1298 && (op.from == "costume" || op.to == "costume"))
        throw std::runtime_error("Kozmetik yuvaları 1298 sunucularında desteklenmiyor");
    op.direction = dir->second;
    op.fromIndex = RequireIndex(args, "fromSlot", op.from);
    op.toIndex = RequireIndex(args, "toSlot", op.to);
    if (op.from == op.to && op.fromIndex == op.toIndex)
        throw std::runtime_error("Kaynak ve hedef aynı");
    if (m_world.zone == 37 || m_world.zone == 38 || m_world.zone == 39 || m_world.zone == 76)
        throw std::runtime_error("Bu bölgede eşya taşınamaz");
    const ItemSlot& source = At(m_state, op.from, op.fromIndex);
    if (!source.id)
        throw std::runtime_error("Kaynak yuva boş");
    op.itemId = source.id;
    op.label = std::format("{} {} -> {} {}", op.from, op.fromIndex, op.to, op.toIndex);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionItemDelete(const nlohmann::json& args)
{
    const size_t slot = RequireIndex(args, "slot", "inventory");
    const ItemSlot& item = m_state.inventory[slot];
    if (!item.id)
        throw std::runtime_error("Yuva boş");
    if (m_lootRun.deleteItem)
        throw std::runtime_error("Önceki silme bekleniyor");
    m_lootRun.deleteItem = item.id;
    m_lootRun.deleteSlot = uint8(slot);
    SendGame(MakeItemRemovePacket(uint8(slot), item.id, m_world.isKo1298));
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionBankOpen(const nlohmann::json& args)
{
    const uint32 npcId = args.value("npcId", 0u);
    if (m_trip.active)
        throw std::runtime_error("Hizmet gezisi sürüyor");
    m_npc = {};
    m_npc.kind = "bank";
    m_npc.npcId = npcId;
    m_npc.lastResult = "bankacıya gidiyor";
    ApproachNpc(npcId, [this, npcId](std::string error) {
        if (!error.empty() || m_npc.npcId != npcId)
        {
            m_npc.lastResult = error;
            return;
        }
        // İstemci: Inn Hostess'e tıklama (NPC olayı) -> sunucu Inn menüsü (WIZ_WAREHOUSE 16) -> Depo -> [1][npc]
        const int64_t now = SteadyMs();
        if (m_world.isKo1298)
            SendGame(MakeTargetSelectPacket(int32(npcId), true, true));
        SendGame(MakeNpcOpenPacket(npcId, m_world.isKo1298));
        m_npc.waiting = true;
        m_npc.waitUntil = now + kItemTimeoutMs;
        m_npc.bankDirectAt = now + kBankDirectMs;
        m_npc.lastResult = "bankacıyla konuşuluyor";
        ++m_world.revision;
    });
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionBankDeposit(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "bank" || !m_npc.open || !m_state.bankKnown)
        throw std::runtime_error("Önce banka açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::BankItem;
    op.sub = 2;
    op.from = "inventory";
    op.to = "bank";
    op.fromIndex = RequireIndex(args, "slot", "inventory");
    const ItemSlot& source = m_state.inventory[op.fromIndex];
    if (!source.id)
        throw std::runtime_error("Yuva boş");
    if (source.flag || source.expiration)
        throw std::runtime_error("Kiralık / süreli eşya bankaya konamaz");
    op.itemId = source.id;
    op.count = Amount(args, source, m_world.isKo1298);
    // Bırakılan yuva uygun değilse (dolu, başka eşya, yığın sınırı) ilk uygun yer kullanılır
    op.toIndex = FitSlot(m_state.bank, args, "bankSlot", "bank", op.itemId, op.count, "Bankada yer yok", m_world.isKo1298);
    op.label = std::format("bankaya koy {} x{}", op.itemId, op.count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}, {"bankSlot", op.toIndex}};
}

nlohmann::json PlayerCharacter::ActionBankWithdraw(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "bank" || !m_npc.open || !m_state.bankKnown)
        throw std::runtime_error("Önce banka açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::BankItem;
    op.sub = 3;
    op.from = "bank";
    op.to = "inventory";
    op.fromIndex = RequireIndex(args, "bankSlot", "bank");
    const ItemSlot& source = m_state.bank[op.fromIndex];
    if (!source.id)
        throw std::runtime_error("Banka yuvası boş");
    op.itemId = source.id;
    op.count = Amount(args, source, m_world.isKo1298);
    op.toIndex = FitSlot(m_state.inventory, args, "slot", "inventory", op.itemId, op.count, "Envanterde yer yok", m_world.isKo1298);
    op.label = std::format("bankadan al {} x{}", op.itemId, op.count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}, {"slot", op.toIndex}};
}

nlohmann::json PlayerCharacter::ActionBankCoins(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "bank" || !m_npc.open || !m_state.bankKnown)
        throw std::runtime_error("Önce banka açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    const std::string mode = args.value("mode", std::string());
    const int64_t amount = args.value("amount", int64_t(0));
    if (mode != "deposit" && mode != "withdraw")
        throw std::runtime_error("mode deposit veya withdraw olmalı");
    const int64_t limit = mode == "deposit" ? m_state.coins : m_state.bankCoins;
    if (amount <= 0 || amount > limit)
        throw std::runtime_error(std::format("Miktar 1-{} olmalı", limit));
    ItemOp op;
    op.kind = Kind::BankCoins;
    op.sub = mode == "deposit" ? 2 : 3;
    op.count = uint32(amount);
    op.label = std::format("Noah {} {}", mode == "deposit" ? "yatır" : "çek", amount);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionVipOpen(const nlohmann::json&)
{
    if (m_world.isKo1298)
        throw std::runtime_error("VIP depo 1298 sunucularında desteklenmiyor");
    if (m_world.zone == 84 || m_world.zone == 85 || m_world.zone == 89 || m_world.zone == 45)
        throw std::runtime_error("Bu bölgede VIP depo kullanılamaz");
    Packet p(WIZ_VIP_STORAGE);
    p << uint8(1) << uint32(0);
    SendGame(p);
    m_npc.vipWaiting = true;
    m_npc.lastResult = "VIP depo açılıyor";
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionVipDeposit(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_world.isKo1298)
        throw std::runtime_error("VIP depo 1298 sunucularında desteklenmiyor");
    if (!m_state.vipKnown)
        throw std::runtime_error("Önce VIP depo açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::VipItem;
    op.sub = 2;
    op.from = "inventory";
    op.to = "vip";
    op.fromIndex = RequireIndex(args, "slot", "inventory");
    const ItemSlot& source = m_state.inventory[op.fromIndex];
    if (!source.id)
        throw std::runtime_error("Yuva boş");
    if (source.id % 1000000000u >= 900000000u)
        throw std::runtime_error("Bu eşya VIP depoya konamaz");
    op.itemId = source.id;
    op.count = Amount(args, source, m_world.isKo1298);
    const bool fits = args.contains("vipSlot") && [&] {
        const size_t index = RequireIndex(args, "vipSlot", "vip");
        const ItemSlot& t = m_state.vipStorage[index];
        return m_state.vipPageUnlocked[index / kVipPage]
            && (!t.id || (t.id == op.itemId && Stackable(op.itemId, m_world.isKo1298) && uint32(std::max<int>(0, t.count)) + op.count <= kStackLimit));
    }();
    if (fits)
        op.toIndex = RequireIndex(args, "vipSlot", "vip");
    else
    {
        // Yalnızca açık sayfalara yerleştirilir
        int place = -1;
        for (size_t page = 0; page < CharacterState::VipStoragePages && place < 0; ++page)
        {
            if (!m_state.vipPageUnlocked[page])
                continue;
            for (size_t i = page * kVipPage; i < (page + 1) * kVipPage && place < 0; ++i)
            {
                const auto& t = m_state.vipStorage[i];
                if ((Stackable(op.itemId, m_world.isKo1298) && t.id == op.itemId && uint32(std::max<int>(0, t.count)) + op.count <= kStackLimit) || !t.id)
                    place = int(i);
            }
        }
        if (place < 0)
            throw std::runtime_error("VIP depoda yer yok (açık sayfa gerekli)");
        op.toIndex = size_t(place);
    }
    if (!m_state.vipPageUnlocked[op.toIndex / kVipPage])
        throw std::runtime_error("Bu VIP sayfası kilitli");
    op.label = std::format("VIP'e koy {} x{}", op.itemId, op.count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}, {"vipSlot", op.toIndex}};
}

nlohmann::json PlayerCharacter::ActionVipWithdraw(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_world.isKo1298)
        throw std::runtime_error("VIP depo 1298 sunucularında desteklenmiyor");
    if (!m_state.vipKnown)
        throw std::runtime_error("Önce VIP depo açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::VipItem;
    op.sub = 3;
    op.from = "vip";
    op.to = "inventory";
    op.fromIndex = RequireIndex(args, "vipSlot", "vip");
    const ItemSlot& source = m_state.vipStorage[op.fromIndex];
    if (!source.id)
        throw std::runtime_error("VIP yuvası boş");
    op.itemId = source.id;
    op.count = Amount(args, source, m_world.isKo1298);
    op.toIndex = FitSlot(m_state.inventory, args, "slot", "inventory", op.itemId, op.count, "Envanterde yer yok", m_world.isKo1298);
    op.label = std::format("VIP'ten al {} x{}", op.itemId, op.count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}, {"slot", op.toIndex}};
}

nlohmann::json PlayerCharacter::ActionShopOpen(const nlohmann::json& args)
{
    const uint32 npcId = args.value("npcId", 0u);
    if (m_trip.active)
        throw std::runtime_error("Hizmet gezisi sürüyor");
    m_npc = {};
    m_npc.kind = "shop";
    m_npc.npcId = npcId;
    m_npc.lastResult = "NPC'ye gidiyor";
    ApproachNpc(npcId, [this, npcId](std::string error) {
        if (!error.empty() || m_npc.npcId != npcId)
        {
            m_npc.lastResult = error;
            return;
        }
        if (m_world.isKo1298)
            SendGame(MakeTargetSelectPacket(int32(npcId), true, true));
        SendGame(MakeNpcOpenPacket(npcId, m_world.isKo1298));
        m_npc.waiting = true;
        m_npc.waitUntil = SteadyMs() + kItemTimeoutMs;
        m_npc.lastResult = "dükkan açılıyor";
        ++m_world.revision;
    });
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionShopBuy(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "shop" || !m_npc.open)
        throw std::runtime_error("Önce dükkan açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::ShopBuy;
    op.itemId = args.value("itemId", 0u);
    if (!GameData::Get(m_world.isKo1298).FindShopSlot(m_npc.groupId, op.itemId))
        throw std::runtime_error("Bu ürün dükkanda yok");
    const ItemMeta meta = LookupItem(op.itemId, m_world.isKo1298);
    const int64_t count = meta.stackable ? args.value("count", int64_t(1)) : 1;
    if (count < 1 || count > 9999)
        throw std::runtime_error("Adet 1-9999 olmalı");
    if (meta.buyPrice * count > m_state.coins)
        throw std::runtime_error("Noah yetmiyor");
    op.count = uint32(count);
    const int place = PlaceIn(m_state.inventory, op.itemId, op.count, kStackLimit, m_world.isKo1298);
    if (place < 0)
        throw std::runtime_error("Envanterde yer yok");
    op.to = "inventory";
    op.toIndex = size_t(place);
    op.label = std::format("satın al {} x{}", meta.name, count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionShopSell(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "shop" || !m_npc.open)
        throw std::runtime_error("Önce dükkan açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None);
    ItemOp op;
    op.kind = Kind::ShopSell;
    op.from = "inventory";
    op.fromIndex = RequireIndex(args, "slot", "inventory");
    const ItemSlot& source = m_state.inventory[op.fromIndex];
    if (!source.id)
        throw std::runtime_error("Yuva boş");
    // Süreli (etkinlik) eşyalar satılabilir; yalnız kiralık / kilitli (flag) olanlar satılmaz
    if (source.flag)
        throw std::runtime_error("Kiralık / kilitli eşya satılamaz");
    op.itemId = source.id;
    op.count = Amount(args, source, m_world.isKo1298);
    op.label = std::format("sat {} x{}", LookupItem(op.itemId, m_world.isKo1298).name, op.count);
    m_itemOp = op;
    BeginItemOp(SteadyMs());
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionShopRepair(const nlohmann::json& args)
{
    using Kind = ItemOp::Kind;
    if (m_npc.kind != "shop" || !m_npc.open)
        throw std::runtime_error("Önce tamirci / dükkan NPC'si açılmalı");
    RequireIdle(m_itemOp.kind != Kind::None || !m_itemQueue.empty());
    auto add = [&](const std::string& store, size_t index) {
        const ItemSlot& item = At(m_state, store, index);
        const ItemMeta meta = item.id ? LookupItem(item.id, m_world.isKo1298) : ItemMeta{};
        if (!meta.known || meta.maxDurability <= 1 || meta.stackable || item.durability >= meta.maxDurability)
            return false;
        ItemOp op;
        op.kind = Kind::Repair;
        op.from = store;
        op.fromIndex = index;
        op.itemId = item.id;
        op.label = "tamir " + meta.name;
        m_itemQueue.push_back(op);
        return true;
    };
    if (args.value("all", false))
    {
        for (size_t i = 0; i < m_state.equipment.size(); ++i)
            add("equipment", i);
        if (args.value("includeInventory", false))
            for (size_t i = 0; i < m_state.inventory.size(); ++i)
                add("inventory", i);
    }
    else
    {
        const std::string store = args.value("storage", std::string("equipment"));
        if (store != "equipment" && store != "inventory")
            throw std::runtime_error("storage equipment veya inventory olmalı");
        if (!add(store, RequireIndex(args, "slot", store)))
            throw std::runtime_error("Bu eşyanın tamire ihtiyacı yok");
    }
    if (m_itemQueue.empty())
        throw std::runtime_error("Tamir gereken eşya yok");
    return {{"queued", m_itemQueue.size()}};
}

nlohmann::json PlayerCharacter::ActionNpcClose(const nlohmann::json&)
{
    m_npc = {};
    m_itemQueue.clear();
    ++m_world.revision;
    return {{"closed", true}};
}

// ------------------------------------------------------------------------------------------------
// Anvil / Eşya Yükseltme (WIZ_ITEM_UPGRADE 0x5B, 1298 uyumlu)
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::PushUpgradeLog(std::string line)
{
    m_upgrade.logs.push_back(std::move(line));
    while (m_upgrade.logs.size() > 30)
        m_upgrade.logs.pop_front();
}

nlohmann::json PlayerCharacter::UpgradeJson() const
{
    auto logs = nlohmann::json::array();
    for (const auto& l : m_upgrade.logs)
        logs.push_back(l);
    return {
        {"upgrade",
            {
                {"active", m_upgrade.active},
                {"npcId", m_upgrade.npcId},
                {"isAccessory", m_upgrade.isAccessory},
                {"repeat", m_upgrade.repeat},
                {"currentRep", m_upgrade.currentRep},
                {"itemIdx", m_upgrade.itemIdx},
                {"itemCount", m_upgrade.items.size()},
                {"succeeded", m_upgrade.succeeded},
                {"failed", m_upgrade.failed},
                {"status", m_upgrade.status},
                {"logs", std::move(logs)},
            }},
    };
}

nlohmann::json PlayerCharacter::ActionUpgradeStart(const nlohmann::json& args)
{
    if (m_upgrade.active)
        throw std::runtime_error("Yükseltme zaten çalışıyor");
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");

    uint16 npcId = uint16(std::clamp<int64_t>(args.value("npcId", int64_t(0)), 0, 65535));
    if (npcId == 0)
    {
        float bestDist = 1e9f;
        for (const auto& [id, npc] : m_world.npcs)
        {
            std::string lower = npc.name;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            if (lower.find("anvil") != std::string::npos)
            {
                const float d = Flat(m_world.pos, npc.pos);
                if (d < bestDist)
                {
                    bestDist = d;
                    npcId = uint16(id);
                }
            }
        }
        if (npcId == 0)
            throw std::runtime_error("Anvil NPC ID belirtilmeli veya çevrede Magic Anvil olmalı");
    }

    const bool isAccessory = args.value("isAccessory", false);
    const int repeat = std::clamp(args.value("repeat", 1), 1, 20);

    std::vector<UpgradeRun::Entry> materials;
    std::set<uint8> matSlotSet;
    std::set<uint32> matTemplates;
    if (args.contains("materialSlots") && args["materialSlots"].is_array())
    {
        for (const auto& v : args["materialSlots"])
        {
            if (!v.is_number_integer())
                continue;
            const int64_t s = v.get<int64_t>();
            if (s < 0 || size_t(s) >= CharacterState::InventorySlots)
                continue;
            const uint8 slot = uint8(s);
            if (!matSlotSet.insert(slot).second)
                continue;
            const ItemSlot& inv = m_state.inventory[slot];
            if (inv.id == 0)
                continue;
            materials.push_back({slot, inv.id});
            matTemplates.insert(inv.id / 1000);
            if (materials.size() >= 9)
                break;
        }
    }
    if (materials.empty())
        throw std::runtime_error("En az 1 geçerli materyal yuvası (materialSlots) seçilmeli");

    std::vector<UpgradeRun::Entry> items;
    std::set<uint8> itemSlotSet;
    if (args.contains("itemSlots") && args["itemSlots"].is_array())
    {
        for (const auto& v : args["itemSlots"])
        {
            if (!v.is_number_integer())
                continue;
            const int64_t s = v.get<int64_t>();
            if (s < 0 || size_t(s) >= CharacterState::InventorySlots)
                continue;
            const uint8 slot = uint8(s);
            if (matSlotSet.count(slot) || !itemSlotSet.insert(slot).second)
                continue;
            const ItemSlot& inv = m_state.inventory[slot];
            if (inv.id == 0 || matTemplates.count(inv.id / 1000))
                continue;
            items.push_back({slot, inv.id});
        }
    }
    if (items.empty())
        throw std::runtime_error("En az 1 geçerli yükseltilecek eşya yuvası (itemSlots) seçilmeli");

    m_upgrade = {};
    m_upgrade.active = true;
    m_upgrade.npcId = npcId;
    m_upgrade.isAccessory = isAccessory;
    m_upgrade.repeat = repeat;
    m_upgrade.items = std::move(items);
    m_upgrade.materials = std::move(materials);
    m_upgrade.nextAt = SteadyMs() + 400;
    m_upgrade.status = std::format("başladı ({} eşya, {}x)", m_upgrade.items.size(), repeat);
    PushUpgradeLog(std::format("Başladı: NPC={}, {} eşya, {} materyal, {}x tekrar{}", npcId, m_upgrade.items.size(), m_upgrade.materials.size(), repeat,
        isAccessory ? " (takı)" : ""));
    LOG_INFO("[{}] Anvil yükseltme başladı: NPC={}, {} eşya, {}x", GetName(), npcId, m_upgrade.items.size(), repeat);
    ++m_world.revision;
    return UpgradeJson()["upgrade"];
}

nlohmann::json PlayerCharacter::ActionUpgradeStop(const nlohmann::json&)
{
    const bool wasActive = m_upgrade.active;
    m_upgrade.active = false;
    m_upgrade.waiting = false;
    m_upgrade.status = "durduruldu";
    if (wasActive)
    {
        PushUpgradeLog("Kullanıcı tarafından durduruldu.");
        LOG_INFO("[{}] Anvil yükseltme durduruldu", GetName());
    }
    ++m_world.revision;
    return {{"stopped", wasActive}};
}

void PlayerCharacter::TickUpgrade(int64_t now)
{
    if (!m_upgrade.active)
        return;
    if (m_world.dead)
    {
        m_upgrade.active = false;
        m_upgrade.waiting = false;
        m_upgrade.status = "karakter öldü";
        PushUpgradeLog("Karakter öldüğü için durduruldu.");
        ++m_world.revision;
        return;
    }
    if (m_upgrade.waiting)
    {
        if (now >= m_upgrade.waitUntil)
        {
            m_upgrade.waiting = false;
            m_upgrade.nextAt = now + 1000;
            m_upgrade.status = "zaman aşımı, tekrar deneniyor";
            PushUpgradeLog("Sunucu yanıtı zaman aşımına uğradı, tekrar deneniyor...");
            ++m_world.revision;
        }
        return;
    }
    if (now < m_upgrade.nextAt)
        return;

    while (m_upgrade.itemIdx < m_upgrade.items.size())
    {
        auto& entry = m_upgrade.items[m_upgrade.itemIdx];
        const uint32 realId = m_state.inventory[entry.slot].id;
        if (realId > 0)
            entry.itemId = realId;
        if (entry.itemId > 0 && m_state.inventory[entry.slot].id > 0)
            break;
        ++m_upgrade.itemIdx;
        m_upgrade.currentRep = 0;
    }

    if (m_upgrade.itemIdx >= m_upgrade.items.size())
    {
        m_upgrade.active = false;
        m_upgrade.status = std::format("tamamlandı ({} başarılı, {} başarısız)", m_upgrade.succeeded, m_upgrade.failed);
        PushUpgradeLog(std::format("Tamamlandı: {} başarılı, {} başarısız.", m_upgrade.succeeded, m_upgrade.failed));
        LOG_INFO("[{}] Anvil yükseltme tamamlandı: {} başarılı, {} başarısız", GetName(), m_upgrade.succeeded, m_upgrade.failed);
        ++m_world.revision;
        return;
    }

    // Geçerli materyalleri envanterden oku ve ID'ye göre azalan sırala (1298 protokolü)
    std::vector<uint32> validMatIds;
    for (const auto& mat : m_upgrade.materials)
    {
        const ItemSlot& inv = m_state.inventory[mat.slot];
        if (inv.id > 0 && inv.count > 0)
            validMatIds.push_back(inv.id);
    }
    if (validMatIds.empty())
    {
        m_upgrade.active = false;
        m_upgrade.status = "materyal tükendi";
        PushUpgradeLog("Materyal tükendi, durduruldu.");
        LOG_WARN("[{}] Anvil yükseltme durduruldu: materyal tükendi", GetName());
        ++m_world.revision;
        return;
    }
    std::sort(validMatIds.begin(), validMatIds.end(), std::greater<uint32>());

    const auto& entry = m_upgrade.items[m_upgrade.itemIdx];
    Packet pkt(WIZ_ITEM_UPGRADE);
    pkt << uint8(m_upgrade.isAccessory ? 3 : 2) << m_upgrade.npcId << entry.itemId << entry.slot;
    for (size_t k = 0; k < 9; ++k)
    {
        if (k < validMatIds.size())
            pkt << validMatIds[k] << uint8(k);
        else
            pkt << uint32(0) << uint8(255);
    }

    SendGame(pkt);
    m_upgrade.waiting = true;
    m_upgrade.waitUntil = now + 15000;
    const ItemMeta meta = LookupItem(entry.itemId, m_world.isKo1298);
    m_upgrade.status = std::format("yuva {} ({}) {}/{}", entry.slot, meta.name, m_upgrade.currentRep + 1, m_upgrade.repeat);
    ++m_world.revision;
}

void PlayerCharacter::RecvUpgrade(Packet& packet)
{
    PacketReader r(packet);
    if (r.remaining() < 1)
        return;
    const uint8 subTip = r.get<uint8>();
    if (subTip == 1)
    {
        if (r.remaining() >= 2)
            (void)r.get<uint16>();
        return;
    }
    if (subTip != 2 && subTip != 3)
        return;
    if (r.remaining() < 6)
        return;

    const int8 result = r.get<int8>();
    const uint32 itemId = r.get<uint32>();
    const int8 itemPos = r.get<int8>();
    // 9 materyal yuvasını tüket (bilgi amaçlı)
    for (int k = 0; k < 9 && r.remaining() >= 5; ++k)
    {
        (void)r.get<uint32>();
        (void)r.get<int8>();
    }

    if (!m_upgrade.active || !m_upgrade.waiting)
        return;

    const int64_t now = SteadyMs();
    m_upgrade.waiting = false;
    const uint8 curSlot = m_upgrade.itemIdx < m_upgrade.items.size() ? m_upgrade.items[m_upgrade.itemIdx].slot : 0;

    if (result == 1)
    {
        ++m_upgrade.succeeded;
        if (itemId > 0 && itemPos >= 0 && size_t(itemPos) < CharacterState::InventorySlots)
        {
            m_state.inventory[size_t(itemPos)].id = itemId;
            if (m_upgrade.itemIdx < m_upgrade.items.size())
                m_upgrade.items[m_upgrade.itemIdx].itemId = itemId;
        }
        ++m_upgrade.currentRep;
        const ItemMeta meta = LookupItem(itemId, m_world.isKo1298);
        PushUpgradeLog(std::format("✓ Yuva {} başarılı -> {} ({}) [{}/{}]", curSlot, meta.name, itemId, m_upgrade.currentRep, m_upgrade.repeat));
        LOG_INFO("[{}] Anvil BAŞARILI: yuva {} -> {} ({})", GetName(), curSlot, meta.name, itemId);
        if (m_upgrade.currentRep >= m_upgrade.repeat)
        {
            ++m_upgrade.itemIdx;
            m_upgrade.currentRep = 0;
        }
        m_upgrade.nextAt = now + 1000;
    }
    else if (result == 2)
    {
        m_upgrade.status = "sunucu meşgul, bekleniyor";
        PushUpgradeLog("Sunucu meşgul (result=2), 2 sn sonra tekrar deneniyor...");
        m_upgrade.nextAt = now + 2000;
    }
    else
    {
        ++m_upgrade.failed;
        PushUpgradeLog(std::format("✗ Yuva {} başarısız (kod={})", curSlot, int(result)));
        LOG_INFO("[{}] Anvil BAŞARISIZ: yuva {} (kod={})", GetName(), curSlot, int(result));
        ++m_upgrade.itemIdx;
        m_upgrade.currentRep = 0;
        m_upgrade.nextAt = now + 1000;
    }
    ++m_world.revision;
}
