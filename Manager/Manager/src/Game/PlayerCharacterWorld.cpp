// ============================================================================
//  Oyun içi çekirdek: opcode tablosu, dünya durumu, oyun tick'i ve eylemler (player.action).
//  Tüm işler karakter strand'inde çalışır; Web'e yalnızca revizyonu değişen dünya özeti yayınlanır.
// ============================================================================

#include "Game/PlayerCharacter.h"
#include "Core/Logger.h"
#include "Core/ThreadPool.h"

#include <climits>
#include <cmath>
#include <format>
#include <future>
#include <stdexcept>

namespace
{
constexpr auto kGameTick = std::chrono::milliseconds(100); // yürüyüş adımı ve paket ritmi için
constexpr int64_t kTargetPollMs = 2000; // istemci seçili hedefin HP'sini 2 sn'de bir yoklar
constexpr int64_t kTownDelayMs = 1000;  // istemci kasaba isteğini 1 sn gecikmeyle gönderir

int64_t SteadyMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct ActionInfo
{
    const char* name;
    const char* description;
    const char* args; // Web'de gösterilen argüman özeti
    nlohmann::json (PlayerCharacter::*handler)(const nlohmann::json&);
};
} // namespace

// Eylem tablosu: ad -> işleyici. Yeni eylemler buraya eklenir.
#define KO_ACTIONS(X)                                                                                                                                         \
    X("target.select", "Çevredeki NPC/oyuncuyu hedef seçer (0 veya -1: hedefi bırakır)", "{id}", ActionTargetSelect)                                          \
    X("player.respawn", "Ölüyken kasabada yeniden doğar", "{}", ActionRespawn)                                                                                \
    X("player.town", "Kasabaya döner (istemci gibi 1 sn gecikmeyle)", "{}", ActionTown)                                                                       \
    X("player.sit", "Oturur / kalkar (sit: true otur, false kalk)", "{sit}", ActionSit)                                                                       \
    X("move.to", "Hedefe yürür (bake varsa rota, yoksa düz çizgi)", "{x, z, y?}", ActionMoveTo)                                                               \
    X("move.stop", "Yürüyüşü durdurur", "{}", ActionMoveStop)                                                                                                 \
    X("skill.use", "Skill kullanır (hedef verilmezse seçili hedef; yer skill'lerinde x/z)", "{id, target?, x?, z?}", ActionSkillUse)                          \
    X("item.use", "Envanterdeki eşyayı kullanır (iksir vb.)", "{id}", ActionItemUse)                                                                          \
    X("attack.basic", "Normal vuruş (okçuda Archery)", "{target?}", ActionAttackBasic)                                                                        \
    X("buff.cancel", "Kendi üzerindeki buff'ı iptal eder (istemcide çift tık)", "{skillId}", ActionBuffCancel)                                             \
    X("assistant.configure", "Savaş asistanı profilini ayarlar", "{profile}", ActionAssistantConfigure)                                                       \
    X("assistant.start", "Savaş asistanını başlatır (merkez: şu anki konum)", "{}", ActionAssistantStart)                                                     \
    X("assistant.stop", "Savaş asistanını durdurur", "{}", ActionAssistantStop)                                                                               \
    X("assistant.leaderTarget", "Çapraz-Manager parti liderinin hedef kimliğini bildirir", "{targetId, ttlMs?}", ActionAssistantLeaderTarget)                 \
    X("loot.configure", "Eşya kuralları ve loot seçenekleri", "{rules, options?}", ActionLootConfigure)                                                       \
    X("services.configure", "NPC hizmetleri (satış, tamir, ikmal, banka)", "{settings}", ActionServicesConfigure)                                             \
    X("services.run", "Tek hizmeti şimdi çalıştırır", "{service}", ActionServicesRun)                                                                         \
    X("services.stop", "Hizmet gezisini durdurur", "{}", ActionServicesStop)                                                                                  \
    X("requests.configure", "Parti / takas / arena isteklerine yanıt politikası", "{policy}", ActionRequestsConfigure)                                        \
    X("chat.configure", "Tekrarlanan sohbet mesajı", "{chat}", ActionChatConfigure)                                                                           \
    X("chat.send", "Sohbet mesajı (1 genel, 3 parti, 4 ordu, 5 bağırma, 6 klan)", "{channel, text}", ActionChatSend)                                          \
    X("chat.pm", "Özel mesaj", "{name, text}", ActionChatPm)                                                                                                  \
    X("party.invite", "Partiye davet eder", "{name}", ActionPartyInvite)                                                                                      \
    X("party.reply", "Bekleyen parti davetini yanıtlar", "{accept}", ActionPartyReply)                                                                        \
    X("party.leave", "Partiden ayrılır (liderse dağıtır)", "{}", ActionPartyLeave)                                                                            \
    X("party.kick", "Üyeyi partiden atar (lider)", "{id}", ActionPartyKick)  \
    X("friends.add", "Oyuncuyu arkadaş listesine ekler", "{id}", ActionFriendAdd)  \
    X("arena.request", "Oyuncuya düello daveti gönderir", "{id}", ActionArenaRequest)  \
    X("trade.request", "Oyuncuya takas isteği gönderir (id veya name)", "{id?, name?}", ActionTradeRequest)                                                    \
    X("trade.reply", "Gelen takas isteğini kabul veya reddeder", "{accept}", ActionTradeReply)                                                                 \
    X("trade.add", "Açık takasa eşya veya Noah koyar", "{slot?, itemId?, count?, coins?}", ActionTradeAdd)                                                     \
    X("trade.decide", "Açık takası onaylar (kilitler)", "{}", ActionTradeDecide)                                                                               \
    X("trade.cancel", "Açık veya bekleyen takası iptal eder", "{}", ActionTradeCancel)                                                                         \
    X("user.inspect", "Oyuncu bilgisini ister (klan, NP, rütbe)", "{name}", ActionUserInspect)                                                                \
    X("item.move", "Eşya taşır / giyer / çıkarır (inventory, equipment, costume)", "{from, fromSlot, to, toSlot}", ActionItemMove)                            \
    X("item.delete", "Envanterdeki eşyayı siler", "{slot}", ActionItemDelete)                                                                                 \
    X("bank.open", "Bankacı NPC'sine gider ve bankayı açar", "{npcId}", ActionBankOpen)                                                                       \
    X("bank.deposit", "Envanterden bankaya eşya koyar", "{slot, count?, bankSlot?}", ActionBankDeposit)                                                       \
    X("bank.withdraw", "Bankadan envantere eşya alır", "{bankSlot, count?, slot?}", ActionBankWithdraw)                                                       \
    X("bank.coins", "Bankaya Noah yatırır / çeker", "{mode: deposit|withdraw, amount}", ActionBankCoins)                                                      \
    X("vip.open", "VIP depoyu açar", "{}", ActionVipOpen)                                                                                                     \
    X("vip.deposit", "VIP depoya eşya koyar", "{slot, count?, vipSlot?}", ActionVipDeposit)                                                                   \
    X("vip.withdraw", "VIP depodan eşya alır", "{vipSlot, count?, slot?}", ActionVipWithdraw)                                                                 \
    X("shop.open", "NPC'ye gider ve dükkanı / tamirciyi açar", "{npcId}", ActionShopOpen)                                                                     \
    X("shop.buy", "Dükkandan satın alır", "{itemId, count?}", ActionShopBuy)                                                                                  \
    X("shop.sell", "Dükkana satar", "{slot, count?}", ActionShopSell)                                                                                         \
    X("shop.repair", "Tamir eder (all: true ile hepsi)", "{storage?, slot?, all?, includeInventory?}", ActionShopRepair)                                      \
    X("npc.close", "Açık NPC penceresini kapatır", "{}", ActionNpcClose)                                                                                      \
    X("upgrade.start", "Anvil eşya yükseltmeyi başlatır (0x5B)", "{npcId?, itemSlots, materialSlots, repeat?, isAccessory?}", ActionUpgradeStart)             \
    X("upgrade.stop", "Anvil eşya yükseltmeyi durdurur", "{}", ActionUpgradeStop)                                                                             \
    X("stat.add", "Stat puanı dağıtır (1 STR, 2 HP, 3 DEX, 4 INT, 5 MP)", "{type, count?}", ActionStatAdd)                                                    \
    X("skill.addPoint", "Skill ağacına puan verir (5-8)", "{tree, count?}", ActionSkillPointAdd)                                                              \
    X("genie", "Genie: start | stop | charge", "{mode}", ActionGenie)                                                                                         \
    X("loot.reloot", "Denemesi tükenen kutuları yeniden dener", "{}", ActionLootReLoot)                                                                        \
    X("friends.refresh", "Arkadaş listesinin çevrimiçi durumunu yeniler", "{}", ActionFriendsRefresh)                                                          \
    X("mining", "Madencilik / balıkçılık: mine | fish | stop", "{mode, intervalMs?}", ActionMining)                                                           \
    X("session.reset", "Oturum sayaçlarını sıfırlar", "{}", ActionSessionReset)                                                                               \
    X("gate.go", "Gate'e gider ve açar (id yoksa en yakın gate; warpId / warpName verilirse otomatik ışınlanır)", "{id?, warpId?, warpName?}", ActionGateGo)  \
    X("warp.select", "Açık gate listesinden hedefe ışınlanır", "{warpId}", ActionWarpSelect)                                                                  \
    X("gate.close", "Gate işlemini bırakır", "{}", ActionGateClose)                                                                                           \
    X("merchant.preview", "Pazarın vitrin eşyalarını ister (10 m içinde)", "{id}", ActionMerchantPreview)                                                     \
    X("merchant.visit", "Satış pazarına gider ve tam listesini açar", "{id}", ActionMerchantVisit)                                                            \
    X("merchant.buy", "Açık satış pazarından eşya alır", "{slot, count?}", ActionMerchantBuy)                                                                 \
    X("merchant.leave", "Ziyaret edilen pazarı kapatır", "{}", ActionMerchantLeave)                                                                           \
    X("merchant.open", "Kendi satış pazarını hazırlamaya başlar", "{}", ActionMerchantOpen)                                                                   \
    X("merchant.add", "Kendi pazarına eşya koyar", "{slot, price, count?, merchantSlot?}", ActionMerchantAdd)                                                 \
    X("merchant.remove", "Kendi pazarından eşya kaldırır", "{merchantSlot}", ActionMerchantRemove)                                                            \
    X("merchant.publish", "Kendi pazarını başlıkla açar", "{title}", ActionMerchantPublish)                                                                   \
    X("merchant.close", "Kendi pazarını kapatır", "{}", ActionMerchantClose)                                                                               \
    X("quest.complete", "Görevi teslim eder (durum 1/3; Quest_Helper satırı sınıf/ulusa göre seçilir)", "{questId}", ActionQuestComplete)                  \
    X("quest.cancel", "Görevi bırakır", "{questId}", ActionQuestCancel)                                                                                    \
    X("npc.talk", "NPC ile konuşur (uzaksa yanına yürür)", "{id}", ActionNpcTalk)  \
    X("quest.select", "NPC görev listesinden görev seçer (64/7)", "{questId}", ActionQuestSelect)  \
    X("dialog.select", "Açık NPC / görev penceresinde seçim (0x55)", "{index, rewardChoice?, bonusRewardChoice?}", ActionDialogSelect)  \
    X("dialog.close", "NPC / görev penceresini kapatır", "{}", ActionDialogClose)  \
    X("quest.detail", "Görev ayrıntısını ister (64/6)", "{questId}", ActionQuestDetail)  \
    X("achievement.refresh", "Tüm başarımların ilerlemesini ve özeti yeniden ister", "{}", ActionAchievementRefresh)                                       \
    X("achievement.claim", "Başarım ödülünü alır (durum 4)", "{id}", ActionAchievementClaim)                                                               \
    X("achievement.timed", "Süreli başarımı başlatır / iptal eder", "{id, start}", ActionAchievementTimed)                                                 \
    X("title.set", "Kapak / yetenek unvanını seçer (titleId 0: kaldırır)", "{kind: cover|ability, titleId}", ActionTitleSet)                               \
    X("player.transform", "DisguiseRing kaydıyla dönüşür", "{id}", ActionTransform)                                                                        \
    X("transform.auto", "Dönüşüm bitince kaydı otomatik yeniden kullanır (0 kapatır)", "{id}", ActionTransformAuto)                                        \
    X("clan.mark", "Alınmış klan simgesinin ham doku dosyası (base64)", "{clanId}", ActionClanMark)

