#pragma once

#include "Net/Cryption.h"
#include "Net/Packet.h"

#include <string>
#include <vector>

struct CodecStats
{
    uint64 rxFrames = 0, rxPlain = 0, rxEnc1 = 0, rxEnc2 = 0, rxCompressed = 0;
    uint64 rxLegacyHeader = 0, rxLegacyFallback = 0, handshakes = 0;
};

struct HandshakeInfo
{
    enum class Kind : uint8 { None, KeyRequest, VersionCheck };
    Kind kind = Kind::None;
    size_t keyLength = 0;
    uint8 mode = 0;     // yalnızca AES WIZ_VERSION_CHECK
    int16 version = 0;  // yalnızca WIZ_VERSION_CHECK
    Bytes publicKey;    // yalnızca JvCryption (8 bayt)
};

enum class CodecHandshakeMode : uint8
{
    Aes        = 0, // F2 / 2B AES-CBC (USKO)
    JvCryption = 1, // 2B [i16 ver][u64 publicKey] -> Legacy XOR (1298/1299)
    None       = 2, // El sıkışmada şifre açılmaz (düz metin)
};

struct CodecOptions
{
    CodecHandshakeMode handshakeMode = CodecHandshakeMode::Aes;
    Bytes legacyPrivateKey = Cryption::LegacyPrivateKey(); // 8 bayt
    Bytes staticPublicKey;                                 // boş: 2B'den dinamik; 8 bayt: bağlantıda hemen aktif
    uint8 compressHeaderSize = 12;                         // 12 (USKO) veya 8 (1298)
    bool unpackBatch0x44 = false;                          // WIZ_CONTINOUS_PACKET (0x44) yığın paketlerini aç
};

// Oyun sunucusu TCP akışı (ManagerApp PacketCodec'ten aktarıldı). Her bağlantının kendi codec'i vardır.
//
//  Çerçeve:  AA 55 | uzunluk (u16, 1..32767) | gövde | 55 AA
//  Kripto kapalı:  gövde = [opcode][veri]
//  Kripto açık:    TX gövde = 01 | AES([seq][opcode][veri])   (seq yalnızca useSequence açıkken, 1..250)
//                  RX gövde = 01 | AES(oturum anahtarı) veya 02 | AES(sabit anahtar)
//  Anahtar el sıkışması: gelen OP_KEY_REQ (F2) / WIZ_VERSION_CHECK (2B) paketindeki anahtar,
//  aynı okumadaki bir sonraki çerçeveden itibaren geçerli olur. F2 sırayı kapatır, 2B açar.
//  0x42 sıkışık paketler açılıp içindeki asıl paket teslim edilir.
//
// TcpConnection codec'i yalnızca kendi strand'inde kullanır; kilit gerekmez.
class GamePacketCodec : public IPacketFramer
{
public:
    static constexpr size_t MaxBody = 32767;

    GamePacketCodec() = default;
    explicit GamePacketCodec(CodecOptions options);

    void Configure(CodecOptions options);
    const CodecOptions& GetOptions() const { return m_options; }

    void Encode(const Packet& packet, std::vector<uint8>& out) override;
    bool Decode(const uint8* data, size_t size, std::vector<Packet>& out) override;
    std::string LastError() const override { return m_lastError; }

    void SetKey(const Bytes& raw);
    const Bytes& GetKey() const { return m_key; }
    bool EncryptionEnabled() const { return m_aesEnabled; }
    void SetLegacy(bool enabled, const Bytes& publicKey = Bytes(8), const Bytes& privateKey = Cryption::LegacyPrivateKey());
    bool LegacyEnabled() const { return m_legacyEnabled; }

    void SetUseSequence(bool enabled) { m_useSequence = enabled; }
    bool GetUseSequence() const { return m_useSequence; }
    uint8 GetSequence() const { return m_sequence; }
    void SetStrictPadding(bool enabled) { m_strictPadding = enabled; }

    bool HandshakeReceived() const { return m_handshake.kind != HandshakeInfo::Kind::None; }
    const HandshakeInfo& GetHandshake() const { return m_handshake; }
    const CodecStats& GetStats() const { return m_stats; }

    void Reset();

    // Tek gövde kodlama/çözme (çerçevesiz). Sıra sayacı yalnızca başarılı kodlamada ilerler.
    Bytes EncodeBody(const Packet& packet);
    Packet DecodeBody(const Bytes& body);

    static Bytes Frame(const Bytes& body);
    // Tampondaki tam çerçeveleri ayıklar, tüketilen kısmı siler. AA 55 öncesindeki çöp baytlar atlanır.
    static void Deframe(Bytes& buffer, std::vector<Bytes>& out);

private:
    void ApplyHandshake(const Packet& packet);
    void UnpackPacket(Packet packet, std::vector<Packet>& out, size_t depth = 0);

    CodecOptions m_options;
    Bytes m_key;
    Bytes m_rx;
    Bytes m_legacyKey = Cryption::LegacyPrivateKey();
    bool m_aesEnabled = false;
    bool m_legacyEnabled = false;
    bool m_useSequence = true;
    bool m_strictPadding = false;
    uint8 m_sequence = 0;
    uint32 m_legacySequence = 0;
    HandshakeInfo m_handshake;
    CodecStats m_stats;
    std::string m_lastError;
};
