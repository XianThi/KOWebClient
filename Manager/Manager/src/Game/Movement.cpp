#include "Game/Movement.h"
#include "Net/GamePacketOpcodes.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace
{
double Flat(const Position& a, const Position& b)
{
    return std::hypot(double(b.x) - a.x, double(b.z) - a.z);
}

Position Direction(const Position& a, const Position& b)
{
    const double d = Flat(a, b);
    return d > 1e-10 ? Position{float((b.x - a.x) / d), 0, float((b.z - a.z) / d)} : Position{};
}

Position Lerp(const Position& a, const Position& b, double t)
{
    return {float(a.x + (b.x - a.x) * t), float(a.y + (b.y - a.y) * t), float(a.z + (b.z - a.z) * t)};
}

bool Collinear(const Position& a, const Position& b, const Position& c)
{
    const double ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - b.x, vy = c.y - b.y, vz = c.z - b.z;
    const double u = Flat(a, b), v = Flat(b, c);
    return u < 1e-10 || v < 1e-10
        || (ux * vx + uy * vy + uz * vz > 0 && std::hypot(std::hypot(uy * vz - uz * vy, uz * vx - ux * vz), ux * vy - uy * vx) <= 1e-8 * u * v);
}

// İstemci MULSS + CVTTSS2SI: x10, sıfıra doğru kırpılır
uint16 Word(float value, bool signedValue)
{
    const double t = std::trunc(double(value) * 10.0);
    if (!std::isfinite(t) || t < (signedValue ? -32768 : 0) || t > (signedValue ? 32767 : 65535))
        throw std::runtime_error("Hareket değeri aralık dışında");
    return static_cast<uint16>(static_cast<int32_t>(t));
}

constexpr double kPeriod = 1.5;   // başla/devam paketinden sonra bekleme
constexpr double kWindowA = 1.17; // erken dönüş pencereleri (sırayla)
constexpr double kWindowB = 1.40;
constexpr double kTurnDot = 0.6;
} // namespace

Packet MakeMovePacket(const Position& predicted, const Position& current, float speed, uint8 flag, bool isKo1298)
{
    Packet p(WIZ_MOVE);
    if (isKo1298)
    {
        // 1298 (KnightOnline-Godot ingame.gd:3913): [hedef x u16][z u16][y i16][hız u16][bayrak u8] (9 bayt)
        p << Word(predicted.x, false) << Word(predicted.z, false) << Word(predicted.y, true) << Word(speed, false) << flag;
        return p;
    }
    p << Word(predicted.x, false) << Word(predicted.z, false) << Word(predicted.y, true) << Word(speed, true) << flag
      << Word(current.x, false) << Word(current.z, false) << Word(current.y, true);
    return p;
}

Packet MakeSitPacket(bool sit, bool isKo1298)
{
    Packet p(WIZ_STATE_CHANGE);
    if (isKo1298)
        p << uint8(1) << int16(sit ? 2 : 1);
    else
        p << uint8(1) << uint16(sit ? 2 : 1) << uint32(0);
    return p;
}

std::optional<Packet> MoveCadence::Send(bool moving, bool continuous, const Position& current, const Position& predicted, float speed, bool isKo1298)
{
    const bool zero = !moving || int(speed * 10.f) == 0;
    if (zero && m_stopped)
        return std::nullopt;
    m_stopped = zero;
    const Position target = moving ? predicted : current;
    Packet packet = MakeMovePacket(target, current, moving ? speed : 0.f, uint8(2 * continuous + moving), isKo1298);
    m_alternate = !m_alternate;
    m_previous = current;
    m_prediction = target;
    if (moving)
        m_remaining = kPeriod;
    return packet;
}

std::optional<Packet> MoveCadence::Tick(double elapsed, const Position& current, const Position& forward, const Position& predicted, float speed, bool isKo1298)
{
    m_remaining -= elapsed;
    const bool moved = current.x != m_previous.x || current.z != m_previous.z || std::abs(current.y - m_previous.y) >= 1.f;
    if (!moved)
        return std::nullopt;
    if (m_remaining < 0)
        return Send(true, true, current, predicted, speed, isKo1298);
    if (speed == 0 || m_remaining >= (m_alternate ? kWindowA : kWindowB))
        return std::nullopt;
    const Position old = Direction(m_previous, m_prediction);
    if (old.x * forward.x + old.z * forward.z < kTurnDot)
        return Send(true, true, current, predicted, speed, isKo1298);
    return std::nullopt;
}

MoveRoute::MoveRoute(std::vector<Position> points, float speed) : m_speed(speed)
{
    for (const auto& p : points)
    {
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            throw std::runtime_error("Geçersiz rota noktası");
        if (!m_turns.empty() && Flat(m_turns.back(), p) < 1e-6 && std::abs(m_turns.back().y - p.y) < 1e-3)
            continue;
        while (m_turns.size() > 1 && Collinear(m_turns[m_turns.size() - 2], m_turns.back(), p))
            m_turns.pop_back();
        m_turns.push_back(p);
    }
    m_cumulative.push_back(0);
    for (size_t i = 1; i < m_turns.size(); ++i)
        m_cumulative.push_back(m_cumulative.back() + Flat(m_turns[i - 1], m_turns[i]));
}

Position MoveRoute::Advance(double seconds)
{
    if (Empty())
        return m_turns.empty() ? Position{} : m_turns.front();
    m_travelled = std::min(m_cumulative.back(), m_travelled + seconds * m_speed);
    while (m_segment + 2 < m_turns.size() && m_travelled >= m_cumulative[m_segment + 1] - 1e-8)
        ++m_segment;
    return Current();
}

Position MoveRoute::Current() const
{
    if (Empty())
        return m_turns.empty() ? Position{} : m_turns.front();
    const double length = m_cumulative[m_segment + 1] - m_cumulative[m_segment];
    const double t = length > 0 ? std::clamp((m_travelled - m_cumulative[m_segment]) / length, 0.0, 1.0) : 1.0;
    return Lerp(m_turns[m_segment], m_turns[m_segment + 1], t);
}

Position MoveRoute::Forward() const
{
    return Empty() ? Position{} : Direction(m_turns[m_segment], m_turns[m_segment + 1]);
}

Position MoveRoute::Predicted() const
{
    if (Empty())
        return Current();
    const Position current = Current();
    const Position& corner = m_turns[m_segment + 1];
    const double remaining = Flat(current, corner);
    const double advance = std::min(remaining, double(m_speed) * kPeriod);
    return remaining > 0 ? Lerp(current, corner, advance / remaining) : corner;
}
