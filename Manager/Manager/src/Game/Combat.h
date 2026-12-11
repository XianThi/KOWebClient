#pragma once

#include "Data/GameData.h"
#include "Game/CharacterState.h"
#include "Game/WorldState.h"

#include <array>
#include <optional>
#include <string>
#include <vector>

// Savaş paketleri: skill kullanımı (WIZ_MAGIC_PROCESS), normal vuruş (WIZ_ATTACK) ve hedef kuralları.
// Eski ManagerApp SkillExecution / AutomationController'dan aktarıldı.
//
// WIZ_MAGIC_PROCESS [aşama u8][skill u32][kullanan i32][hedef i32][6 x i32 veri][i32 0][süre u16][i32 0]
//   aşama 1: büyü başlar (cast_time > 0), 2: mermi çıkar, 3: etki, 4: başarısız, 5: buff bitti (sunucu)

Packet MakeMagicPacket(uint8 phase, uint32 skill, int32 caster, int32 target, const std::array<int32, 6>& data, uint16 castTime = 0, bool isKo1298 = false);

// Skill'in hedef kuralı (iTarget)
enum class SkillTargetRule : uint8_t
{
    Unsupported,
    Self,       // kendisi
    Friendly,   // dost (hedef yoksa kendisi)
    Party,      // parti üyesi (hedef yoksa kendisi)
    Hostile,    // düşman (yaratık / karşı ulus)
    SelfArea,   // kendi çevresi (AoE)
    GroundArea, // yere atılan (AoE)
    AnyActor,
};
SkillTargetRule ClassifySkillTarget(int iTarget);

// Skill açık mı: kimliğin yüzler basamağı ağaçtır (0 temel: karakter seviyesi; 5-8: o ağaca dağıtılmış puan >= iNeedLevel)
bool SkillUnlocked(const CharacterState& self, const SkillRow& skill);
// Skill şu an neden kullanılamaz (boş: kullanılabilir): açılmamış, silah türü, tüketilen malzeme (ok vb.), MP.
// Eski istemci kuralı (0x0089EDF1): gereken kategori sağ veya sol eldeki eşyanın türü / 10 ile eşleşmeli ve
// ellerden biri tanınan bir silah olmalı; 9 ve 254 silah koşulunu atlar.
std::string SkillBlocker(const CharacterState& self, const SkillRow& skill);

struct SkillCast
{
    std::vector<Packet> immediate; // hemen gönderilecekler
    std::optional<Packet> completion; // büyü süresi bitince gönderilecek (aşama 3 veya mermi aşama 2)
    std::vector<Packet> impacts;      // mermi çarpınca (aşama 3 + 1298 çoklu ok / KILLFLYING temizleme)
    int arrowCount = 1;               // 1298 okçu çoklu ok (555: 5 ok, 515: 3 ok)
    double castSeconds = 0;
    double reuseSeconds = 0;          // bir sonraki kullanım (büyü süresi - 0.3 + recast)
};

// aim: yere/çevreye atılan skill'lerde hedef nokta (metre)
SkillCast BuildSkillCast(const SkillRow& skill, int32 caster, int32 target, const Position& aim, int32 projectileToken, bool isKo1298 = false);

// Normal vuruş: WIZ_ATTACK [1][1][hedef u32/i16][gecikme u16/i16][yüzey uzaklığı i16]...
Packet MakeBasicAttackPacket(uint32 target, float interval, float centerDistance, float selfSize, float targetSize, uint16 ssid, bool isKo1298 = false);
// Silah menzili (metre): (gövde boyları) / 2 + menzil / 10; bazı bölgelerde ve silahsızken 2 m
float BasicAttackRange(uint16 zone, int weaponRange, float selfSize, float targetSize, uint16 ssid, bool unarmed);
// Okçu sınıfları yay takılıyken normal vuruş yerine Archery skill'i kullanır (0: normal vuruş)
uint32 ArcherySkill(int16 classId, uint16 zone, int rightKind, int leftKind);