nlohmann::json PlayerCharacter::DescribeActions()
{
    auto list = nlohmann::json::array();
#define KO_DESCRIBE(name, description, args, handler) list.push_back({{"name", name}, {"description", description}, {"args", args}});
    KO_ACTIONS(KO_DESCRIBE)
#undef KO_DESCRIBE
    return list;
}

nlohmann::json PlayerCharacter::ExecuteAction(const std::string& action, const nlohmann::json& args)
{
    static const ActionInfo actions[] = {
#define KO_ENTRY(name, description, argText, handler) {name, description, argText, &PlayerCharacter::handler},
        KO_ACTIONS(KO_ENTRY)
#undef KO_ENTRY
    };
    for (const auto& info : actions)
        if (action == info.name)
            return RunActionOnStrand([this, &info, &args] { return (this->*info.handler)(args); });
    throw std::runtime_error("Bilinmeyen eylem: " + action);
}

nlohmann::json PlayerCharacter::RunActionOnStrand(const std::function<nlohmann::json()>& work)
{
    auto guarded = [this, &work]() -> nlohmann::json {
        if (GetStage() != PlayerStage::InGame)
            throw std::runtime_error(std::format("Karakter oyunda değil (aşama: {})", ToString(GetStage())));
        auto result = work();
        PublishWorld();
        return result;
    };
    if (GetStrand().running_in_this_thread())
        return guarded();

    auto promise = std::make_shared<std::promise<nlohmann::json>>();
    auto future = promise->get_future();
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, guarded, promise] {
        auto self = weak.lock();
        if (!self)
        {
            promise->set_exception(std::make_exception_ptr(std::runtime_error("Oyuncu kaldırıldı")));
            return;
        }
        ThreadPool::BusyScope busy(self->GetName());
        try
        {
            promise->set_value(guarded());
        }
        catch (...)
        {
            promise->set_exception(std::current_exception());
        }
    });
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("Karakter meşgul, işlem zaman aşımına uğradı");
    return future.get();
}

