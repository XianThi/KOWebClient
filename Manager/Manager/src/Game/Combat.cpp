#include "Game/Combat.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace
{
// Genel gönderici: koordinatlar kırpılıp işaretli kelimeye indirgenir (cvttss2si + cwde)
std::array<int32, 3> Coordinates(const Position& p)
{
    std::array<int32, 3> out{};
    const float values[3] = {p.x, p.y, p.z};
    for (int n = 0; n < 3; ++n)
    {
        if (!std::isfinite(values[n]) || values[n] < -32768.f || values[n] > 32767.f)
            throw std::runtime_error("Skill konumu aralık dışında");
        out[n] = int16(int32(values[n]));
    }
    return out;
}

// Aşama 1/3 genel paketi: hedefli skill'de veri boştur (110774/210774 hariç); 1. tür (vuruş) etkisinde 1,1,0
Packet General(uint8 phase, const SkillRow& skill, int32 caster, int32 target, const Position& aim, uint16 castTime = 0, bool isKo1298 = false)
{
    const auto p = Coordinates(aim);
    std::array<int32, 6> data{p[0], p[1], p[2], 0, 0, 0};
    if (target >= 0 && skill.id != 110774 && skill.id != 210774)
        data = {};
    if (phase == 3 && skill.HasType(1))
        data = {1, 1, 0, 0, 0, 0};
    return MakeMagicPacket(phase, skill.id, caster, target, data, castTime, isKo1298);
}

// Kendi karakterin büyü tamamlama paketi: mermili ise aşama 2, değilse 3
Packet Completion(const SkillRow& skill, int32 caster, int32 target, const Position& aim, int32 token, bool isKo1298 = false)
{
    const auto xyz = Coordinates(aim);
    const bool flying = skill.flyingFx != 0;
    std::array<int32, 6> data{};
    if (skill.HasType(1))
    {
        data[0] = 1;
        data[1] = 1;
        data[2] = 0;
    }
    else
    {
        data[0] = xyz[0];
        data[1] = xyz[1];
        data[2] = xyz[2];
    }
    if (flying && skill.HasType(2))
    {
        data[3] = -105;
        data[4] = token;
    }
    else if (flying)
        data[3] = token;

    if (isKo1298)
        return MakeMagicPacket(uint8(flying ? 2 : 3), skill.id, caster, target, data, 0, true);

    Packet packet(WIZ_MAGIC_PROCESS);
    packet << uint8(flying ? 2 : 3) << skill.id << caster << target;
    for (int32 v : data)
        packet << v;
    return packet;
}
} // namespace

Packet MakeMagicPacket(uint8 phase, uint32 skill, int32 caster, int32 target, const std::array<int32, 6>& data, uint16 castTime, bool isKo1298)
{
    Packet p(WIZ_MAGIC_PROCESS);
    if (isKo1298)
    {
        // 1298 (KnightOnline-Godot ingame.gd:16362): [aşama u8][skill u32][kullanan i16][hedef i16][6 x i16 veri] (21 bayt)
        p << phase << skill << int16(caster) << int16(target);
        for (int32 v : data)
            p << int16(v);
        return p;
    }
    p << phase << skill << caster << target;
    for (int32 v : data)
        p << v;
    p << int32(0) << castTime << int32(0);
    return p;
}

SkillTargetRule ClassifySkillTarget(int target)
{
    switch (target)
    {
    case 1: case 31: case 32: case 35:
        return SkillTargetRule::Self;
    case 2: case 3: case 36:
        return SkillTargetRule::Friendly;
    case 4:
        return SkillTargetRule::Party;
    case 7:
        return SkillTargetRule::Hostile;
    case 6: case 13: case 15: case 27: case 37:
        return SkillTargetRule::SelfArea;
    case 10: case 11: case 12: case 16:
        return SkillTargetRule::GroundArea;
    case 8: case 14:
        return SkillTargetRule::AnyActor;
    default:
        return SkillTargetRule::Unsupported;
    }
}

