#pragma once

#include "Data/GameData.h"
#include "Game/WorldState.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>
#include <vector>

// UTF-8 metinden dosya yolu (std::filesystem::u8path C++20'de kaldırıldı)
inline std::filesystem::path Utf8Path(const std::string& text)
{
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

// Harita bake'i (navigation.bin, "KONAV001") ve A* rota arama. Eski Native/Navigation'dan aktarıldı.
// Bake katmanlı 2.5D ızgaradır: her (x, z) hücresinde yürünebilir her kat için bir düğüm, düğümler arasında
// 8 komşulu yönlü kenarlar. Dosya bir kez tek okumayla belleğe alınır; NavMesh yüklendikten sonra değişmez,
// bu yüzden aynı haritadaki karakterler aynı örneği thread'ler arası paylaşır.
class NavMesh
{
public:
    struct Node
    {
        Position pos;
        uint32 first = 0; // edges içindeki ilk kenar
        uint32 count = 0;
    };

    struct Settings
    {
        float cell = 1, radius = 0.45f, height = 1.8f, step = 0.35f, slope = 45;
    };

    // Kenar/nokta süzgeci (kapalı alanlar, farm alanı). Sıfır uzunluklu parça noktayı sınar.
    using SegmentFilter = std::function<bool(const Position&, const Position&)>;

    struct Path
    {
        bool found = false;
        std::string failure; // NAV_NO_START_NODE | NAV_NO_END_NODE | NAV_NO_PATH | NAV_POLICY
        std::vector<Position> points;
        double distance = 0;
        size_t visited = 0;
    };

    // Hatalı dosyada std::runtime_error fırlatır.
    static std::shared_ptr<const NavMesh> Load(const std::string& path);
    static std::shared_ptr<const NavMesh> Parse(const std::vector<uint8_t>& bytes);

    // from: karakterin konumu (y bilinmiyorsa en yakın kat), to: hedef. snap: düğüme en fazla yatay uzaklık (m).
    Path FindPath(const Position& from, const Position& to, float snap = 3, const SegmentFilter& allowed = {}) const;
    // Verilen noktaya en yakın (eşitse en yüksek) yürünebilir yüzey; 0xFFFF yükseklikli ışınlanmada kullanılır.
    std::optional<Position> HighestSurface(float x, float z, float snap = 3) const;
    bool Contains(float x, float z) const { return x >= 0 && z >= 0 && x <= m_width && z <= m_depth; }

    float Width() const { return m_width; }
    float Depth() const { return m_depth; }
    size_t NodeCount() const { return m_nodes.size(); }
    size_t EdgeCount() const { return m_edges.size(); }
    const Settings& GetSettings() const { return m_settings; }

private:
    uint32 Nearest(const Position& p, float snap, const SegmentFilter& allowed) const;

    Settings m_settings;
    float m_width = 0, m_depth = 0;
    uint32 m_columns = 0, m_rows = 0;
    std::vector<Node> m_nodes;
    std::vector<uint32> m_edges, m_cellOffsets, m_cellNodes;
};

// Harita bake'lerinin paylaşılan önbelleği. Yükleme (disk + ayrıştırma) iş havuzunda yapılır;
// bir haritayı kullanan karakter kalmayınca bake bellekten düşer (weak_ptr).
class NavigationService
{
public:
    // Bake klasör anahtarı: bölge x 10; 40-44 ve 1000 bölgelerinde örnek eklenir (istemcinin kaynak anahtarı kuralı)
    static uint32 BakeKey(uint16 zone, int16 instance);

    // dir/<anahtar>/navigation.bin
    void SetBakeDirectory(std::string dir);
    const std::string& BakeDirectory() const { return m_dir; }

    // Bellekteyse hemen döner; yoksa nullptr (Load ile yüklenir).
    std::shared_ptr<const NavMesh> Find(uint32 key, const std::string& profile = {}) const;
    // Engelleyen çağrı (iş havuzunda çalıştırılmalı). Bake yoksa nullptr; bozuksa std::runtime_error.
    std::shared_ptr<const NavMesh> Load(uint32 key, const std::string& profile = {});

    // Profil harita klasöründeki gates.json (1298 warp gate listesi); yoksa boş liste
    std::shared_ptr<const std::vector<NpcPositionRow>> Gates(const std::string& profile);

    // Geçilmez alanlar (Web'de harita başına çizilir, Manager'a gönderilir; diske yazılmaz): [xMin, zMin, xMax, zMax]
    struct Block
    {
        float xMin = 0, zMin = 0, xMax = 0, zMax = 0;
    };
    // blocks: {"<bake anahtarı>": [[x1, z1, x2, z2], ...]} — tümü değiştirilir. Hatalı alan std::runtime_error.
    void SetBlocks(const nlohmann::json& blocks);
    std::shared_ptr<const std::vector<Block>> Blocks(uint32 key) const;
    // Rota parçası süzgeci: parça (pay ile genişletilmiş) bir alana giriyorsa reddedilir (eski rectangleBlockFilter)
    static NavMesh::SegmentFilter BlockFilter(std::shared_ptr<const std::vector<Block>> blocks, float clearance = 0.5f);

private:
    std::string PathFor(uint32 key, const std::string& profile) const;

    mutable std::mutex m_mutex;
    std::string m_dir;
    std::map<std::pair<std::string, uint32>, std::weak_ptr<const NavMesh>> m_cache;
    std::map<std::string, std::shared_ptr<const std::vector<NpcPositionRow>>> m_gates;
    std::map<uint32, std::shared_ptr<const std::vector<Block>>> m_blocks;
    std::mutex m_loadMutex; // aynı bake'in iki kez okunmaması için
};