nlohmann::json PlayerCharacter::WorldJson()
{
    if (GetStrand().running_in_this_thread())
    {
        auto j = m_world.DetailJson();
        j.update(MovementJson());
        j.update(RouteJson());
        j.update(SceneJson());
        j.update(CombatJson());
        j["assistantProfile"] = m_assistant.Profile().ToJson();
        j["chat"] = m_social.ChatJson(50);
        j["skillBlocks"] = SkillBlocksJson();
        j.update(MerchantJson());
        j.update(ProgressJson());
        j.update(UpgradeJson());
        return j;
    }
    auto promise = std::make_shared<std::promise<nlohmann::json>>();
    auto future = promise->get_future();
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    asio::post(GetStrand(), [weak, promise] {
        if (auto self = weak.lock())
        {
            auto* player = static_cast<PlayerCharacter*>(self.get());
            auto j = player->m_world.DetailJson();
            j.update(player->MovementJson());
            j.update(player->RouteJson());
            j.update(player->SceneJson());
            j.update(player->CombatJson());
            j["assistantProfile"] = player->m_assistant.Profile().ToJson();
            j["chat"] = player->m_social.ChatJson(50);
            j["skillBlocks"] = player->SkillBlocksJson();
            j["inspect"] = player->m_inspect;
            j.update(player->ServicesJson());
            // Yerdeki loot kutuları (harita "kutu" işareti): [id, x, z, açıldı mı]; yalnız ayrıntıda, en fazla 64
            {
                auto bundles = nlohmann::json::array();
                for (const auto& [id, b] : player->m_loot.Bundles())
                {
                    if (bundles.size() >= 64)
                        break;
                    bundles.push_back({id, std::round(b.pos.x * 10) / 10, std::round(b.pos.z * 10) / 10, b.opened});
                }
                j["lootBundles"] = std::move(bundles);
            }
            j.update(player->SocialJson());
            j.update(player->ItemsJson());
            j.update(player->UpgradeJson());
            j.update(player->MerchantJson());
            j.update(player->ProgressJson());
            promise->set_value(std::move(j));
        }
        else
            promise->set_value(nlohmann::json::object());
    });
    if (future.wait_for(std::chrono::seconds(5)) != std::future_status::ready)
        throw std::runtime_error("Karakter meşgul, işlem zaman aşımına uğradı");
    return future.get();
}