SkillCast BuildSkillCast(const SkillRow& skill, int32 caster, int32 target, const Position& aim, int32 token, bool isKo1298)
{
    if (caster < 0 || target < -1 || token < 0)
        throw std::runtime_error("Geçersiz skill hedefi");
    if (skill.castTime < 0 || skill.castTime > 60000 || skill.recastTime < 0)
        throw std::runtime_error("Geçersiz skill süresi");
    SkillCast cast;
    cast.castSeconds = skill.castTime / 10.0;
    double windup = cast.castSeconds;
    if (windup > 0.3)
        windup -= 0.3;
    cast.reuseSeconds = windup + skill.recastTime / 10.0;
    const bool flying = skill.flyingFx != 0;
    if (skill.castTime > 0)
    {
        cast.immediate.push_back(General(1, skill, caster, target, aim, uint16(skill.castTime), isKo1298));
        const bool keepAim = target < 0 || flying || skill.id == 110774 || skill.id == 210774;
        cast.completion = Completion(skill, caster, target, keepAim ? aim : Position{}, token, isKo1298);
    }
    else if (flying)
        cast.immediate.push_back(Completion(skill, caster, target, aim, token, isKo1298));
    else
        cast.immediate.push_back(General(3, skill, caster, target, aim, 0, isKo1298));
    if (flying)
    {
        // 1298 okçu çoklu ok: Arrow Shower (555 -> 5 ok), Multiple Shot (515 -> 3 ok)
        const uint32 suffix = skill.id % 1000;
        const uint32 cls = (skill.id / 1000) % 100;
        const bool isRogue = (cls == 2 || cls == 7 || cls == 8);
        const int arrows = (isKo1298 && isRogue) ? (suffix == 555 ? 5 : (suffix == 515 ? 3 : 1)) : 1;
        cast.arrowCount = arrows;
        const auto xyz = Coordinates(aim);
        for (int k = 0; k < arrows; ++k)
        {
            std::array<int32, 6> data{};
            if (target < 0)
                data = {xyz[0], xyz[1], xyz[2], 0, 0, 0};
            data[3] = token + k;
            cast.impacts.push_back(MakeMagicPacket(3, skill.id, caster, target, data, 0, isKo1298));
            if (isKo1298)
            {
                // 1298: mermi iniş temizleme paketi (-101 = SKILLMAGIC_FAIL_KILLFLYING)
                std::array<int32, 6> clean{xyz[0], xyz[1], xyz[2], -101, token + k, 0};
                cast.impacts.push_back(MakeMagicPacket(4, skill.id, caster, target, clean, 0, true));
            }
        }
    }
    return cast;
}

float BasicAttackRange(uint16 zone, int range, float selfSize, float targetSize, uint16 ssid, bool unarmed)
{
    if (zone == 85 || zone == 29 || zone == 89 || zone == 45 || unarmed)
        return 2.f;
    return (selfSize + targetSize) / (ssid == 6200 ? 6.f : 2.f) + float(std::clamp(range, 0, 32767)) / 10.f;
}

Packet MakeBasicAttackPacket(uint32 target, float interval, float centerDistance, float selfSize, float targetSize, uint16 ssid, bool isKo1298)
{
    if (!target || !std::isfinite(interval) || interval <= 0 || interval > 655.f || !std::isfinite(centerDistance) || centerDistance < 0)
        throw std::runtime_error("Geçersiz normal vuruş");
    const float surface = centerDistance - (selfSize + targetSize) / (ssid == 6200 ? 6.f : 2.f);
    const int32 delay = int32((interval + .1f) * 100.f);
    const int32 distance = std::clamp(int32(surface * 10.f), int32(std::numeric_limits<int16>::min()), int32(std::numeric_limits<int16>::max()));
    if (delay < 0 || delay > 65535)
        throw std::runtime_error("Normal vuruş gecikmesi aralık dışında");
    Packet packet(WIZ_ATTACK);
    if (isKo1298)
    {
        // 1298 (KnightOnline-Godot ingame.gd:6685): [1][1][hedef i16][gecikme i16][uzaklık i16] (8 bayt)
        packet << uint8(1) << uint8(1) << int16(target) << int16(std::min<int32>(delay, 32767)) << int16(distance);
        return packet;
    }
    packet << uint8(1) << uint8(1) << target << uint16(delay) << int16(distance) << uint8(0) << uint8(0);
    return packet;
}

