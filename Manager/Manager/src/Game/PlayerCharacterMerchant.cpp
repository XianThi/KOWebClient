// ============================================================================
//  Pazar (merchant): paket düzenleri Game/Merchant.h'de.
//  Çevredeki pazarlar WIZ_MERCHANT_INOUT ile pasif toplanır (tüm pazarları isteyen bir paket yoktur); sahibi bölgeden
//  çıkan, kapanan ya da bölge değişince kayıtlar silinir. Vitrin (4/8 eşya, fiyatsız) 10 m içindeki pazarlar için
//  sırayla otomatik istenir; tam liste (12 yuva, fiyatlı) yalnız satış pazarına 5 m içinden açılır.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Game/ItemCatalog.h"
#include "Game/PacketReader.h"

#include <cmath>
#include <format>

namespace
{
constexpr int64_t kMerchantTimeoutMs = 8000;
constexpr int64_t kPreviewTimeoutMs = 5000;
constexpr int64_t kPreviewRetryMs = 15000;
constexpr float kPreviewRange = 9.5f; // istemci 10 birim içinde ister
constexpr float kVisitRange = 4.5f;   // liste 5 birim içinde açılır
constexpr size_t kTitleBytes = 48;
constexpr uint8 kPreview = 0x31;

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

float Flat(const Position& a, const Position& b)
{
    return float(std::hypot(double(a.x) - b.x, double(a.z) - b.z));
}

const char* StatusText(int16 status)
{
    switch (status)
    {
    case 30: return "ticaret kilidi açık";
    default: return "reddedildi";
    }
}

MerchantRow ReadRow(PacketReader& r)
{
    MerchantRow row;
    row.itemId = r.get<uint32>();
    row.count = r.get<uint16>();
    row.durability = r.get<int16>();
    row.price = r.get<uint32>();
    return row;
}

nlohmann::json RowsJson(const std::array<MerchantRow, kMerchantSlots>& rows, bool own, bool isKo1298)
{
    auto list = nlohmann::json::array();
    for (size_t n = 0; n < rows.size(); ++n)
    {
        const auto& row = rows[n];
        if (!row.itemId)
            continue;
        nlohmann::json j{{"slot", n}, {"id", row.itemId}, {"count", row.count}, {"durability", row.durability}, {"price", row.price},
            {"name", LookupItem(row.itemId, isKo1298).name}};
        if (own)
            j["inventorySlot"] = row.inventorySlot;
        list.push_back(std::move(j));
    }
    return list;
}
} // namespace