// ------------------------------------------------------------------------------------------------
// Opcode tablosu
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::RegisterGameHandlers()
{
    auto state = [this](Packet& packet) { RecvCharacterState(packet); };
    auto world = [this](Packet& packet) { RecvWorld(packet); };

    for (uint8 opcode : {WIZ_HP_CHANGE, WIZ_MSP_CHANGE, WIZ_EXP_CHANGE, WIZ_LEVEL_CHANGE, WIZ_WEIGHT_CHANGE,
             WIZ_STAT_POINT_CHANGE, WIZ_GOLD_CHANGE, WIZ_ITEM_COUNT_CHANGE, WIZ_SKILL_POINT_CHANGE})
        m_router.On(opcode, state);
    // VIP depo: açılış görüntüsü karakter durumuna, koy/al onayları el ile işlemlere
    m_router.On(WIZ_VIP_STORAGE, [this](Packet& packet) {
        if (m_world.isKo1298)
            return;
        RecvCharacterState(packet);
        RecvManualService(packet);
    });
    m_router.On(WIZ_ITEM_MOVE, [this](Packet& packet) { RecvManualService(packet); });
    m_router.On(WIZ_ITEM_UPGRADE, [this](Packet& packet) { RecvUpgrade(packet); });
    m_router.On(WIZ_WARP_LIST, [this](Packet& packet) { RecvWarpList(packet); });
    m_router.On(WIZ_MERCHANT, [this](Packet& packet) { RecvMerchant(packet); });
    m_router.On(WIZ_MERCHANT_INOUT, [this](Packet& packet) { RecvMerchantInOut(packet); });
    m_router.On(WIZ_QUEST, [this](Packet& packet) { RecvQuest(packet); });
    m_router.On(WIZ_SELECT_MSG, [this](Packet& packet) { RecvDialog(packet); });
    m_router.On(WIZ_NPC_SAY, [this](Packet& packet) { if (m_world.isKo1298) RecvNpcSay(packet); });
    m_router.On(WIZ_USER_ACHIEVE, [this](Packet& packet) { if (!m_world.isKo1298) RecvAchievement(packet); });
    m_router.On(WIZ_KNIGHTS_PROCESS, [this](Packet& packet) { RecvKnights(packet); });
    m_router.On(WIZ_SURROUNDING_USER, [this](Packet& packet) { if (!m_world.isKo1298) RecvUserInfo(packet); });
    for (uint8 opcode : {WIZ_GENIE, WIZ_MINING, WIZ_LOYALTY_CHANGE, WIZ_ZONEABILITY, WIZ_CLASS_CHANGE})
        m_router.On(opcode, [this, opcode](Packet& packet) {
            if (m_world.isKo1298 && (opcode == WIZ_GENIE || opcode == WIZ_MINING))
                return;
            RecvExtras(packet);
        });
    for (uint8 opcode : {WIZ_ITEM_DROP, WIZ_BUNDLE_OPEN_REQ, WIZ_ITEM_GET, WIZ_ITEM_REMOVE})
        m_router.On(opcode, [this](Packet& packet) { RecvLoot(packet); });
    for (uint8 opcode : {WIZ_CHAT, WIZ_CHAT_TARGET, WIZ_PARTY, WIZ_EXCHANGE, WIZ_CHALLENGE, WIZ_FRIEND_PROCESS})
        m_router.On(opcode, [this, opcode](Packet& packet) {
            if (m_world.isKo1298 && opcode == WIZ_CHALLENGE)
                return;
            RecvSocial(packet);
        });
    for (uint8 opcode : {WIZ_TRADE_NPC, WIZ_REPAIR_NPC, WIZ_ITEM_TRADE, WIZ_ITEM_REPAIR})
        m_router.On(opcode, [this](Packet& packet) { RecvServicePacket(packet); });
    // Banka: açılış görüntüsü karakter durumuna, yatırma onayları hizmet gezisine
    m_router.On(WIZ_WAREHOUSE, [this](Packet& packet) {
        RecvCharacterState(packet);
        RecvServicePacket(packet); // okuyucular paketin kendi okuma konumunu kullanmaz
    });
    for (uint8 opcode : WorldState::Opcodes())
        m_router.On(opcode, world);
    // MYINFO hem karakter tablosunu hem dünyadaki kimlik/konumu doldurur
    m_router.On(WIZ_MYINFO, [this](Packet& packet) {
        RecvCharacterState(packet);
        RecvWorld(packet);
    });
    m_router.On(WIZ_SPEEDHACK_CHECK, [this](Packet& packet) { RecvSpeedHackCheck(packet); });
    // 1298/1299 WIZ_HARPY_BAN (0x81): oyun içi ban bildirimi
    m_router.On(WIZ_STORY, [this](Packet&) {
        if (!m_world.isKo1298)
            return;
        LOG_WARN("[{}] Oyun içi ban bildirimi alındı (0x81 WIZ_HARPY_BAN)!", GetName());
        FailLogin("Hesap engelli (oyun içi ban)", true);
    });
}

