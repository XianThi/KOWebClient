#pragma once

#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

// Sunucu kaynağındaki (src/shared/ByteBuffer.h) tiplerle aynı adlar; oradan taşınan paket kodu değişmeden derlenir.
using uint8 = uint8_t;
using uint16 = uint16_t;
using uint32 = uint32_t;
using uint64 = uint64_t;
using int8 = int8_t;
using int16 = int16_t;
using int32 = int32_t;
using int64 = int64_t;

using Bytes = std::vector<uint8>;

// Sunucudaki ByteBuffer'ın Manager uyarlaması. Davranış aynıdır:
//  - Yazma _wpos'a, okuma _rpos'a yapılır; little-endian, hizalama yok.
//  - Taşan okuma 0 döner ve _rpos yine ilerler (sunucu davranışı). Ayrıca ReadOverflow() işaretlenir.
//  - String: m_doubleByte ise uint16, değilse uint8 uzunluk öneki + sonlandırıcısız byte'lar (SByte()/DByte()).
// Farklar: okumalar memcpy ile yapılır (hizasız erişim yok), kopyalamada m_doubleByte da kopyalanır,
// ASSERT yerine std::length_error / std::out_of_range fırlatılır.
class ByteBuffer
{
public:
    static constexpr size_t DEFAULT_SIZE = 32;
    static constexpr size_t MAX_SIZE = 10000000; // sunucudaki 10 MB sınırı

    bool m_doubleByte = true;

    ByteBuffer() { _storage.reserve(DEFAULT_SIZE); }
    explicit ByteBuffer(size_t res) { _storage.reserve(res == 0 ? DEFAULT_SIZE : res); }
    ByteBuffer(const ByteBuffer&) = default;
    ByteBuffer(ByteBuffer&&) noexcept = default;
    ByteBuffer& operator=(const ByteBuffer&) = default;
    ByteBuffer& operator=(ByteBuffer&&) noexcept = default;
    virtual ~ByteBuffer() = default;

    void clear()
    {
        _storage.clear();
        _rpos = _wpos = 0;
        _readOverflow = false;
    }

    template <typename T> void append(T value) { append(&value, sizeof(value)); }
    template <typename T> void put(size_t pos, T value) { put(pos, &value, sizeof(value)); }

    // ---- Yazma
    ByteBuffer& operator<<(bool value) { append<char>(static_cast<char>(value)); return *this; }

    ByteBuffer& operator<<(uint8 value)  { append<uint8>(value); return *this; }
    ByteBuffer& operator<<(uint16 value) { append<uint16>(value); return *this; }
    ByteBuffer& operator<<(uint32 value) { append<uint32>(value); return *this; }
    ByteBuffer& operator<<(uint64 value) { append<uint64>(value); return *this; }

    ByteBuffer& operator<<(int8 value)  { append<int8>(value); return *this; }
    ByteBuffer& operator<<(int16 value) { append<int16>(value); return *this; }
    ByteBuffer& operator<<(int32 value) { append<int32>(value); return *this; }
    ByteBuffer& operator<<(int64 value) { append<int64>(value); return *this; }
    ByteBuffer& operator<<(float value) { append<float>(value); return *this; }

    // Diğer buffer'ın yazılmış kısmını (0.._wpos) ekler.
    ByteBuffer& operator<<(const ByteBuffer& value)
    {
        if (value.wpos())
            append(value.contents(), value.wpos());
        return *this;
    }

    // ---- Okuma
    ByteBuffer& operator>>(bool& value) { value = read<char>() > 0; return *this; }

    ByteBuffer& operator>>(uint8& value)  { value = read<uint8>(); return *this; }
    ByteBuffer& operator>>(uint16& value) { value = read<uint16>(); return *this; }
    ByteBuffer& operator>>(uint32& value) { value = read<uint32>(); return *this; }
    ByteBuffer& operator>>(uint64& value) { value = read<uint64>(); return *this; }

    ByteBuffer& operator>>(int8& value)  { value = read<int8>(); return *this; }
    ByteBuffer& operator>>(int16& value) { value = read<int16>(); return *this; }
    ByteBuffer& operator>>(int32& value) { value = read<int32>(); return *this; }
    ByteBuffer& operator>>(int64& value) { value = read<int64>(); return *this; }
    ByteBuffer& operator>>(float& value) { value = read<float>(); return *this; }

