#include "Game/Navigation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <queue>
#include <stdexcept>

namespace
{
void Check(bool ok, const char* message)
{
    if (!ok)
        throw std::runtime_error(message);
}

double Distance(const Position& a, const Position& b)
{
    const double x = double(b.x) - a.x, y = double(b.y) - a.y, z = double(b.z) - a.z;
    return std::sqrt(x * x + y * y + z * z);
}

bool Finite(const Position& p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

constexpr float kUnknownY = 1e30f; // y bilinmiyor: en yakın kat seçilir

// A* çalışma alanı: thread başına bir kez ayrılır, her aramada sıfırlanmak yerine nesil damgasıyla geçersiz sayılır.
// Büyük haritalarda (250 bin düğüm) her rota için yeniden ayırma yapılmaz.
struct SearchScratch
{
    std::vector<double> cost;
    std::vector<uint32> parent;
    std::vector<uint32> stamp;
    uint32 generation = 0;

    void Begin(size_t nodes)
    {
        if (stamp.size() < nodes)
        {
            cost.resize(nodes);
            parent.resize(nodes);
            stamp.assign(nodes, 0);
            generation = 0;
        }
        if (++generation == 0) // taşma: damgalar sıfırlanır
        {
            std::fill(stamp.begin(), stamp.end(), 0);
            generation = 1;
        }
    }
    bool Seen(uint32 id) const { return stamp[id] == generation; }
    double Cost(uint32 id) const { return Seen(id) ? cost[id] : std::numeric_limits<double>::infinity(); }
    void Set(uint32 id, double value, uint32 from)
    {
        stamp[id] = generation;
        cost[id] = value;
        parent[id] = from;
    }
};

thread_local SearchScratch t_scratch;

template <typename T> T ReadValue(const std::vector<uint8_t>& bytes, size_t& at)
{
    Check(bytes.size() - at >= sizeof(T), "Navigasyon bake'i kesik");
    T value;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    at += sizeof(T);
    return value;
}

void ReadArray(const std::vector<uint8_t>& bytes, size_t& at, std::vector<uint32>& out, size_t count)
{
    Check((bytes.size() - at) / 4 >= count, "Navigasyon bake'i kesik");
    out.resize(count);
    std::memcpy(out.data(), bytes.data() + at, count * 4);
    at += count * 4;
}
} // namespace

std::shared_ptr<const NavMesh> NavMesh::Load(const std::string& path)
{
    std::ifstream in(Utf8Path(path), std::ios::binary | std::ios::ate);
    Check(bool(in), "Navigasyon bake'i açılamadı");
    const auto size = static_cast<uint64_t>(in.tellg());
    Check(size <= 512ull * 1024 * 1024, "Navigasyon bake'i çok büyük");
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    Check(bool(in), "Navigasyon bake'i okunamadı");
    return Parse(bytes);
}

std::shared_ptr<const NavMesh> NavMesh::Parse(const std::vector<uint8_t>& bytes)
{
    Check(bytes.size() >= 60 && std::memcmp(bytes.data(), "KONAV001", 8) == 0, "Desteklenmeyen navigasyon bake'i");
    auto mesh = std::make_shared<NavMesh>();
    NavMesh& n = *mesh;
    size_t at = 8;
    n.m_width = ReadValue<float>(bytes, at);
    n.m_depth = ReadValue<float>(bytes, at);
    n.m_settings.cell = ReadValue<float>(bytes, at);
    n.m_settings.radius = ReadValue<float>(bytes, at);
    n.m_settings.height = ReadValue<float>(bytes, at);
    n.m_settings.step = ReadValue<float>(bytes, at);
    n.m_settings.slope = ReadValue<float>(bytes, at);
    n.m_columns = ReadValue<uint32>(bytes, at);
    n.m_rows = ReadValue<uint32>(bytes, at);
    const uint32 count = ReadValue<uint32>(bytes, at), edges = ReadValue<uint32>(bytes, at);
    const uint32 offsets = ReadValue<uint32>(bytes, at), cells = ReadValue<uint32>(bytes, at);
    Check(std::isfinite(n.m_width) && n.m_width > 0 && n.m_width <= 4096 && std::isfinite(n.m_depth) && n.m_depth > 0
            && n.m_depth <= 4096 && std::isfinite(n.m_settings.cell) && n.m_settings.cell >= 0.25f && n.m_settings.cell <= 8
            && n.m_columns >= 2 && n.m_rows >= 2 && uint64_t(n.m_columns) * n.m_rows <= 20000000
            && offsets == uint64_t(n.m_columns) * n.m_rows + 1 && count <= 20000000 && cells == count && edges <= 250000000,
        "Geçersiz navigasyon boyutları");
    const uint64_t expected = 60 + uint64_t(count) * 20 + (uint64_t(edges) + offsets + cells) * 4;
    Check(bytes.size() == expected, "Navigasyon bake'i boyutu tutmuyor");

    n.m_nodes.resize(count);
    for (auto& node : n.m_nodes)
    {
        node.pos.x = ReadValue<float>(bytes, at);
        node.pos.y = ReadValue<float>(bytes, at);
        node.pos.z = ReadValue<float>(bytes, at);
        node.first = ReadValue<uint32>(bytes, at);
        node.count = ReadValue<uint32>(bytes, at);
        Check(Finite(node.pos) && n.Contains(node.pos.x, node.pos.z) && uint64_t(node.first) + node.count <= edges,
            "Geçersiz navigasyon düğümü");
    }
    ReadArray(bytes, at, n.m_edges, edges);
    ReadArray(bytes, at, n.m_cellOffsets, offsets);
    ReadArray(bytes, at, n.m_cellNodes, cells);
    for (uint32 v : n.m_edges)
        Check(v < count, "Geçersiz navigasyon kenarı");
    for (uint32 v : n.m_cellNodes)
        Check(v < count, "Geçersiz hücre düğümü");
    Check(n.m_cellOffsets.front() == 0 && n.m_cellOffsets.back() == cells
            && std::is_sorted(n.m_cellOffsets.begin(), n.m_cellOffsets.end()),
        "Geçersiz hücre sıraları");
    return mesh;
}

uint32 NavMesh::Nearest(const Position& p, float snap, const SegmentFilter& allowed) const
{
    uint32 best = UINT32_MAX;
    double metric = 1e100;
    const int cx = int(p.x / m_settings.cell), cz = int(p.z / m_settings.cell);
    const int r = int(std::ceil(snap / m_settings.cell)) + 1;
    for (int row = std::max(0, cz - r); row <= std::min(int(m_rows) - 1, cz + r); ++row)
        for (int column = std::max(0, cx - r); column <= std::min(int(m_columns) - 1, cx + r); ++column)
        {
            const size_t cell = size_t(row) * m_columns + column;
            for (uint32 q = m_cellOffsets[cell]; q < m_cellOffsets[cell + 1]; ++q)
            {
                const uint32 id = m_cellNodes[q];
                const Position& at = m_nodes[id].pos;
                const double d = std::hypot(double(at.x) - p.x, double(at.z) - p.z);
                if (d > snap + 1e-6)
                    continue;
                if (allowed && !allowed(at, at))
                    continue;
                const double m = d * d + (p.y < kUnknownY ? double(at.y - p.y) * (at.y - p.y) : 0);
                if (m < metric - 1e-9 || (std::abs(m - metric) < 1e-9 && best != UINT32_MAX && at.y < m_nodes[best].pos.y))
                {
                    metric = m;
                    best = id;
                }
            }
        }
    return best;
}

NavMesh::Path NavMesh::FindPath(const Position& from, const Position& to, float snap, const SegmentFilter& allowed) const
{
    Path path;
    if (!Finite(from) || !Finite(to) || !Contains(from.x, from.z) || !Contains(to.x, to.z) || !(snap >= 0 && snap <= 20))
    {
        path.failure = "NAV_OUT_OF_BOUNDS";
        return path;
    }
    if (allowed && (!allowed(to, to)))
    {
        path.failure = "NAV_POLICY";
        return path;
    }
    const uint32 start = Nearest(from, snap, allowed);
    if (start == UINT32_MAX)
    {
        path.failure = "NAV_NO_START_NODE";
        return path;
    }
    const uint32 goal = Nearest(to, snap, allowed);
    if (goal == UINT32_MAX)
    {
        path.failure = "NAV_NO_END_NODE";
        return path;
    }

    struct Entry
    {
        double f, g;
        uint32 id;
        bool operator<(const Entry& e) const { return f == e.f ? id > e.id : f > e.f; }
    };
    auto& scratch = t_scratch;
    scratch.Begin(m_nodes.size());
    std::priority_queue<Entry> open;
    const Position& goalPos = m_nodes[goal].pos;
    scratch.Set(start, 0, UINT32_MAX);
    open.push({Distance(m_nodes[start].pos, goalPos), 0, start});
    while (!open.empty())
    {
        const Entry e = open.top();
        open.pop();
        if (e.g != scratch.Cost(e.id))
            continue;
        ++path.visited;
        if (e.id == goal)
        {
            path.found = true;
            break;
        }
        const Node& n = m_nodes[e.id];
        for (uint32 j = n.first; j < n.first + n.count; ++j)
        {
            const uint32 next = m_edges[j];
            const Position& p = m_nodes[next].pos;
            if (allowed && (!allowed(p, p) || !allowed(n.pos, p)))
                continue;
            const double g = e.g + Distance(n.pos, p);
            if (g + 1e-10 < scratch.Cost(next))
            {
                scratch.Set(next, g, e.id);
                open.push({g + Distance(p, goalPos), g, next});
            }
        }
    }
    if (!path.found)
    {
        path.failure = "NAV_NO_PATH";
        return path;
    }

    for (uint32 id = goal; id != UINT32_MAX; id = scratch.parent[id])
        path.points.push_back(m_nodes[id].pos);
    std::reverse(path.points.begin(), path.points.end());
    // Karakter düğümün üzerinde değilse ilk nokta kendi konumudur (yakalama en fazla snap metre)
    Position origin = from;
    if (origin.y >= kUnknownY)
        origin.y = path.points.front().y;
    if (Distance(origin, path.points.front()) > 0.01)
        path.points.insert(path.points.begin(), origin);
    // İstenen hedef son düğüme hücre boyundan yakınsa tam noktaya gidilir (saldırı/NPC yaklaşması)
    Position end = to;
    if (end.y >= kUnknownY)
        end.y = path.points.back().y;
    const double tail = std::hypot(double(end.x) - path.points.back().x, double(end.z) - path.points.back().z);
    if (tail > 0.01 && tail <= m_settings.cell * 1.5 && (!allowed || allowed(path.points.back(), end)))
        path.points.push_back(end);
    for (size_t i = 1; i < path.points.size(); ++i)
        path.distance += Distance(path.points[i - 1], path.points[i]);
    return path;
}

std::optional<Position> NavMesh::HighestSurface(float x, float z, float snap) const
{
    if (!std::isfinite(x) || !std::isfinite(z) || !Contains(x, z))
        return std::nullopt;
    std::optional<Position> best;
    double nearest = 1e100;
    const int cx = int(x / m_settings.cell), cz = int(z / m_settings.cell);
    const int radius = int(std::ceil(snap / m_settings.cell)) + 1;
    for (int row = std::max(0, cz - radius); row <= std::min(int(m_rows) - 1, cz + radius); ++row)
        for (int column = std::max(0, cx - radius); column <= std::min(int(m_columns) - 1, cx + radius); ++column)
        {
            const size_t cell = size_t(row) * m_columns + column;
            for (uint32 i = m_cellOffsets[cell]; i < m_cellOffsets[cell + 1]; ++i)
            {
                const Position& p = m_nodes[m_cellNodes[i]].pos;
                const double d = std::hypot(double(p.x) - x, double(p.z) - z);
                if (d > snap + 1e-6)
                    continue;
                if (d < nearest - 1e-6 || (std::abs(d - nearest) <= 1e-6 && (!best || p.y > best->y)))
                {
                    nearest = d;
                    best = p;
                }
            }
        }
    return best;
}

// ------------------------------------------------------------------------------------------------

void NavigationService::SetBakeDirectory(std::string dir)
{
    std::lock_guard lock(m_mutex);
    m_dir = std::move(dir);
    m_cache.clear();
    m_gates.clear();
}

std::shared_ptr<const std::vector<NpcPositionRow>> NavigationService::Gates(const std::string& profile)
{
    std::string path;
    {
        std::lock_guard lock(m_mutex);
        if (auto it = m_gates.find(profile); it != m_gates.end())
            return it->second;
        if (m_dir.empty() || profile.empty())
            return nullptr;
        const auto p = (Utf8Path(m_dir) / Utf8Path(profile) / "gates.json").u8string();
        path.assign(p.begin(), p.end());
    }
    auto list = std::make_shared<std::vector<NpcPositionRow>>();
    try
    {
        std::ifstream in(Utf8Path(path));
        if (in)
        {
            const auto j = nlohmann::json::parse(in);
            if (j.is_array())
                for (const auto& item : j)
                {
                    NpcPositionRow row;
                    row.id = item.value("id", 0u);
                    row.name = item.value("name", std::string());
                    row.zone = item.value("zone", 0);
                    row.x = item.value("x", 0.f);
                    row.y = item.value("y", 0.f);
                    row.z = item.value("z", 0.f);
                    row.ssid = item.value("ssid", 0u);
                    row.type = item.value("type", 5);
                    row.tag = item.value("tag", std::string());
                    row.eventId = item.value("eventId", 0u);
                    row.objectId = item.value("objectId", 0u);
                    row.nation = item.value("nation", 0);
                    if (row.id && row.eventId)
                        list->push_back(std::move(row));
                }
        }
    }
    catch (const std::exception&)
    {
    }
    std::lock_guard lock(m_mutex);
    m_gates[profile] = list;
    return list;
}

uint32 NavigationService::BakeKey(uint16 zone, int16 instance)
{
    const uint32 key = uint32(zone) * 10;
    if ((zone >= 40 && zone <= 44) || zone == 1000)
        return key + uint32(int32(instance));
    return key;
}

std::string NavigationService::PathFor(uint32 key, const std::string& profile) const
{
    auto base = Utf8Path(m_dir);
    if (!profile.empty())
        base /= Utf8Path(profile);
    const auto p = (base / std::to_string(key) / "navigation.bin").u8string();
    return std::string(p.begin(), p.end());
}

std::shared_ptr<const NavMesh> NavigationService::Find(uint32 key, const std::string& profile) const
{
    std::lock_guard lock(m_mutex);
    const auto it = m_cache.find({profile, key});
    return it != m_cache.end() ? it->second.lock() : nullptr;
}

std::shared_ptr<const NavMesh> NavigationService::Load(uint32 key, const std::string& profile)
{
    std::lock_guard loading(m_loadMutex);
    if (auto cached = Find(key, profile))
        return cached;
    std::string path;
    {
        std::lock_guard lock(m_mutex);
        if (m_dir.empty())
            return nullptr;
        path = PathFor(key, profile);
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(Utf8Path(path), ec))
        return nullptr;
    auto mesh = NavMesh::Load(path);
    std::lock_guard lock(m_mutex);
    std::erase_if(m_cache, [](const auto& entry) { return entry.second.expired(); });
    m_cache[{profile, key}] = mesh;
    return mesh;
}

void NavigationService::SetBlocks(const nlohmann::json& blocks)
{
    if (!blocks.is_object())
        throw std::runtime_error("Geçilmez alanlar nesne olmalı");
    std::map<uint32, std::shared_ptr<const std::vector<Block>>> next;
    for (auto it = blocks.begin(); it != blocks.end(); ++it)
    {
        const uint32 key = uint32(std::stoul(it.key()));
        if (!it->is_array() || it->size() > 128)
            throw std::runtime_error("Haritada en fazla 128 geçilmez alan olabilir");
        auto list = std::make_shared<std::vector<Block>>();
        for (const auto& r : *it)
        {
            if (!r.is_array() || r.size() != 4)
                throw std::runtime_error("Geçilmez alan [x1, z1, x2, z2] olmalı");
            const float x1 = r[0].get<float>(), z1 = r[1].get<float>(), x2 = r[2].get<float>(), z2 = r[3].get<float>();
            Block b{std::min(x1, x2), std::min(z1, z2), std::max(x1, x2), std::max(z1, z2)};
            if (!std::isfinite(b.xMin) || !std::isfinite(b.zMin) || !std::isfinite(b.xMax) || !std::isfinite(b.zMax) || b.xMax - b.xMin < 0.5f || b.zMax - b.zMin < 0.5f)
                throw std::runtime_error("Geçilmez alan geçersiz");
            list->push_back(b);
        }
        if (!list->empty())
            next[key] = std::move(list);
    }
    std::lock_guard lock(m_mutex);
    m_blocks = std::move(next);
}

std::shared_ptr<const std::vector<NavigationService::Block>> NavigationService::Blocks(uint32 key) const
{
    std::lock_guard lock(m_mutex);
    const auto it = m_blocks.find(key);
    return it != m_blocks.end() ? it->second : nullptr;
}

NavMesh::SegmentFilter NavigationService::BlockFilter(std::shared_ptr<const std::vector<Block>> blocks, float clearance)
{
    if (!blocks || blocks->empty())
        return {};
    return [blocks = std::move(blocks), clearance](const Position& a, const Position& b) {
        // Parça, pay kadar büyütülmüş dikdörtgenle kesişiyor mu (Liang-Barsky kırpma)
        for (const auto& area : *blocks)
        {
            double first = 0, last = 1;
            auto clip = [&](double origin, double delta, double low, double high) {
                if (delta == 0)
                    return origin >= low && origin <= high;
                double enter = (low - origin) / delta, leave = (high - origin) / delta;
                if (enter > leave)
                    std::swap(enter, leave);
                first = std::max(first, enter);
                last = std::min(last, leave);
                return first <= last;
            };
            if (clip(a.x, double(b.x) - a.x, double(area.xMin) - clearance, double(area.xMax) + clearance)
                && clip(a.z, double(b.z) - a.z, double(area.zMin) - clearance, double(area.zMax) + clearance))
                return false;
        }
        return true;
    };
}
