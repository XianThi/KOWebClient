#pragma once

#include "Game/LoginPackets.h"
#include "Net/Packet.h"

#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// Ulus seçimi ve karakter oluşturma (ManagerApp CharacterCreation'dan aktarıldı).
// Kurallar istemcinin NewChrValue.tbl tablosundan çıkarılmıştır; Data.db'deki CharacterCreation* tablolarından yüklenir (GameData).
//
//   Ulus:     WIZ_SEL_NATION | nation (1 Karus, 2 El Morad)        -> yanıt: 1/2 = kabul
//   Oluştur:  WIZ_NEW_CHAR | slot | u16 ad uzunluğu | ad | ırk u8 | sınıf u16 | yüz u8 | saç u32 | 5 stat u8
//             (saç: üst bayt stil, alt 24 bit renk; statlar STR HP DEX INT MP)  -> yanıt: 0 = başarılı

// Doğrulama hatası: status, istemcinin hata metni kimliğine karşılık gelir (createErrorTextIds).
class CreationError : public std::runtime_error
{
public:
    CreationError(unsigned status, const std::string& message) : std::runtime_error(message), m_status(status) {}
    unsigned GetStatus() const { return m_status; }

private:
    unsigned m_status;
};

struct CharacterCreationState
{
    uint8 nation = 0;              // 0: hesapta ulus yok
    bool pending = false;          // sunucu yanıtı bekleniyor
    uint8 pendingOpcode = 0;
    nlohmann::json result = nlohmann::json::object(); // son işlemin sonucu {operation, status, success, message}

    // Web'e gönderilen özet: ulusun ırk/sınıf seçenekleri, stat sırası, sınırlar, son sonuç
    nlohmann::json ToJson(bool isKo1298 = false) const;
};

const nlohmann::json& CharacterCreationMetadata();
bool IsLoginNationResult(uint8 result); // WIZ_LOGIN sonucu: 0 ulus yok, 1 Karus, 2 El Morad

Packet MakeSelectNationPacket(uint8 nation);
// payload: {slot, name, race, classId, face, hair, attributes[5]}; kurallara uymazsa CreationError fırlatır.
Packet MakeNewCharacterPacket(const nlohmann::json& payload, uint8 nation, const std::vector<CharacterSlot>& slots, bool isKo1298 = false);

// Sunucu durum kodu -> istemci metni (createErrorTextIds + texts)
std::string CreationErrorText(unsigned status, const std::string& fallback);
std::string NationErrorText(uint8 status);
