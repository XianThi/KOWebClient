#include "Game/CharacterCreation.h"
#include "Data/GameData.h"

#include <algorithm>
#include <array>
#include <format>

using nlohmann::json;

const json& CharacterCreationMetadata()
{
    return GameData::Get().characterCreation;
}

bool IsLoginNationResult(uint8 result)
{
    return result <= 2;
}

static std::string MetadataText(unsigned id, const std::string& fallback)
{
    return GameData::Get().Text(id, fallback);
}

std::string CreationErrorText(unsigned status, const std::string& fallback)
{
    // CGameProcIntroChrSelect::007CDAF0 (status 12 dahil)
    const auto& ids = CharacterCreationMetadata()["createErrorTextIds"];
    const std::string key = std::to_string(status);
    return ids.contains(key) ? MetadataText(ids[key].get<unsigned>(), fallback) : fallback;
}

std::string NationErrorText(uint8 status)
{
    return status == 3 ? MetadataText(0x780, "Ulus seçimi kabul edilmedi")
                       : std::format("Ulus seçimi kabul edilmedi ({})", status);
}

static bool IsValid1298Choice(unsigned nation, unsigned race, unsigned classId)
{
    // KnightOnline-Godot 1299 new_character.json (14 geçerli kombinasyon; Puri Tuarek Mage ve Porutu yok)
    if (nation == 1)
        return (race == 1 && classId == 101)
            || (race == 2 && (classId == 102 || classId == 104))
            || (race == 3 && classId == 103)
            || (race == 4 && classId == 104);
    if (nation == 2)
        return (race == 11 && classId == 201)
            || ((race == 12 || race == 13) && (classId == 201 || classId == 202 || classId == 203 || classId == 204));
    return false;
}

json CharacterCreationState::ToJson(bool isKo1298) const
{
    const auto& metadata = CharacterCreationMetadata();
    json choices = json::array();
    for (const auto& row : metadata["choices"])
    {
        const unsigned rNation = row.value("nation", 0u);
        const unsigned rRace = row.value("race", 0u);
        const unsigned rClass = row.value("classId", 0u);
        if (rNation != nation)
            continue;
        if (isKo1298 && !IsValid1298Choice(rNation, rRace, rClass))
            continue;
        json entry = row;
        if (isKo1298)
        {
            // 1298/1299 KoCharacterCreateUi: MAX_FACE = 3 (0..3), MAX_HAIR = 2 (0..2)
            entry["face"] = {{"min", 0}, {"max", 3}, {"default", 0}};
            entry["hairStyle"] = {{"min", 0}, {"max", 2}, {"default", 0}};
            entry["defaultHair"] = 0;
        }
        choices.push_back(std::move(entry));
    }
    return {
        {"nation", nation},
        {"pending", pending},
        {"result", result},
        {"choices", std::move(choices)},
        {"attributeOrder", metadata["attributeOrder"]},
        {"slotCount", isKo1298 ? 3 : metadata.value("slotCount", 4)},
        {"nameMaxBytes", metadata.value("nameMaxBytes", 20)},
    };
}

Packet MakeSelectNationPacket(uint8 nation)
{
    if (nation != 1 && nation != 2)
        throw CreationError(0, "Karus veya El Morad seçin");
    Packet packet(WIZ_SEL_NATION);
    packet << nation;
    return packet;
}

static unsigned Integer(const json& data, const char* key, uint64 maximum)
{
    if (!data.contains(key) || !data[key].is_number_integer())
        throw CreationError(0, std::string("Eksik alan: ") + key);
    const auto value = data[key].get<int64>();
    if (value < 0 || static_cast<uint64>(value) > maximum)
        throw CreationError(0, std::string("Geçersiz alan: ") + key);
    return static_cast<unsigned>(value);
}