void PlayerCharacter::RecvWorld(Packet& packet)
{
    WorldReply reply;
    std::string error;
    if (!m_world.Apply(packet, reply, &error))
    {
        if (!error.empty())
            LOG_WARN("[{}] 0x{:02X} dünya paketi okunamadı: {} ({})", GetName(), packet.GetOpcode(), error, packet.ToHex());
        return;
    }
    for (const auto& out : reply.packets)
        SendGame(out);
    if (reply.zoneChanged)
    {
        LOG_INFO("[{}] Bölge değişti: {} ({:.1f}, {:.1f})", GetName(), m_world.zone, m_world.pos.x, m_world.pos.z);
        m_gameClock = {};
        StopMoving(false, "bölge değişti");
        if (m_gate.waitingWarp || !m_gate.list.empty())
            m_gate = {}, m_gate.status = "ışınlandı";
        m_loot.Clear();
        m_lootRun = {};
        m_partyLoot.claims.clear();
        m_partyLoot.own = 0;
        m_partyLoot.out.clear();
        CloseNpcTalk("bölge değişti");
        EnsureNavigation();
    }
    else if (reply.relocated)
    {
        StopMoving(false, "sunucu konumu değiştirdi");
        // Town / TP / Warp sonrası eski kutulara yürümeyi ve uzaktan 0x24/0x26 atmayı engelle
        if (m_lootRun.bundle && m_peerLoot.release)
            m_peerLoot.release(m_world.zone, m_lootRun.bundle, m_world.selfId);
        m_loot.Clear();
        m_lootRun.bundle = 0;
        m_lootRun.waiting = false;
        m_lootRun.walkBundle = 0;
        m_lootRun.status.clear();
    }
    if (reply.heightPending && m_nav.mesh)
        if (auto ground = m_nav.mesh->HighestSurface(m_world.pos.x, m_world.pos.z))
            m_world.pos.y = ground->y;
    if (reply.died)
    {
        StopMoving(false, "öldü");
        LOG_WARN("[{}] Karakter öldü (öldüren {})", GetName(), m_world.killerId);
        m_gameClock.townDueAt = 0;
        SetStatus("Öldü", "warn");
    }
    OnCombatEvents(reply);
    if (reply.respawned)
    {
        LOG_INFO("[{}] Yeniden doğdu ({:.1f}, {:.1f})", GetName(), m_world.pos.x, m_world.pos.z);
        SetStatus("Oyunda", "ok");
    }
    SendRegionRequests();
    // Anlık spawn tepkisi (0x0A): yeni düşman doğduğunda karakter boşta ise tick beklemeden hedefle
    if (reply.npcSpawned && m_assistant.Running() && !m_combat.castingSkill && m_world.target.id < 0 && !m_world.dead)
        TickAssistant(SteadyMs());
}