// ------------------------------------------------------------------------------------------------
// Alınan paketler
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RecvMerchantInOut(Packet& packet)
{
    SyncMerchantZone();
    PacketReader r(packet);
    try
    {
        const uint8 mode = r.get<uint8>();
        if (m_world.isKo1298)
        {
            // 1298 (KnightOnline-Godot ingame.gd:10612): [tür u8: 0 çık, 1 satış, 2 alış][satıcı u16]
            // tür 1/2 ise: [mesaj string8][4 x (eşya u32, fiyat i32)][opsiyonel yön i16]
            const uint32 id = r.get<uint16>();
            if (mode == 0)
            {
                m_merchant.merchants.erase(id);
                if (auto it = m_world.users.find(id); it != m_world.users.end())
                    it->second.merchantOpen = false;
                if (id == m_world.selfId)
                    m_merchant.own = {.status = "pazar kapandı"};
                if (id == m_merchant.visit.ownerId)
                    m_merchant.visit = {.status = "pazar kapandı"};
            }
            else if (mode == 1 || mode == 2)
            {
                auto& m = m_merchant.merchants[id];
                m.id = id;
                m.buying = mode == 2;
                m.flags = 0;
                m.title = Cp1254ToUtf8(r.string8());
                m.vitrine = {};
                for (size_t n = 0; n < 4; ++n)
                {
                    m.vitrine[n] = r.get<uint32>();
                    r.get<int32>(); // fiyat
                }
                if (r.remaining() >= 2)
                    r.skip(2); // yön (i16)
                m.previewKnown = true;
            }
            ++m_world.revision;
            return;
        }
        if (mode == 1)
        {
            const int16 count = r.get<int16>();
            if (count < 0 || count > 4096)
                throw std::runtime_error("Geçersiz pazar sayısı");
            for (int n = 0; n < count; ++n)
            {
                const uint32 id = r.get<uint32>();
                auto& m = m_merchant.merchants[id];
                m.id = id;
                m.buying = r.get<uint8>() != 0;
                m.flags = r.get<uint8>();
            }
        }
        else if (mode == 2)
        {
            const uint32 id = r.get<uint32>();
            const uint16 mask = r.get<uint16>();
            auto it = m_merchant.merchants.find(id);
            if (mask & 0x0700)
            {
                // Vitrin tümüyle yeniden: yalnız alış pazarında ve kendi pazarında eşyalar gelir
                if (it != m_merchant.merchants.end() && (it->second.buying || id == m_world.selfId))
                    for (auto& v : it->second.vitrine)
                        v = r.get<uint32>();
            }
            else
            {
                const uint8 slot = r.get<uint8>();
                if (slot >= 4)
                    throw std::runtime_error("Geçersiz vitrin yuvası");
                if (it != m_merchant.merchants.end())
                    it->second.vitrine[slot] = 0;
            }
        }
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Pazar listesi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

void PlayerCharacter::RecvMerchant(Packet& packet)
{
    SyncMerchantZone();
    PacketReader r(packet);
    auto& visit = m_merchant.visit;
    auto& own = m_merchant.own;
    try
    {
        const uint8 sub = r.get<uint8>();
        if (m_world.isKo1298)
        {
            // 1298 WIZ_MERCHANT alt kodları (KnightOnline-Godot ingame.gd:10429):
            //   1 OPEN, 2 CLOSE, 3 ITEM_LIST, 4 ITEM_BUY, 5 INSERT, 6 TRADE_CANCEL, 7 ITEM_PURCHASED
            switch (sub)
            {
            case 1: // MERCHANT_OPEN: [sonuç u8] (1: başarılı)
            {
                const uint8 result = r.get<uint8>();
                own.pending = false;
                if (result == 1)
                {
                    own = {};
                    own.stage = "draft";
                    own.status = "pazar hazırlanıyor";
                }
                else
                {
                    own.stage.clear();
                    own.status = std::format("Pazar açılamadı (kod {})", int(result));
                }
                break;
            }
            case 2: // MERCHANT_CLOSE: [sonuç u8]
            {
                const uint8 result = r.get<uint8>();
                if (result == 1 || result == 2)
                {
                    m_merchant.merchants.erase(m_world.selfId);
                    own = {.status = "pazar kapandı"};
                }
                break;
            }
            case 3: // MERCHANT_ITEM_LIST: [sonuç u8] 1 -> [satıcı i16][mesaj str8][12 x (id u32, dur i16, count i16, price i32)]
            {
                const uint8 result = r.get<uint8>();
                if (result != 1)
                {
                    visit = {.status = std::format("Pazar açılamadı (kod {})", int(result))};
                    break;
                }
                visit.ownerId = uint32(uint16(r.get<int16>()));
                r.string8(); // mesaj
                visit.rows = {};
                for (auto& row : visit.rows)
                {
                    row.itemId = r.get<uint32>();
                    row.durability = r.get<int16>();
                    const int16 count = r.get<int16>();
                    row.count = count > 0 ? uint16(count) : 0;
                    const int32 price = r.get<int32>();
                    row.price = price > 0 ? uint32(price) : 0;
                }
                visit.stage = "open";
                visit.status = "pazar açık";
                break;
            }
            case 4: // MERCHANT_ITEM_BUY: [sonuç u8] 1 -> [slot u8][kalan i16]
            {
                const uint8 result = r.get<uint8>();
                visit.buying = false;
                if (result != 1)
                {
                    visit.status = std::format("Satın alınamadı (kod {})", int(result));
                    break;
                }
                const uint8 slot = r.get<uint8>();
                const int16 remaining = r.get<int16>();
                if (slot >= kMerchantSlots)
                    throw std::runtime_error("Geçersiz alım yuvası");
                const uint32 itemId = visit.rows[slot].itemId;
                visit.rows[slot].count = remaining > 0 ? uint16(remaining) : 0;
                if (remaining <= 0)
                    visit.rows[slot] = {};
                visit.status = std::format("{} x{} alındı", LookupItem(itemId, m_world.isKo1298).name, visit.buyCount);
                LOG_INFO("[{}] Pazardan alındı: {} x{}", GetName(), LookupItem(itemId, m_world.isKo1298).name, visit.buyCount);
                break;
            }
            case 5: // MERCHANT_INSERT: [sonuç u8]
            {
                const uint8 result = r.get<uint8>();
                own.pending = false;
                if (result == 1)
                {
                    own.stage = "selling";
                    own.status = "pazar açık";
                    LOG_INFO("[{}] Pazar açıldı: {}", GetName(), own.title);
                }
                else
                    own.status = std::format("Pazar yayınlanamadı (kod {})", int(result));
                break;
            }
            case 6: // MERCHANT_TRADE_CANCEL
                visit = {.status = "pazar kapatıldı"};
                break;
            case 7: // MERCHANT_ITEM_PURCHASED: [slot u8][adet i16][kalan i16][alıcı str8]
            {
                const uint8 slot = r.get<uint8>();
                const int16 sold = r.get<int16>();
                const int16 remaining = r.get<int16>();
                const std::string buyer = Cp1254ToUtf8(r.string8());
                if (slot < kMerchantSlots)
                {
                    const uint32 itemId = own.rows[slot].itemId;
                    own.rows[slot].count = remaining > 0 ? uint16(remaining) : 0;
                    if (remaining <= 0)
                        own.rows[slot] = {};
                    own.status = std::format("{} x{} satıldı ({})", LookupItem(itemId, m_world.isKo1298).name, sold, buyer);
                    LOG_INFO("[{}] Pazarda satıldı: {} x{} -> {}", GetName(), LookupItem(itemId, m_world.isKo1298).name, sold, buyer);
                }
                break;
            }
            default:
                LOG_DEBUG("[{}] 1298 pazar paketi alt kod {}: {}", GetName(), int(sub), packet.ToHex());
                return;
            }
            ++m_world.revision;
            return;
        }
        switch (sub)
        {
        case kPreview:
        {
            m_merchant.previewPending = 0;
            const uint8 status = r.get<uint8>();
            if (status != 1)
                break;
            const uint32 id = r.get<uint32>();
            const bool buying = r.get<uint8>() != 0;
            const uint8 flags = r.get<uint8>();
            auto& m = m_merchant.merchants[id];
            m.id = id;
            m.buying = buying;
            m.flags = flags;
            m.vitrine = {};
            const size_t count = (flags & 7) ? 8 : 4;
            for (size_t n = 0; n < count; ++n)
                m.vitrine[n] = r.get<uint32>();
            m.previewKnown = true;
            break;
        }
        case 1: // kendi pazarı açıldı
        {
            const int16 status = r.get<int16>();
            own.pending = false;
            if (status == 1)
            {
                own = {};
                own.stage = "draft";
                own.status = "pazar hazırlanıyor";
            }
            else
            {
                own.stage.clear();
                own.status = std::format("Pazar açılamadı: {} ({})", StatusText(status), status);
            }
            break;
        }
        case 2: // bir pazar kapandı
        {
            const uint32 id = r.get<uint32>();
            m_merchant.merchants.erase(id);
            if (id == m_world.selfId)
                own = {.status = "pazar kapandı"};
            if (id == visit.ownerId)
                visit = {.status = "pazar kapandı"};
            break;
        }
        case 3: // kendi pazarına eşya kondu
        {
            const int16 status = r.get<int16>();
            own.pending = false;
            if (status != 1)
            {
                own.status = std::format("Eşya konamadı ({})", status);
                break;
            }
            MerchantRow row = ReadRow(r);
            row.inventorySlot = r.get<uint8>();
            const uint8 slot = r.get<uint8>();
            if (row.inventorySlot >= CharacterState::InventorySlots || slot >= kMerchantSlots)
                throw std::runtime_error("Geçersiz pazar yuvası");
            own.rows[slot] = row;
            own.status = std::format("{} pazara kondu", LookupItem(row.itemId, m_world.isKo1298).name);
            break;
        }
        case 4: // kendi pazarından eşya kaldırıldı
        {
            const int16 status = r.get<int16>();
            own.pending = false;
            if (status != 1)
            {
                own.status = std::format("Eşya kaldırılamadı ({})", status);
                break;
            }
            const uint8 slot = r.get<uint8>();
            if (slot >= kMerchantSlots)
                throw std::runtime_error("Geçersiz pazar yuvası");
            own.rows[slot] = {};
            own.status = "eşya kaldırıldı";
            break;
        }
        case 7: // pazar yayını (kendisi ya da çevredeki biri)
        {
            const int16 status = r.get<int16>();
            if (status != 1)
            {
                if (own.pending)
                {
                    own.pending = false;
                    own.status = std::format("Pazar açılamadı ({})", status);
                }
                break;
            }
            const std::string title = Cp1254ToUtf8(r.string16());
            const uint32 id = r.get<uint32>();
            const uint8 flags = r.get<uint8>();
            auto& m = m_merchant.merchants[id];
            m.id = id;
            m.flags = flags;
            m.title = title;
            if (id == m_world.selfId)
            {
                const size_t count = (flags & 7) ? 8 : 4;
                for (size_t n = 0; n < count; ++n)
                    m.vitrine[n] = r.get<uint32>();
                m.previewKnown = true;
                own.pending = false;
                own.stage = "selling";
                own.title = title;
                own.status = "pazar açık";
                LOG_INFO("[{}] Pazar açıldı: {}", GetName(), title);
            }
            break;
        }
        case 5: // ziyaret edilen pazarın listesi
        {
            const int16 status = r.get<int16>();
            if (status != 1)
            {
                visit = {.status = std::format("Pazar açılamadı: {} ({})", StatusText(status), status)};
                break;
            }
            const uint32 id = r.get<uint32>();
            visit.ownerId = id;
            visit.rows = {};
            for (auto& row : visit.rows)
            {
                row = ReadRow(r);
                if (r.get<uint32>() != 0) // benzersiz eşya ayrıntısı
                {
                    r.string16();
                    r.skip(1 + 1 + 2 + 2 + 1);
                }
            }
            visit.stage = "open";
            visit.status = "pazar açık";
            break;
        }
        case 6: // alım sonucu
        {
            const int16 status = r.get<int16>();
            const bool wasBuying = visit.buying;
            visit.buying = false;
            if (status != 1)
            {
                visit.status = std::format("Satın alınamadı ({})", status);
                break;
            }
            const uint32 itemId = r.get<uint32>();
            const uint16 remaining = r.get<uint16>();
            const uint8 slot = r.get<uint8>();
            const uint8 inventory = r.get<uint8>();
            if (slot >= kMerchantSlots || inventory >= CharacterState::InventorySlots)
                throw std::runtime_error("Geçersiz alım yuvası");
            visit.rows[slot].count = remaining;
            if (!remaining)
                visit.rows[slot] = {};
            // Envanter, sunucu onayından sonra bekleyen alım kadar güncellenir (eski WorldInteraction)
            if (wasBuying && inventory == visit.buyInventory)
            {
                auto& dest = m_state.inventory[inventory];
                if (!dest.id)
                    dest = {.id = itemId, .durability = visit.rows[slot].durability, .count = 0};
                if (dest.id == itemId)
                    dest.count = int16(std::min<int>(32767, dest.count + visit.buyCount));
                RefreshInfo();
            }
            visit.status = std::format("{} x{} alındı", LookupItem(itemId, m_world.isKo1298).name, visit.buyCount);
            LOG_INFO("[{}] Pazardan alındı: {} x{}", GetName(), LookupItem(itemId, m_world.isKo1298).name, visit.buyCount);
            break;
        }
        case 8:
            visit = {.status = "pazar kapatıldı"};
            break;
        default:
            LOG_DEBUG("[{}] Bilinmeyen pazar paketi {}: {}", GetName(), int(sub), packet.ToHex());
            return;
        }
        ++m_world.revision;
    }
    catch (const std::exception& ex)
    {
        LOG_WARN("[{}] Pazar paketi okunamadı: {} ({})", GetName(), ex.what(), packet.ToHex());
    }
}

// ------------------------------------------------------------------------------------------------
// Zamanlayıcı: bölge değişimi, kaybolan sahipler, sıradaki vitrin isteği, zaman aşımları
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::SyncMerchantZone()
{
    if (m_merchant.zone == m_world.zone)
        return;
    // Bölge değişti: çevre listesi ve ziyaret geçersiz (kendi pazarı da sunucuda kapanır)
    m_merchant = {};
    m_merchant.zone = m_world.zone;
    ++m_world.revision;
}

void PlayerCharacter::TickMerchant(int64_t now)
{
    SyncMerchantZone();
    bool changed = false;
    // Sahibi bölgeden çıkan pazar silinir (bölge listesinde olup kaydı henüz gelmemiş oyuncu bekletilir)
    const auto& region = m_world.regionUsers;
    std::erase_if(m_merchant.merchants, [&](const auto& item) {
        const bool gone = item.first != m_world.selfId && !m_world.users.contains(item.first)
            && std::find(region.begin(), region.end(), item.first) == region.end();
        changed |= gone;
        return gone;
    });

    auto& visit = m_merchant.visit;
    if ((visit.stage == "loading" || visit.buying) && now > visit.waitUntil)
    {
        visit.status = visit.buying ? "alım yanıtı gelmedi" : "pazar yanıt vermedi";
        if (visit.stage == "loading")
            visit.stage.clear();
        visit.buying = false;
        changed = true;
    }
    auto& own = m_merchant.own;
    if (own.pending && now > own.waitUntil)
    {
        own.pending = false;
        own.status = "sunucu yanıt vermedi";
        if (own.stage == "opening")
            own.stage.clear();
        changed = true;
    }

    if (m_world.isKo1298)
    {
        // 1298: oyuncu kayıtlarından (WIZ_REQ_USERIN / WIZ_USER_INOUT) gelen açık pazarları senkronla; 0x31 vitrin isteği gönderme
        for (const auto& [id, user] : m_world.users)
            if (user.merchantOpen && !m_merchant.merchants.contains(id))
            {
                auto& m = m_merchant.merchants[id];
                m.id = id;
                m.buying = user.merchantBuying;
                m.title = user.merchantTitle;
                for (size_t i = 0; i < 4; ++i)
                    m.vitrine[i] = user.merchantVitrine[i];
                m.previewKnown = true;
                changed = true;
            }
    }
    else
    {
        if (m_merchant.previewPending && now - m_merchant.previewSentAt > kPreviewTimeoutMs)
            m_merchant.previewPending = 0;
        if (!m_merchant.previewPending && !m_world.dead)
        {
            // Vitrini bilinmeyen en yakın pazar (10 m içinde); başarısız istek 15 sn sonra tekrarlanır
            const MerchantPresence* next = nullptr;
            float best = kPreviewRange;
            for (const auto& [id, m] : m_merchant.merchants)
            {
                if (m.previewKnown || id == m_world.selfId || now - m.previewAttemptAt < kPreviewRetryMs)
                    continue;
                const auto user = m_world.users.find(id);
                if (user == m_world.users.end())
                    continue;
                if (const float d = Flat(user->second.pos, m_world.pos); d <= best)
                {
                    best = d;
                    next = &m;
                }
            }
            if (next)
            {
                Packet p(WIZ_MERCHANT);
                p << kPreview << next->id;
                SendGame(p);
                m_merchant.merchants[next->id].previewAttemptAt = now;
                m_merchant.previewPending = next->id;
                m_merchant.previewSentAt = now;
            }
        }
    }
    if (changed)
        ++m_world.revision;
}

nlohmann::json PlayerCharacter::MerchantJson() const
{
    auto list = nlohmann::json::array();
    for (const auto& [id, m] : m_merchant.merchants)
    {
        nlohmann::json j{{"id", id}, {"buying", m.buying}, {"slots", (m.flags & 7) ? 8 : 4}, {"title", m.title},
            {"previewKnown", m.previewKnown}, {"self", id == m_world.selfId}};
        auto vitrine = nlohmann::json::array();
        for (const uint32 item : m.vitrine)
            if (item)
                vitrine.push_back({{"id", item}, {"name", LookupItem(item, m_world.isKo1298).name}});
        j["vitrine"] = std::move(vitrine);
        if (const auto user = m_world.users.find(id); user != m_world.users.end())
        {
            j["name"] = user->second.name;
            j["position"] = {user->second.pos.x, user->second.pos.y, user->second.pos.z};
            j["distance"] = Flat(user->second.pos, m_world.pos);
        }
        else if (id == m_world.selfId)
            j["name"] = m_state.name;
        list.push_back(std::move(j));
    }
    const auto& v = m_merchant.visit;
    const auto& o = m_merchant.own;
    return {{"merchant", {
        {"list", std::move(list)},
        {"visit", {{"ownerId", v.ownerId}, {"stage", v.stage}, {"status", v.status}, {"busy", v.buying},
                      {"items", RowsJson(v.rows, false, m_world.isKo1298)}}},
        {"own", {{"stage", o.stage}, {"title", o.title}, {"status", o.status}, {"busy", o.pending}, {"items", RowsJson(o.rows, true, m_world.isKo1298)}}},
    }}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler: ziyaret
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionMerchantPreview(const nlohmann::json& args)
{
    const uint32 id = args.value("id", 0u);
    const auto it = m_merchant.merchants.find(id);
    if (it == m_merchant.merchants.end())
        throw std::runtime_error("Pazar çevrede değil");
    if (m_world.isKo1298)
        return {{"sent", false}, {"previewKnown", it->second.previewKnown}};
    const auto user = m_world.users.find(id);
    if (user == m_world.users.end() || Flat(user->second.pos, m_world.pos) > kPreviewRange)
        throw std::runtime_error("Vitrin 10 m içinden istenir");
    Packet p(WIZ_MERCHANT);
    p << kPreview << id;
    SendGame(p);
    it->second.previewAttemptAt = SteadyMs();
    m_merchant.previewPending = id;
    m_merchant.previewSentAt = SteadyMs();
    return {{"sent", true}};
}

void PlayerCharacter::SendMerchantList(uint32 ownerId)
{
    Packet p(WIZ_MERCHANT);
    if (m_world.isKo1298)
        p << uint8(3) << int16(ownerId); // MERCHANT_ITEM_LIST
    else
        p << uint8(5) << ownerId;
    SendGame(p);
    auto& visit = m_merchant.visit;
    visit.stage = "loading";
    visit.status = "liste isteniyor";
    visit.waitUntil = SteadyMs() + kMerchantTimeoutMs;
}

nlohmann::json PlayerCharacter::ActionMerchantVisit(const nlohmann::json& args)
{
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    if (!m_merchant.own.stage.empty())
        throw std::runtime_error("Kendi pazarın açıkken başka pazar açılamaz");
    const uint32 id = args.value("id", 0u);
    const auto it = m_merchant.merchants.find(id);
    if (it == m_merchant.merchants.end())
        throw std::runtime_error("Pazar çevrede değil");
    if (it->second.buying)
        throw std::runtime_error("Alış pazarının listesi açılamaz (yalnız vitrin)");
    const auto user = m_world.users.find(id);
    if (user == m_world.users.end())
        throw std::runtime_error("Pazar sahibi görünmüyor");
    m_merchant.visit = {.ownerId = id};
    const Position at = user->second.pos;
    if (Flat(at, m_world.pos) <= kVisitRange)
        SendMerchantList(id);
    else
    {
        m_merchant.visit.stage = "approaching";
        m_merchant.visit.status = "pazara gidiliyor";
        MoveTo(at, "merchant", [this, id](bool arrived, const std::string& reason) {
            if (m_merchant.visit.ownerId != id || m_merchant.visit.stage != "approaching")
                return;
            if (arrived)
                SendMerchantList(id);
            else
                m_merchant.visit = {.status = "pazara gidilemedi: " + reason};
            ++m_world.revision;
        });
    }
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantBuy(const nlohmann::json& args)
{
    auto& visit = m_merchant.visit;
    if (visit.stage != "open")
        throw std::runtime_error("Önce pazar açılmalı");
    if (visit.buying)
        throw std::runtime_error("Önceki alım bekleniyor");
    const int slot = args.value("slot", -1);
    if (slot < 0 || slot >= int(kMerchantSlots) || !visit.rows[size_t(slot)].itemId)
        throw std::runtime_error("Pazar yuvası boş");
    const MerchantRow& row = visit.rows[size_t(slot)];
    const int count = args.value("count", 1);
    if (count < 1 || count > row.count)
        throw std::runtime_error(std::format("Adet 1-{} olmalı", row.count));
    if (uint64(row.price) * uint64(count) > m_state.coins)
        throw std::runtime_error("Noah yetmiyor");
    // Hedef yuva: aynı eşyanın yığını (yığılabilirse) ya da ilk boş yuva
    const ItemMeta meta = LookupItem(row.itemId, m_world.isKo1298);
    int dest = -1;
    if (meta.stackable)
        for (size_t n = 0; n < m_state.inventory.size() && dest < 0; ++n)
            if (m_state.inventory[n].id == row.itemId && m_state.inventory[n].count + count <= 9999)
                dest = int(n);
    for (size_t n = 0; n < m_state.inventory.size() && dest < 0; ++n)
        if (!m_state.inventory[n].id)
            dest = int(n);
    if (dest < 0)
        throw std::runtime_error("Envanterde yer yok");
    Packet p(WIZ_MERCHANT);
    if (m_world.isKo1298)
        p << uint8(4) << int16(visit.ownerId) << uint8(slot) << row.itemId << int16(count); // MERCHANT_ITEM_BUY
    else
        p << uint8(6) << row.itemId << uint16(count) << uint8(slot) << uint8(dest);
    SendGame(p);
    visit.buying = true;
    visit.buySlot = uint8(slot);
    visit.buyInventory = uint8(dest);
    visit.buyCount = uint16(count);
    visit.waitUntil = SteadyMs() + kMerchantTimeoutMs;
    visit.status = std::format("satın alınıyor: {} x{}", meta.name, count);
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantLeave(const nlohmann::json&)
{
    if (m_motion.owner == "merchant")
        StopMoving(true, "merchant");
    if (m_merchant.visit.stage == "open" || m_merchant.visit.stage == "loading")
    {
        Packet p(WIZ_MERCHANT);
        p << uint8(m_world.isKo1298 ? 6 : 8); // 1298: MERCHANT_TRADE_CANCEL
        SendGame(p);
    }
    m_merchant.visit = {};
    ++m_world.revision;
    return {{"closed", true}};
}

// ------------------------------------------------------------------------------------------------
// Eylemler: kendi satış pazarı (aç -> eşya koy / kaldır -> başlıkla yayınla -> kapat)
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionMerchantOpen(const nlohmann::json&)
{
    auto& own = m_merchant.own;
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    if (!own.stage.empty())
        throw std::runtime_error("Pazar zaten açık");
    if (!m_merchant.visit.stage.empty())
        throw std::runtime_error("Önce ziyaret edilen pazarı kapat");
    if (IsMoving())
        StopMoving(true, "pazar");
    Packet p(WIZ_MERCHANT);
    p << uint8(1);
    SendGame(p);
    own.stage = "opening";
    own.pending = true;
    own.waitUntil = SteadyMs() + kMerchantTimeoutMs;
    own.status = "pazar açılıyor";
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantAdd(const nlohmann::json& args)
{
    auto& own = m_merchant.own;
    if (own.stage != "draft")
        throw std::runtime_error("Eşya yalnız hazırlanan pazara konur");
    if (own.pending)
        throw std::runtime_error("Önceki işlem bekleniyor");
    const int slot = args.value("slot", -1);
    if (slot < 0 || slot >= int(CharacterState::InventorySlots) || !m_state.inventory[size_t(slot)].id)
        throw std::runtime_error("Envanter yuvası boş");
    const ItemSlot& item = m_state.inventory[size_t(slot)];
    const ItemMeta meta = LookupItem(item.id, m_world.isKo1298);
    if (meta.known && !Tradeable(meta, item.flag))
        throw std::runtime_error("Bu eşya trade edilemez");
    const int64_t price = args.value("price", int64_t(0));
    if (price < 1 || price > 4294967295LL)
        throw std::runtime_error("Fiyat 1-4.294.967.295 olmalı");
    // Aynı envanter yuvasından konan adetler toplamı yığını aşamaz
    int listed = 0;
    for (const auto& row : own.rows)
        if (row.itemId && row.inventorySlot == slot)
            listed += row.count;
    const int stack = std::max<int>(1, item.count);
    const int count = args.value("count", stack - listed);
    if (count < 1 || listed + count > stack)
        throw std::runtime_error(std::format("Adet 1-{} olmalı", stack - listed));
    int merchantSlot = args.value("merchantSlot", -1);
    if (merchantSlot < 0)
        for (size_t n = 0; n < kMerchantSlots && merchantSlot < 0; ++n)
            if (!own.rows[n].itemId)
                merchantSlot = int(n);
    if (merchantSlot < 0 || merchantSlot >= int(kMerchantSlots) || own.rows[size_t(merchantSlot)].itemId)
        throw std::runtime_error("Pazarda boş yuva yok");
    if (m_world.isKo1298)
    {
        // 1298: eşyalar yerel taslakta toplanır ve Publish'te MERCHANT_INSERT (5) ile tek pakette gönderilir
        MerchantRow row;
        row.itemId = item.id;
        row.count = uint16(count);
        row.durability = item.durability;
        row.price = uint32(price);
        row.inventorySlot = uint8(slot);
        own.rows[size_t(merchantSlot)] = row;
        own.status = std::format("{} taslağa eklendi", meta.name);
        ++m_world.revision;
        return {{"added", true}, {"merchantSlot", merchantSlot}};
    }
    Packet p(WIZ_MERCHANT);
    p << uint8(3) << item.id << uint16(count) << uint32(price) << uint8(slot) << uint8(merchantSlot);
    SendGame(p);
    own.pending = true;
    own.waitUntil = SteadyMs() + kMerchantTimeoutMs;
    own.status = std::format("pazara konuyor: {}", meta.name);
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantRemove(const nlohmann::json& args)
{
    auto& own = m_merchant.own;
    if (own.stage != "draft")
        throw std::runtime_error("Eşya yalnız hazırlanan pazardan kaldırılır");
    if (own.pending)
        throw std::runtime_error("Önceki işlem bekleniyor");
    const int slot = args.value("merchantSlot", -1);
    if (slot < 0 || slot >= int(kMerchantSlots) || !own.rows[size_t(slot)].itemId)
        throw std::runtime_error("Pazar yuvası boş");
    if (m_world.isKo1298)
    {
        own.rows[size_t(slot)] = {};
        own.status = "eşya taslaktan kaldırıldı";
        ++m_world.revision;
        return {{"removed", true}};
    }
    Packet p(WIZ_MERCHANT);
    p << uint8(4) << uint8(slot);
    SendGame(p);
    own.pending = true;
    own.waitUntil = SteadyMs() + kMerchantTimeoutMs;
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantPublish(const nlohmann::json& args)
{
    auto& own = m_merchant.own;
    if (own.stage != "draft")
        throw std::runtime_error("Önce pazar hazırlanmalı");
    if (own.pending)
        throw std::runtime_error("Önceki işlem bekleniyor");
    if (std::none_of(own.rows.begin(), own.rows.end(), [](const MerchantRow& r) { return r.itemId != 0; }))
        throw std::runtime_error("Pazarda eşya yok");
    const std::string title = args.value("title", std::string());
    if (title.find_first_of(std::string("\r\n\0", 3)) != std::string::npos)
        throw std::runtime_error("Başlık tek satır olmalı");
    const auto raw = Utf8ToCp1254(title);
    if (!raw)
        throw std::runtime_error("Başlıkta oyunun desteklemediği karakter var");
    if (raw->size() > kTitleBytes)
        throw std::runtime_error(std::format("Başlık en fazla {} karakter", kTitleBytes));
    if (m_world.isKo1298)
    {
        if (raw->size() > 40)
            throw std::runtime_error("1298 pazar başlığı en fazla 40 karakter");
        std::vector<uint8> slots;
        for (size_t n = 0; n < kMerchantSlots; ++n)
            if (own.rows[n].itemId)
                slots.push_back(uint8(n));
        Packet p(WIZ_MERCHANT);
        p << uint8(5) << uint8(raw->size()); // MERCHANT_INSERT
        p.append(reinterpret_cast<const uint8*>(raw->data()), raw->size());
        p << uint8(slots.size());
        for (uint8 idx : slots)
        {
            const auto& row = own.rows[idx];
            p << idx << row.inventorySlot << row.itemId << int16(row.count) << row.price;
        }
        SendGame(p);
        own.title = title;
        own.pending = true;
        own.waitUntil = SteadyMs() + kMerchantTimeoutMs;
        own.status = "pazar yayınlanıyor";
        ++m_world.revision;
        return {{"pending", true}};
    }
    Packet p(WIZ_MERCHANT);
    p << uint8(7) << uint16(raw->size());
    p.append(reinterpret_cast<const uint8*>(raw->data()), raw->size());
    SendGame(p);
    own.pending = true;
    own.waitUntil = SteadyMs() + kMerchantTimeoutMs;
    own.status = "pazar yayınlanıyor";
    ++m_world.revision;
    return {{"pending", true}};
}

nlohmann::json PlayerCharacter::ActionMerchantClose(const nlohmann::json&)
{
    if (m_merchant.own.stage.empty())
        throw std::runtime_error("Kendi pazarın açık değil");
    Packet p(WIZ_MERCHANT);
    p << uint8(2);
    SendGame(p);
    m_merchant.own = {.status = "pazar kapatıldı"};
    m_merchant.merchants.erase(m_world.selfId);
    ++m_world.revision;
    return {{"closed", true}};
}