Packet MakeNewCharacterPacket(const json& payload, uint8 nation, const std::vector<CharacterSlot>& slots, bool isKo1298)
{
    if (nation != 1 && nation != 2)
        throw CreationError(0, "Karakter oluşturmadan önce ulus seçin");
    if (!GameData::Get().loaded)
        throw CreationError(0, "Oyun verisi (Data.db) yüklenemedi");

    const unsigned slot = Integer(payload, "slot", isKo1298 ? 2 : 3);
    for (const auto& c : slots)
        if (c.slot == static_cast<int>(slot) && !c.name.empty())
            throw CreationError(1, "Karakter slotu dolu");

    if (!payload.contains("name") || !payload["name"].is_string() || payload["name"].get<std::string>().empty())
        throw CreationError(6, "Karakter adı girin");
    const std::string name = payload["name"].get<std::string>();
    if (name.size() > 20 || !std::all_of(name.begin(), name.end(), [](unsigned char c) {
            return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        }))
        throw CreationError(12, "Yalnızca harf ve rakam, en fazla 20 karakter");

    const unsigned race = Integer(payload, "race", UINT8_MAX);
    const unsigned classId = Integer(payload, "classId", UINT16_MAX);
    if (isKo1298 && !IsValid1298Choice(nation, race, classId))
        throw CreationError(2, "Irk ve sınıf seçilen ulusa uymuyor (1299)");
    const json* row = nullptr;
    for (const auto& r : CharacterCreationMetadata()["choices"])
        if (r.value("nation", 0u) == nation && r.value("race", 0u) == race && r.value("classId", 0u) == classId)
            row = &r;
    if (!row)
        throw CreationError(2, "Irk ve sınıf seçilen ulusa uymuyor");

    const unsigned face = Integer(payload, "face", UINT8_MAX);
    const unsigned hair = Integer(payload, "hair", UINT32_MAX);
    const unsigned style = (isKo1298 && hair <= UINT8_MAX) ? hair : (hair >> 24);
    const unsigned faceMin = isKo1298 ? 0u : (*row)["face"].value("min", 0u);
    const unsigned faceMax = isKo1298 ? 3u : (*row)["face"].value("max", 0u);
    const unsigned hairMin = isKo1298 ? 0u : (*row)["hairStyle"].value("min", 0u);
    const unsigned hairMax = isKo1298 ? 2u : (*row)["hairStyle"].value("max", 0u);
    if (face < faceMin || face > faceMax || style < hairMin || style > hairMax)
        throw CreationError(0, "Görünüm ırkın sınırları dışında");

    if (!payload.contains("attributes") || !payload["attributes"].is_array() || payload["attributes"].size() != 5)
        throw CreationError(0, "Tam olarak 5 stat gerekli");
    std::array<uint8, 5> attributes{};
    unsigned allocated = 0;
    for (size_t i = 0; i < attributes.size(); ++i)
    {
        const auto& value = payload["attributes"][i];
        if (!value.is_number_integer() || value.get<int64>() < 0 || value.get<int64>() > UINT8_MAX)
            throw CreationError(0, "Stat değeri geçersiz");
        const unsigned attribute = value.get<unsigned>();
        const unsigned minimum = (*row)["minimumAttributes"][i].get<unsigned>();
        if (attribute < minimum)
            throw CreationError(0, "Stat ırk/sınıf minimumunun altında");
        allocated += attribute - minimum;
        attributes[i] = static_cast<uint8>(attribute);
    }
    if (allocated != row->value("bonusPoints", 0u))
        throw CreationError(10, std::format("{} bonus puanın tamamı dağıtılmalı", row->value("bonusPoints", 0u)));

    // Native yazıcı (exe VA 007CDD60/007CDE50-007CE086)
    Packet packet(WIZ_NEW_CHAR);
    packet << static_cast<uint8>(slot) << static_cast<uint16>(name.size());
    packet.append(name.data(), name.size());
    if (isKo1298)
    {
        const uint8 hair1298 = hair <= UINT8_MAX ? static_cast<uint8>(hair) : static_cast<uint8>(style);
        packet << static_cast<uint8>(race) << static_cast<int16>(classId) << static_cast<uint8>(face) << hair1298;
    }
    else
        packet << static_cast<uint8>(race) << static_cast<uint16>(classId) << static_cast<uint8>(face) << static_cast<uint32>(hair);
    for (uint8 value : attributes)
        packet << value;
    return packet;
}