void PlayerCharacter::SendRegionRequests()
{
    if (m_world.pendingUsers.empty() && m_world.pendingNpcs.empty())
        return;
    std::vector<Packet> requests;
    m_world.TakeRegionRequests(requests);
    for (const auto& request : requests)
        SendGame(request);
}

// ------------------------------------------------------------------------------------------------
// Oyun tick'i
// ------------------------------------------------------------------------------------------------

void PlayerCharacter::StartGameTick()
{
    m_gameClock = {};
    ScheduleGameTick();
}

void PlayerCharacter::ScheduleGameTick()
{
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    m_gameTimer.expires_after(kGameTick);
    m_gameTimer.async_wait([weak](const asio::error_code& ec) {
        if (ec)
            return;
        auto self = weak.lock();
        if (!self)
            return;
        auto* player = static_cast<PlayerCharacter*>(self.get());
        if (player->GetStage() != PlayerStage::InGame)
            return;
        ThreadPool::BusyScope busy(player->GetName());
        player->GameTick();
        player->ScheduleGameTick();
    });
}

void PlayerCharacter::StopGameTick()
{
    m_gameTimer.cancel();
    m_gameClock = {};
    StopMoving(false, "oyundan çıkıldı");
    m_nav = {};
    m_combat = {};
    m_assistant.ResetRuntime();
    m_loot.Clear();
    m_lootRun = {};
    FinishTrip("oyundan çıkıldı", false);
    m_social.Clear();
    ResetTrade();
    m_socialRun = {};
    m_partyLoot = {};
    m_extras.zoneEffects = 0;
    CloseNpcTalk("oyundan çıkıldı");
    // Görev yanıt kuyruğu ve oturumda gönderilen bildirimler karaktere özeldir
    m_progress.replies.clear();
    m_progress.completions.clear();
    m_progress.sentAutomatic.clear();
    m_progress.completionQueue.clear();
    m_progress.progressReplyPending = false;
    m_progress.notifications.clear();
    m_progress.counterRecords.clear();
    m_extras.genieActive = false;
    m_itemOp = {};
    m_itemQueue.clear();
    m_npc = {};
    m_upgrade = {};
}

