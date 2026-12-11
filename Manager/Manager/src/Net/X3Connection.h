#pragma once

#include "Core/SystemErrorText.h"
#include "Net/AsioCommon.h"
#include "Net/X3Protocol.h"

#include <chrono>
#include <deque>
#include <functional>
#include <utility>

// Tek bir X3R1 TCP bağlantısı (ManagerApp x3::Connection'dan birebir aktarıldı).
// Tüm işlemler (Close dahil) verilen strand üzerinde çalışır. Kapanan bağlantı yeniden kullanılmaz.
class X3Connection : public std::enable_shared_from_this<X3Connection>
{
public:
    using PacketHandler = std::function<void(X3PacketType, const Bytes&)>;
    using CloseHandler = std::function<void(const std::string&)>;

    explicit X3Connection(Strand strand) : m_socket(strand), m_deadline(strand) {}

    asio::ip::tcp::socket& Socket() { return m_socket; }
    bool IsClosed() const { return m_closed; }

    void Start(PacketHandler onPacket, CloseHandler onClose, std::chrono::seconds timeout)
    {
        m_onPacket = std::move(onPacket);
        m_onClose = std::move(onClose);
        asio::error_code ec;
        m_socket.set_option(asio::ip::tcp::no_delay(true), ec);
        SetTimeout(timeout);
        ReadHeader();
    }

    void SetTimeout(std::chrono::seconds timeout)
    {
        m_timeout = timeout;
        RefreshDeadline();
    }

    void Send(X3PacketType type, const Bytes& body = {}, std::function<void()> sent = {})
    {
        if (m_closed)
        {
            if (sent)
                sent();
            return;
        }
        if (m_writes.size() >= 64)
        {
            Close("gönderim kuyruğu sınırı aşıldı");
            if (sent)
                sent();
            return;
        }
        const bool busy = !m_writes.empty();
        m_writes.push_back({X3Protocol::Encode(type, body), std::move(sent)});
        if (!busy)
            WriteNext();
    }

    void Close(const std::string& reason)
    {
        if (m_closed)
            return;
        m_closed = true;
        asio::error_code ignored;
        m_deadline.cancel();
        m_socket.cancel(ignored);
        m_socket.shutdown(asio::ip::tcp::socket::shutdown_both, ignored);
        m_socket.close(ignored);
        // Yazma handler'ı iptal tamamlanana kadar kendi tamponunu tutar.
        auto writes = std::move(m_writes);
        m_writes.clear();
        for (auto& write : writes)
            if (write.sent)
                write.sent();
        if (m_onClose)
            m_onClose(reason);
    }

private:
    void RefreshDeadline()
    {
        if (m_closed)
            return;
        m_deadline.expires_after(m_timeout);
        auto self = shared_from_this();
        m_deadline.async_wait([self](const asio::error_code& ec) {
            if (!ec)
                self->Close("alım zaman aşımı");
        });
    }

    void ReadHeader()
    {
        if (m_closed || m_reading)
            return;
        m_reading = true;
        auto self = shared_from_this();
        asio::async_read(m_socket, asio::buffer(m_header), [self](const asio::error_code& ec, size_t) {
            if (self->m_closed)
                return;
            if (ec)
            {
                self->Close("okuma: " + SystemErrorText(ec));
                return;
            }
            size_t length = 0;
            if (!X3Protocol::DecodeHeader(self->m_header, self->m_type, length))
            {
                self->Close("geçersiz paket başlığı veya uzunluğu");
                return;
            }
            self->m_body.resize(length);
            if (length == 0)
                self->Dispatch();
            else
                self->ReadBody();
        });
    }

    void ReadBody()
    {
        auto self = shared_from_this();
        asio::async_read(m_socket, asio::buffer(m_body), [self](const asio::error_code& ec, size_t) {
            if (self->m_closed)
                return;
            if (ec)
            {
                self->Close("okuma: " + SystemErrorText(ec));
                return;
            }
            self->Dispatch();
        });
    }

    void Dispatch()
    {
        m_reading = false;
        m_onPacket(m_type, m_body);
        if (m_closed)
            return;
        // Süreyi yalnızca durum makinesinin kabul ettiği tam paket yeniler.
        RefreshDeadline();
        ReadHeader();
    }

    void WriteNext()
    {
        auto self = shared_from_this();
        auto bytes = m_writes.front().bytes;
        asio::async_write(m_socket, asio::buffer(*bytes), [self, bytes](const asio::error_code& ec, size_t) {
            if (self->m_closed)
                return;
            if (ec)
            {
                self->Close("yazma: " + SystemErrorText(ec));
                return;
            }
            auto sent = std::move(self->m_writes.front().sent);
            self->m_writes.pop_front();
            if (sent)
                sent();
            if (!self->m_writes.empty())
                self->WriteNext();
        });
    }

    struct Write
    {
        std::shared_ptr<const Bytes> bytes;
        std::function<void()> sent;
    };

    asio::ip::tcp::socket m_socket;
    asio::steady_timer m_deadline;
    std::chrono::seconds m_timeout{300};
    std::array<uint8_t, X3Protocol::HeaderLength> m_header{};
    Bytes m_body;
    X3PacketType m_type{};
    std::deque<Write> m_writes;
    PacketHandler m_onPacket;
    CloseHandler m_onClose;
    bool m_closed = false;
    bool m_reading = false;
};
