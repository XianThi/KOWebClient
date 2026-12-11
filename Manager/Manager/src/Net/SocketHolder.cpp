#include "Net/SocketHolder.h"

SocketHolder::SocketHolder(asio::io_context& io, std::string name)
    : m_strand(asio::make_strand(io))
    , m_name(std::move(name))
{
}

SocketHolder::~SocketHolder()
{
    std::lock_guard lock(m_slotMutex);
    for (auto& [id, slot] : m_slots)
    {
        if (slot.connection)
            slot.connection->Close();
    }
}

std::unique_ptr<IPacketFramer> SocketHolder::CreateFramer(SlotId)
{
    return std::make_unique<DefaultPacketFramer>();
}

void SocketHolder::OpenSocket(SlotId slot, const std::string& host, uint16_t port, const ProxyConfig& proxy,
    std::optional<std::chrono::milliseconds> timeout, const TransportConfig& transport)
{
    auto connection = std::make_shared<TcpConnection>(m_strand, CreateFramer(slot));
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    const TcpConnection* raw = connection.get();

    // Eski (kapatılmış/değiştirilmiş) bağlantılardan gelen callback'ler IsCurrent ile elenir.
    TcpConnection::Handlers handlers;
    handlers.onConnected = [weak, slot, raw] {
        if (auto self = weak.lock(); self && self->IsCurrent(slot, raw))
        {
            ThreadPool::BusyScope busy(self->m_name);
            self->OnSocketConnected(slot);
        }
    };
    handlers.onConnectFailed = [weak, slot, raw](const asio::error_code& ec) {
        if (auto self = weak.lock(); self && self->IsCurrent(slot, raw))
        {
            ThreadPool::BusyScope busy(self->m_name);
            self->OnSocketConnectFailed(slot, ec);
        }
    };
    handlers.onPacket = [weak, slot, raw](Packet& packet) {
        if (auto self = weak.lock(); self && self->IsCurrent(slot, raw))
        {
            ThreadPool::BusyScope busy(self->m_name);
            self->OnSocketPacket(slot, packet);
        }
    };
    handlers.onDisconnected = [weak, slot, raw](const asio::error_code& ec) {
        if (auto self = weak.lock(); self && self->IsCurrent(slot, raw))
        {
            ThreadPool::BusyScope busy(self->m_name);
            self->OnSocketDisconnected(slot, ec);
        }
    };
    connection->SetHandlers(std::move(handlers));

    std::shared_ptr<TcpConnection> previous;
    {
        std::lock_guard lock(m_slotMutex);
        Slot& entry = m_slots[slot];
        previous = std::move(entry.connection);
        entry.connection = connection;
        entry.host = host;
        entry.port = port;
        entry.proxy = proxy.ToString();
    }

    if (previous)
        previous->Close();
    connection->Connect(host, port, timeout.value_or(m_connectTimeout), proxy, transport);
}

void SocketHolder::RunBlocking(std::string label, std::function<void()> work, std::function<void()> done)
{
    std::weak_ptr<SocketHolder> weak = weak_from_this();
    auto finish = [weak, done = std::move(done)] {
        if (auto self = weak.lock(); self && done)
        {
            ThreadPool::BusyScope busy(self->m_name);
            done();
        }
    };

    ThreadPool* pool = m_workPool;
    if (!pool)
    {
        asio::post(m_strand, [work = std::move(work), finish = std::move(finish)] {
            work();
            finish();
        });
        return;
    }
    pool->Post(m_name + ": " + label, std::move(work), m_strand, std::move(finish));
}

bool SocketHolder::SendTo(SlotId slot, const Packet& packet)
{
    auto connection = GetConnection(slot);
    return connection && connection->Send(packet);
}

bool SocketHolder::SendRawTo(SlotId slot, std::vector<uint8_t> bytes)
{
    auto connection = GetConnection(slot);
    return connection && connection->SendRaw(std::move(bytes));
}

void SocketHolder::CloseSocket(SlotId slot)
{
    std::shared_ptr<TcpConnection> connection;
    {
        std::lock_guard lock(m_slotMutex);
        auto it = m_slots.find(slot);
        if (it == m_slots.end())
            return;
        connection = std::move(it->second.connection);
    }
    if (connection)
        connection->Close();
}

void SocketHolder::CloseAllSockets()
{
    std::vector<std::shared_ptr<TcpConnection>> connections;
    {
        std::lock_guard lock(m_slotMutex);
        for (auto& [id, slot] : m_slots)
        {
            if (slot.connection)
                connections.push_back(std::move(slot.connection));
        }
    }
    for (auto& connection : connections)
        connection->Close();
}

bool SocketHolder::IsSocketConnected(SlotId slot) const
{
    auto connection = GetConnection(slot);
    return connection && connection->IsConnected();
}

SocketHolder::SocketInfo SocketHolder::GetSocketInfo(SlotId slot) const
{
    SocketInfo info;
    std::lock_guard lock(m_slotMutex);
    auto it = m_slots.find(slot);
    if (it == m_slots.end())
        return info;

    info.host = it->second.host;
    info.port = it->second.port;
    info.proxy = it->second.proxy;
    if (const auto& connection = it->second.connection)
    {
        info.connected = connection->IsConnected();
        info.bytesSent = connection->BytesSent();
        info.bytesReceived = connection->BytesReceived();
        info.packetsSent = connection->PacketsSent();
        info.packetsReceived = connection->PacketsReceived();
    }
    return info;
}

bool SocketHolder::IsCurrent(SlotId slot, const TcpConnection* connection) const
{
    std::lock_guard lock(m_slotMutex);
    auto it = m_slots.find(slot);
    return it != m_slots.end() && it->second.connection.get() == connection;
}

std::shared_ptr<TcpConnection> SocketHolder::GetConnection(SlotId slot) const
{
    std::lock_guard lock(m_slotMutex);
    auto it = m_slots.find(slot);
    return it == m_slots.end() ? nullptr : it->second.connection;
}