void PlayerCharacter::GameTick()
{
    const int64_t now = SteadyMs();
    TickMovement(now);
    TickCombat(now);
    TickServices(now);
    TickLoot(now);
    TickSocial(now);
    TickItems(now);
    TickUpgrade(now);
    TickExtras(now);
    TickGates(now);
    TickMerchant(now);
    TickProgress(now);
    TickAssistant(now);

    // Süresi biten buff: sunucunun bitiş bildirimi (WIZ_MAGIC_PROCESS 5) kaçtıysa 3 sn sonra listeden düşer;
    // aksi halde panelde kalır ve asistan "buff zaten var" sanıp yeniden atmaz
    if (std::erase_if(m_world.buffs, [now](const auto& b) { return b.second.expiresAt && now > b.second.expiresAt + 3000; }))
        ++m_world.revision;
    if (m_world.transformSkill && m_world.transformUntil && now > m_world.transformUntil + 3000)
    {
        m_world.transformSkill = 0;
        m_world.transformUntil = 0;
        ++m_world.revision;
    }

    if (m_world.target.id >= 0 && !m_world.dead && now - m_gameClock.lastTargetPoll >= kTargetPollMs)
    {
        const auto npc = m_world.npcs.find(uint32(m_world.target.id));
        const auto user = m_world.users.find(uint32(m_world.target.id));
        // Ölü oyuncu hedefte kalır (diriltme skill'leri için); ölü NPC bırakılır
        const bool alive = (npc != m_world.npcs.end() && !npc->second.dead) || user != m_world.users.end();
        if (alive)
        {
            SendGame(MakeTargetSelectPacket(m_world.target.id, false, m_world.isKo1298));
            m_gameClock.lastTargetPoll = now;
        }
        else
        {
            // Hedef bölgeden çıktı ya da öldü: bırakılır, HP sorgusu durur
            m_world.target = {};
            ++m_world.revision;
        }
    }

    if (m_gameClock.townDueAt && now >= m_gameClock.townDueAt)
    {
        m_gameClock.townDueAt = 0;
        if (!m_world.dead)
        {
            SendGame(MakeTownPacket());
            LOG_INFO("[{}] Kasabaya dönüş isteği gönderildi", GetName());
        }
    }

    SendRegionRequests();
    PublishWorld();
}

