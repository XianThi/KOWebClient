#include "Game/CharacterInfo.h"

using nlohmann::json;

namespace
{
json ItemJson(const ItemInfo& item)
{
    json j = {{"id", item.id}, {"name", item.name}, {"count", item.count}};
    if (item.durabilityPercent >= 0)
        j["durability"] = item.durabilityPercent;
    if (!item.slot.empty())
        j["slot"] = item.slot;
    if (item.index >= 0)
        j["index"] = item.index;
    if (item.durabilityRaw >= 0)
        j["dur"] = item.durabilityRaw;
    if (item.flag)
        j["flag"] = item.flag;
    if (item.expiration)
        j["expiration"] = item.expiration;
    return j;
}

json ItemsJson(const std::vector<ItemInfo>& items)
{
    json list = json::array();
    for (const auto& item : items)
        list.push_back(ItemJson(item));
    return list;
}

std::vector<ItemInfo> ParseItems(const json& list)
{
    std::vector<ItemInfo> items;
    if (!list.is_array())
        return items;
    for (const auto& j : list)
    {
        ItemInfo item;
        item.id = j.value("id", 0u);
        item.name = j.value("name", std::string());
        item.count = j.value("count", 1u);
        item.durabilityPercent = j.value("durability", -1);
        item.slot = j.value("slot", std::string());
        item.index = j.value("index", -1);
        item.durabilityRaw = j.value("dur", -1);
        item.flag = j.value("flag", 0u);
        item.expiration = j.value("expiration", 0u);
        items.push_back(std::move(item));
    }
    return items;
}

template <typename T>
void Take(const json& j, const char* key, T& field)
{
    auto it = j.find(key);
    if (it != j.end() && !it->is_null())
        field = it->get<T>();
}
} // namespace

json CharacterInfo::SummaryJson() const
{
    return {
        {"characterName", characterName},
        {"race", race},
        {"class", className},
        {"nation", nation},
        {"level", level},
        {"expPercent", expPercent},
        {"zone", zone},
        {"status", status},
        {"statusLevel", statusLevel},
        {"gameStartedAt", gameStartedAt},
        {"hp", hp}, {"maxHp", maxHp},
        {"mp", mp}, {"maxMp", maxMp},
        {"inventoryUsed", inventoryUsed},
        {"inventoryTotal", inventoryTotal},
        {"weight", weight},
        {"maxWeight", maxWeight},
        {"hpPotions", hpPotions},
        {"mpPotions", mpPotions},
        {"arrows", arrows},
        {"wolves", wolves},
        {"gold", gold},
        {"saleValue", saleValue},
        {"saleValuePremium", saleValuePremium},
        {"bankKnown", bankKnown},
        {"bankUsed", bankUsed},
        {"bankTotal", bankTotal},
        {"bankGold", bankGold},
        {"bankCapturedAt", bankCapturedAt},
        {"lastTarget", lastTarget},
        {"lastTargetLevel", lastTargetLevel},
        {"equipment", ItemsJson(equipment)},
        {"inventoryCount", inventory.size()},
        {"bankCount", bank.size()},
        {"costumeCount", costume.size()},
        {"magicBagCount", magicBags.size()},
        {"vipStorageKnown", vipStorageKnown},
        {"vipStorageCount", vipStorage.size()},
    };
}

json CharacterInfo::DetailsJson() const
{
    json j = SummaryJson();
    j["inventory"] = ItemsJson(inventory);
    j["bank"] = ItemsJson(bank);
    j["costume"] = ItemsJson(costume);
    j["magicBags"] = ItemsJson(magicBags);
    j["magicBagItems"] = ItemsJson(magicBagItems);
    j["vipStorage"] = ItemsJson(vipStorage);
    j["vipStorageCapturedAt"] = vipStorageCapturedAt;
    j["vipStoragePasswordSet"] = vipStoragePasswordSet;
    json pages = json::array();
    for (const auto& p : vipStoragePages)
        pages.push_back({{"unlocked", p.unlocked}, {"expiration", p.expiration}});
    j["vipStoragePages"] = std::move(pages);
    return j;
}

void CharacterInfo::ApplyJson(const json& j)
{
    if (!j.is_object())
        return;
    Take(j, "characterName", characterName);
    Take(j, "race", race);
    Take(j, "class", className);
    Take(j, "nation", nation);
    Take(j, "level", level);
    Take(j, "expPercent", expPercent);
    Take(j, "zone", zone);
    Take(j, "status", status);
    Take(j, "statusLevel", statusLevel);
    Take(j, "gameStartedAt", gameStartedAt);
    Take(j, "hp", hp);
    Take(j, "maxHp", maxHp);
    Take(j, "mp", mp);
    Take(j, "maxMp", maxMp);
    Take(j, "inventoryUsed", inventoryUsed);
    Take(j, "inventoryTotal", inventoryTotal);
    Take(j, "weight", weight);
    Take(j, "maxWeight", maxWeight);
    Take(j, "hpPotions", hpPotions);
    Take(j, "mpPotions", mpPotions);
    Take(j, "arrows", arrows);
    Take(j, "wolves", wolves);
    Take(j, "gold", gold);
    Take(j, "saleValue", saleValue);
    Take(j, "saleValuePremium", saleValuePremium);
    Take(j, "bankKnown", bankKnown);
    Take(j, "bankUsed", bankUsed);
    Take(j, "bankTotal", bankTotal);
    Take(j, "bankGold", bankGold);
    Take(j, "bankCapturedAt", bankCapturedAt);
    Take(j, "lastTarget", lastTarget);
    Take(j, "lastTargetLevel", lastTargetLevel);
    if (j.contains("equipment"))
        equipment = ParseItems(j["equipment"]);
    if (j.contains("inventory"))
        inventory = ParseItems(j["inventory"]);
    if (j.contains("bank"))
        bank = ParseItems(j["bank"]);
    if (j.contains("costume"))
        costume = ParseItems(j["costume"]);
    if (j.contains("magicBags"))
        magicBags = ParseItems(j["magicBags"]);
    if (j.contains("magicBagItems"))
        magicBagItems = ParseItems(j["magicBagItems"]);
}