uint32 ArcherySkill(int16 classId, uint16 zone, int rightKind, int leftKind)
{
    if (zone == 850 || zone == 890 || zone == 450 || zone == 570 || zone == 580 || zone == 590 || zone == 600)
        return 0;
    if (leftKind != 70 && leftKind != 80 && rightKind != 71)
        return 0;
    if (zone == 370 || zone == 380 || zone == 390 || zone == 760)
        return 490356;
    switch (classId)
    {
    case 102: case 107: case 108: case 202: case 207: case 208:
        return uint32(classId) * 1000 + 3;
    default:
        return 0;
    }
}

bool SkillUnlocked(const CharacterState& self, const SkillRow& skill)
{
    const uint32 tree = skill.id % 1000 / 100;
    if (tree >= 5 && tree <= 8)
        return self.skillPoints[tree] >= skill.needLevel;
    return self.level >= skill.needLevel;
}

namespace
{
bool RecognizedWeapon(int kind)
{
    switch (kind)
    {
    case 11: case 12: case 21: case 22: case 31: case 32: case 41: case 42: case 43: case 51: case 52: case 61:
    case 62: case 63: case 70: case 71: case 80: case 110: case 130: case 140: case 181:
        return true;
    default:
        return false;
    }
}

int WeaponCategory(int kind)
{
    return kind == 140 ? 1 : kind / 10;
}
} // namespace

std::string SkillBlocker(const CharacterState& self, const SkillRow& skill)
{
    // Tüm engeller birlikte bildirilir: "Açılmamış + Silah türü uygun değil + Yeterli MP yok"
    std::string reasons;
    auto add = [&](const std::string& reason) { reasons += (reasons.empty() ? "" : " + ") + reason; };
    if (!SkillUnlocked(self, skill))
        add("Açılmamış");
    const int required = skill.requiredWeapon;
    // Eşya kullanım skill'leri (iksir, parşömen) silah istemez: tükettikleri eşyanın kendi skill'idir
    const auto& data = GameData::Get(self.isKo1298);
    const SkillRow* itemSkill = skill.consumedItem ? data.ItemSkill(skill.consumedItem) : nullptr;
    const bool itemUse = itemSkill && itemSkill->id == skill.id;
    if (!itemUse && required != 9 && required != 254)
    {
        const ItemBasicRow* right = self.equipment[6].id ? data.FindItemBasic(self.equipment[6].id) : nullptr;
        const ItemBasicRow* left = self.equipment[8].id ? data.FindItemBasic(self.equipment[8].id) : nullptr;
        const int rightKind = right ? right->kind : -1, leftKind = left ? left->kind : -1;
        if (!RecognizedWeapon(rightKind) && !RecognizedWeapon(leftKind))
            add("Silah takılı değil");
        else if (required != 0 && (rightKind < 0 || WeaponCategory(rightKind) != required) && (leftKind < 0 || WeaponCategory(leftKind) != required))
            add("Silah türü uygun değil");
    }
    if (skill.consumedItem)
    {
        const bool owned = std::any_of(self.inventory.begin(), self.inventory.end(),
            [&](const ItemSlot& s) { return s.id == skill.consumedItem && s.count > 0; });
        if (!owned)
        {
            const ItemBasicRow* item = data.FindItemBasic(skill.consumedItem);
            add("Kullanılacak eşya yok" + (item ? " (" + item->name + ")" : std::string()));
        }
    }
    if (self.mp < skill.exhaustMp)
        add("Yeterli MP yok");
    if (skill.exhaustHp > 0 && self.hp <= skill.exhaustHp)
        add("Yeterli HP yok");
    return reasons;
}