void PlayerCharacter::PublishWorld()
{
    if (m_world.revision == m_publishedWorldRevision)
        return;
    m_publishedWorldRevision = m_world.revision;
    auto summary = m_world.SummaryJson();
    summary.update(MovementJson());
    summary.update(CombatJson());
    summary.update(ServicesJson());
    summary.update(SocialJson());
    summary.update(ItemsJson());
    summary.update(UpgradeJson());
    summary.update(ExtrasJson());
    summary.update(GatesJson());
    summary["isKo1298"] = m_world.isKo1298;
    summary["classId"] = m_state.classId; // Web: sınıfın skill listesi
    summary["level"] = m_state.level;
    summary["nation"] = m_state.nation;     // Web: görev satırları (ulus)
    summary["sitting"] = m_combat.sitting;
    summary["server"] = m_flow.chosenServer;   // Web: sunucuyu hesaba eşleştir
    summary["channel"] = m_flow.chosenChannel;
    summary["skillPoints"] = m_state.skillPoints; // Web: açılmamış skill'ler
    std::lock_guard lock(m_errorMutex);
    m_worldSummary = std::move(summary);
    m_publicPos = {m_world.zone, m_world.pos, m_world.positionKnown};
}

// ------------------------------------------------------------------------------------------------
// Eylemler
// ------------------------------------------------------------------------------------------------

nlohmann::json PlayerCharacter::ActionTargetSelect(const nlohmann::json& args)
{
    const auto value = args.value("id", nlohmann::json());
    if (!value.is_number_integer())
        throw std::runtime_error("id sayı olmalı");
    const int64_t id = value.get<int64_t>();
    if (id > INT32_MAX)
        throw std::runtime_error(std::format("Hedef çevrede değil: {}", id));
    if (auto error = SelectTarget(id <= 0 ? -1 : int32(id)); !error.empty())
        throw std::runtime_error(error);
    return {{"target", id > 0 ? nlohmann::json(id) : nlohmann::json(nullptr)}};
}

nlohmann::json PlayerCharacter::ActionRespawn(const nlohmann::json&)
{
    if (!m_world.dead)
        throw std::runtime_error("Karakter ölü değil");
    SendGame(MakeRespawnPacket());
    LOG_INFO("[{}] Yeniden doğma isteği gönderildi", GetName());
    return {{"sent", true}};
}

nlohmann::json PlayerCharacter::ActionSit(const nlohmann::json& args)
{
    // WIZ_STATE_CHANGE [1][u16 2 otur / 1 kalk][u32 0]; verilmezse durum tersine çevrilir
    if (m_world.dead)
        throw std::runtime_error("Karakter ölü");
    const bool sit = args.contains("sit") ? args.value("sit", false) : !m_combat.sitting;
    if (sit && IsMoving())
        StopMoving(true, "otur");
    SendGame(MakeSitPacket(sit, m_world.isKo1298));
    m_combat.sitting = sit;
    ++m_world.revision;
    return {{"sitting", sit}};
}

nlohmann::json PlayerCharacter::ActionTown(const nlohmann::json&)
{
    if (m_world.dead)
        throw std::runtime_error("Ölüyken kasabaya dönülemez; önce yeniden doğun");
    m_gameClock.townDueAt = SteadyMs() + kTownDelayMs;
    return {{"queued", true}};
}
