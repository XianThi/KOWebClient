#pragma once

#include "Game/WorldState.h"

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

// İstemcinin yürüyüş paketleri (WIZ_MOVE) ve gönderim ritmi. Eski Native/Movement'tan aktarıldı (Docs/WIZ_MOVE_TR.md).
//   WIZ_MOVE: [tahmini x u16][z u16][y i16][hız i16][bayrak u8][şimdiki x u16][z u16][y i16]  (değerler x10, kırpılmış)
//   bayrak: 1 başla, 3 devam, 0 dur. Her başla/devam paketinden sonra 1.5 sn beklenir; bu sürede yön 0.6'dan fazla
//   değişirse (kosinüs) 1.17 / 1.40 sn pencerelerinden sonra (sırayla) erken devam paketi gönderilir.

Packet MakeMovePacket(const Position& predicted, const Position& current, float speed, uint8 flag, bool isKo1298 = false);
Packet MakeSitPacket(bool sit, bool isKo1298 = false);

class MoveCadence
{
public:
    // Başla/devam (moving) veya dur paketi; aynı dur paketi iki kez gönderilmez.
    std::optional<Packet> Send(bool moving, bool continuous, const Position& current, const Position& predicted, float speed, bool isKo1298 = false);
    // elapsed saniye geçti; gerekirse devam paketi
    std::optional<Packet> Tick(double elapsed, const Position& current, const Position& forward, const Position& predicted, float speed, bool isKo1298 = false);

private:
    bool m_stopped = true;
    bool m_alternate = false;
    double m_remaining = 0;
    Position m_previous{}, m_prediction{};
};

// Bir rota boyunca ilerleme: köşe noktaları, katedilen mesafe ve istemci tahmini (1.5 sn ileri, sonraki köşeye kadar).
class MoveRoute
{
public:
    MoveRoute() = default;
    // Ardışık çakışan ve doğrusal noktalar atılır (dönüşler ve yükseklik kırılmaları korunur).
    MoveRoute(std::vector<Position> points, float speed);

    bool Empty() const { return m_turns.size() < 2; }
    bool Finished() const { return Empty() || m_travelled >= m_cumulative.back() - 1e-6; }
    double Distance() const { return Empty() ? 0 : m_cumulative.back(); }
    double Remaining() const { return Empty() ? 0 : std::max(0.0, m_cumulative.back() - m_travelled); }
    float Speed() const { return m_speed; }
    const Position& Destination() const { return m_turns.back(); }
    const std::vector<Position>& Turns() const { return m_turns; }
    size_t Segment() const { return m_segment; } // geçerli parçanın ilk köşesi

    // Mesafeyi ilerletir ve şimdiki konumu döner
    Position Advance(double seconds);
    Position Current() const;
    Position Forward() const;    // geçerli parçanın yönü (y = 0)
    Position Predicted() const;  // istemci tahmini

private:
    std::vector<Position> m_turns;
    std::vector<double> m_cumulative;
    size_t m_segment = 0;
    double m_travelled = 0;
    float m_speed = 4.5f;
};
