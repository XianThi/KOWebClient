#pragma once

#include "Net/ByteBuffer.h"

#include <stdexcept>
#include <string>

// Protokol (çerçeve / şifre / sıkıştırma) hatası. Bağlantı bu hatayla kapatılır.
class ProtocolError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class CryptoError : public ProtocolError
{
public:
    CryptoError(int code, const std::string& message)
        : ProtocolError("crypto " + std::to_string(code) + ": " + message), m_code(code) {}
    int GetCode() const { return m_code; }

private:
    int m_code;
};

// Oyun protokolünün şifre/sıkıştırma araçları (ManagerApp Proto'dan aktarıldı). Yalnızca static metodlar.
//
//  AES-128/192/256-CBC, IV her pakette sabit IV'ye döner. TX: PKCS7, RX: dolgu esnek (native istemci gibi).
//  Gövde seçicisi: 01 = oturum anahtarı, 02 = sabit (ENC2) anahtar.
//  Legacy: 8 baytlık XOR akışı + CRC32 (FC 1E başlıklı).
//  0x42 WIZ_COMPRESS_PACKET: [u32 sıkışık][u32 açık][u32 kullanılmıyor][LZF]
class Cryption
{
public:
    Cryption() = delete;

    static constexpr size_t MaxExpanded = 8 * 1024 * 1024; // LZF açılımı için yerel sınır

    // ---- AES
    static Bytes NormalizeKey(const Bytes& raw); // 1..32 bayt -> 16/24/32 (sıfırla doldurulur)
    static const Bytes& Enc2Key();
    static Bytes Encrypt(const Bytes& key, const Bytes& data);
    static Bytes Decrypt(const Bytes& key, const uint8* data, size_t size, bool strictPadding = false);
    // 01|AES(...) veya 02|AES(...) gövdesini çözer.
    static Bytes DecodeAesBody(const Bytes& sessionKey, const Bytes& body, bool strictPadding = false);

    // ---- Legacy XOR
    static const Bytes& LegacyPrivateKey();
    static Bytes LegacyXor(const Bytes& data, const Bytes& key);
    static Bytes LegacyTx(const Bytes& data, const Bytes& key, uint32 sequence);
    static Bytes LegacyRx(const Bytes& data, const Bytes& key, bool& matched);

    // ---- LZF
    static Bytes LzfDecompress(const uint8* data, size_t size, size_t outSize);
    // 0x42 payload'ı -> [opcode][payload]. headerSize: 12 (USKO u32+u32+u32) veya 8 (1298 u16+u16+u32)
    static Bytes UnwrapCompressed(const Bytes& payload, uint8 headerSize = 12);

    // ---- Şifre -> PW-TOKEN (istemci exe sub_6FD530)
    static std::string MakePasswordToken(const std::string& password);
};