    // KO string bayrağı: uzunluk öneki tek byte (SByte) ya da çift byte (DByte, varsayılan).
    void SByte() { m_doubleByte = false; }
    void DByte() { m_doubleByte = true; }

    ByteBuffer& operator<<(const std::string& value) { return writeString(value.data(), value.size()); }
    ByteBuffer& operator<<(const char* str) { return writeString(str, std::strlen(str)); }

    ByteBuffer& operator>>(std::string& value)
    {
        value.clear();
        size_t len = m_doubleByte ? read<uint16>() : read<uint8>();
        if (_rpos + len <= size())
        {
            value.assign(reinterpret_cast<const char*>(_storage.data() + _rpos), len);
            _rpos += len;
        }
        else
        {
            _readOverflow = true; // sunucuda olduğu gibi string boş kalır, _rpos ilerlemez
        }
        return *this;
    }

    uint8 operator[](size_t pos) const { return read<uint8>(pos); }

    size_t rpos() const { return _rpos; }
    size_t rpos(size_t rpos) { return _rpos = rpos; }
    size_t wpos() const { return _wpos; }
    size_t wpos(size_t wpos) { return _wpos = wpos; }

    template <typename T> T read()
    {
        T r = read<T>(_rpos);
        _rpos += sizeof(T);
        return r;
    }

    template <typename T> T read(size_t pos) const
    {
        if (pos + sizeof(T) > size())
        {
            _readOverflow = true;
            return T{};
        }
        T value;
        std::memcpy(&value, _storage.data() + pos, sizeof(T));
        return value;
    }

    void read(void* dest, size_t len)
    {
        if (_rpos + len <= size())
        {
            std::memcpy(dest, _storage.data() + _rpos, len);
        }
        else
        {
            std::memset(dest, 0, len);
            _readOverflow = true;
        }
        _rpos += len;
    }

    // Okunacak byte kalmadı mı / okuma verinin sonunu aştı mı?
    size_t remaining() const { return _rpos < size() ? size() - _rpos : 0; }
    bool ReadOverflow() const { return _readOverflow; }

    const uint8* contents() const { return _storage.data(); }
    size_t size() const { return _storage.size(); }

    // one should never use resize
    void resize(size_t newsize)
    {
        _storage.resize(newsize);
        _rpos = 0;
        _wpos = size();
    }

    void reserve(size_t ressize) { if (ressize > size()) _storage.reserve(ressize); }

    // Sunucudaki gibi sonlandırıcı (\0) dahil ekler; uzunluk öneki yazmaz.
    void append(const std::string& str) { append(str.c_str(), str.size() + 1); }
    void append(const char* src, size_t cnt) { append(static_cast<const void*>(src), cnt); }
    void append(const uint8* src, size_t cnt) { append(static_cast<const void*>(src), cnt); }
    void append(const void* src, size_t cnt)
    {
        if (!cnt)
            return;
        if (_wpos + cnt > MAX_SIZE)
            throw std::length_error("ByteBuffer 10 MB sınırını aşıyor");

        if (_storage.size() < _wpos + cnt)
            _storage.resize(_wpos + cnt);

        std::memcpy(_storage.data() + _wpos, src, cnt);
        _wpos += cnt;
    }

    void append(const ByteBuffer& buffer) { if (buffer.size() > 0) append(buffer.contents(), buffer.size()); }
    void append(const ByteBuffer& buffer, size_t len)
    {
        if (buffer._rpos + len > buffer.size())
            throw std::out_of_range("ByteBuffer::append okuma sınırı aşıldı");
        append(buffer.contents() + buffer._rpos, len);
    }

    void put(size_t pos, const void* src, size_t cnt)
    {
        if (pos + cnt > size())
            throw std::out_of_range("ByteBuffer::put yazma sınırı aşıldı");
        std::memcpy(_storage.data() + pos, src, cnt);
    }

protected:
    ByteBuffer& writeString(const char* str, size_t length)
    {
        if (length > (m_doubleByte ? 0xFFFFu : 0xFFu))
            throw std::length_error(m_doubleByte ? "String 65535 byte'tan uzun olamaz" : "SByte string 255 byte'tan uzun olamaz");
        uint16 len = static_cast<uint16>(length);
        append(&len, m_doubleByte ? 2 : 1); // little-endian: ilk byte düşük byte
        append(str, length);
        return *this;
    }

    // read and write positions
    size_t _rpos = 0, _wpos = 0;
    mutable bool _readOverflow = false;
    std::vector<uint8> _storage;
};
