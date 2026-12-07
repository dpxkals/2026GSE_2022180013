#include "stdafx.h"
#include "World.h"
#include "VillageLayout.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <random>
#include <iostream>

namespace
{
    constexpr std::size_t LocalTileIndex(WorldInt x, WorldInt y)
    {
        // For a power-of-two chunk, the low bits are the local coordinate even below zero.
        static_assert(ChunkSize > 0 && (ChunkSize & (ChunkSize - 1)) == 0);
        constexpr std::uint64_t mask = ChunkSize - 1;
        const auto column = static_cast<std::uint64_t>(x) & mask;
        const auto row = static_cast<std::uint64_t>(y) & mask;
        return static_cast<std::size_t>(row * ChunkSize + column);
    }

    static_assert(LocalTileIndex(65, -16) == 1);
    static_assert(LocalTileIndex(65, -17) == 241);
    static_assert(LocalTileIndex(-1, -1) == ChunkSize * ChunkSize - 1);

    std::uint64_t Mix(std::uint64_t v)
    {
        v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ULL;
        v = (v ^ (v >> 27)) * 0x94d049bb133111ebULL;
        return v ^ (v >> 31);
    }

}

double World::Noise(double x, double y) const
{
    auto ix = static_cast<WorldInt>(std::floor(x));
    auto iy = static_cast<WorldInt>(std::floor(y));
    double fx = x - ix, fy = y - iy;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    auto sample = [this](WorldInt a, WorldInt b)
    {
        return (Hash(a, b) & 65535) / 65535.0;
    };
    double a = sample(ix, iy) * (1 - fx) + sample(ix + 1, iy) * fx;
    double b = sample(ix, iy + 1) * (1 - fx) + sample(ix + 1, iy + 1) * fx;
    return a * (1 - fy) + b * fy;
}

WorldInt World::ChunkOf(WorldInt tile)
{
    // C++ division truncates toward zero; a negative partial chunk needs floor.
    WorldInt q = tile / ChunkSize;
    return tile % ChunkSize < 0 ? q - 1 : q;
}

std::uint64_t World::Hash(WorldInt x, WorldInt y) const
{
    return Mix(static_cast<std::uint64_t>(x) ^ Mix(static_cast<std::uint64_t>(y) + seed_));
}

std::uint64_t World::Seed() const
{
    return seed_;
}

World::World(const std::filesystem::path& directory)
    : directory_(directory)
{
    try
    {
        std::filesystem::create_directories(directory_);
        auto manifest = directory_ / L"world.meta";
        if (std::filesystem::exists(manifest))
        {
            std::ifstream in(manifest);
            std::string magic;
            int version = 0;
            if (!(in >> magic >> version >> seed_) || magic != "GSE_FARM_WORLD" || version != 1)
            {
                throw std::runtime_error("Invalid world manifest; original preserved");
            }
        }
        else
        {
            // Never invent another seed for a world whose manifest has been lost.
            for (const auto& entry : std::filesystem::directory_iterator(directory_))
            {
                if (entry.path().extension() == L".chunk" ||
                    entry.path().filename() == L"level_one.dat")
                {
                    throw std::runtime_error("Existing world is missing its seed manifest");
                }
            }

            std::random_device entropy;
            seed_ = (static_cast<std::uint64_t>(entropy()) << 32) ^ entropy();
            auto temporary = manifest;
            temporary += L".tmp";
            std::ofstream out(temporary, std::ios::trunc);
            out << "GSE_FARM_WORLD 1 " << seed_ << '\n';
            out.close();
            if (!out || !MoveFileExW(temporary.c_str(), manifest.c_str(), MOVEFILE_WRITE_THROUGH))
            {
                throw std::runtime_error("Cannot save world seed");
            }
        }
    }
    catch (const std::exception& e)
    {
        error_ = std::string("SAVE DIRECTORY: ") + e.what();
    }
}

std::filesystem::path World::Path(ChunkKey key) const
{
    return directory_ / (std::to_string(key.first) + "_" + std::to_string(key.second) + ".chunk");
}

Chunk World::Generate(ChunkKey key) const
{
    Chunk chunk;

    auto roadAt = [](WorldInt x, WorldInt y)
    {
        if (VillageRoad(x + 0.5, y + 0.5))
        {
            return true;
        }
        double ax = std::abs(double(x)), ay = std::abs(double(y));
        double sx = (std::max)(0.0, ax - 120.0), sy = (std::max)(0.0, ay - 120.0);
        return (ax >= 118 &&
                std::abs(y - 5 * std::sin(sx * .025) * std::clamp(sx / 48.0, 0.0, 1.0)) < 1.5) ||
               (ay >= 118 &&
                std::abs(x - 5 * std::sin(sy * .025) * std::clamp(sy / 48.0, 0.0, 1.0)) < 1.5);
    };
    auto protectedGround = [&](WorldInt x, WorldInt y)
    {
        for (int town = 0; town < VillageCount; ++town)
        {
            if (VillageContains(town, x + 0.5, y + 0.5, -3))
            {
                return true;
            }
        }
        return std::hypot(double(x), double(y)) < 5.3 || roadAt(x, y);
    };
    auto buildingFits = [&](WorldInt x, WorldInt y)
    {
        for (int dy = -1; dy <= 1; ++dy)
        {
            for (int dx = -1; dx <= 1; ++dx)
            {
                if (protectedGround(x + dx, y + dy))
                {
                    return false;
                }
            }
        }
        return true;
    };
    // Ecology patches are world-space, independent of the 16x16 streaming grid.
    // Solid, convex obstacle islands have a walkable grass margin. No visible
    // boundary road or per-chunk cross is needed to keep the outdoors connected.
    constexpr WorldInt patchSize = 11;
    auto patchOf = [patchSize](WorldInt value)
    {
        WorldInt q = value / patchSize;
        return value % patchSize < 0 ? q - 1 : q;
    };
    for (int y = 0; y < ChunkSize; ++y)
    {
        for (int x = 0; x < ChunkSize; ++x)
        {
            WorldInt wx = key.first * ChunkSize + x;
            WorldInt wy = key.second * ChunkSize + y;
            Tile& tile = chunk.tiles[y * ChunkSize + x];
            auto hash = Hash(wx, wy);
            tile.variation = int(hash % 7);
            double moisture = Noise(wx / 23.0, wy / 23.0);
            tile.ground = moisture > 0.77 ? Ground::Stone : Ground::Grass;

            // Winding trails are sampled in global coordinates, so their width,
            // bends and forks continue through every chunk boundary unchanged.
            bool trail = roadAt(wx, wy);
            bool camp = false;
            for (int town = 0; town < VillageCount; ++town)
            {
                camp = camp || VillageContains(town, wx + 0.5, wy + 0.5, -3);
            }

            WorldInt px = patchOf(wx), py = patchOf(wy);
            auto patchHash = Hash(px + 7123, py - 8191);
            int centerX = 3 + int(patchHash % 5);
            int centerY = 3 + int((patchHash >> 8) % 5);
            int radiusX = 2 + int((patchHash >> 16) % 3);
            int radiusY = 2 + int((patchHash >> 24) % 3);
            radiusX = (std::min)(radiusX, (std::min)(centerX - 1, 9 - centerX));
            radiusY = (std::min)(radiusY, (std::min)(centerY - 1, 9 - centerY));
            int lx = int(wx - px * patchSize), ly = int(wy - py * patchSize);
            double dx = double(lx - centerX) / (radiusX + 0.25);
            double dy = double(ly - centerY) / (radiusY + 0.25);
            bool island = dx * dx + dy * dy <= 1.0;
            int kind = int((patchHash >> 32) % 12);
            if (island && !trail && !camp)
            {
                if (kind == 0)
                {
                    tile.ground = Ground::Water;
                }
                else if (kind < 8)
                {
                    // Filled clusters cannot enclose a walkable pocket.
                    tile.prop = hash % 19 == 0 ? Prop::Rock : Prop::Tree;
                }
                else if (kind == 8 && lx == centerX && ly == centerY)
                {
                    tile.prop = Prop::Ruin;
                }
                else if (kind == 9 && lx == centerX && ly == centerY)
                {
                    tile.prop = Prop::Beacon;
                }
                else if (kind >= 10)
                {
                    // A single-tile solid landmark surrounded by an open yard.
                    // No enclosing fences and no obstacles on trails or in the camp.
                    tile.ground = Ground::Stone;
                    if (lx == centerX && ly == centerY && buildingFits(wx, wy))
                    {
                        tile.prop =
                            static_cast<Prop>(int(Prop::Cottage) + int((patchHash >> 40) % 5));
                    }
                }
            }
            if (trail || camp)
            {
                tile.ground = Ground::Dirt;
                tile.prop = Prop::None;
            }

            for (int town = 0; town < VillageCount; ++town)
            {
                const auto& village = Villages()[town];
                WorldInt localX = wx - WorldInt(village.center.x - 0.5);
                WorldInt localY = wy - WorldInt(village.center.y - 0.5);
                if (!VillageContains(town, wx + 0.5, wy + 0.5, -2))
                {
                    continue;
                }
                tile.prop = Prop::None;
                // Fortifications use flagstones; open villages have continuous packed earth.
                tile.ground = VillageFortified(town) ? Ground::Stone : Ground::Dirt;
                const auto& landmarks = VillageBuildings(town, seed_);
                for (const auto& landmark : landmarks)
                {
                    if (localX == landmark.x && localY == landmark.y)
                    {
                        tile.prop = landmark.prop;
                        int style = town;
                        if (landmark.prop == Prop::Cottage)
                        {
                            // Mix every house family while favoring the settlement's local style.
                            constexpr int localStyles[] = {2, 2, 1, 0, 3, 0, 0};
                            style = landmark.appearance >= 0 ? landmark.appearance
                                    : landmark.home % 3 == 0 ? localStyles[town]
                                                             : (landmark.home + town) % 4;
                        }
                        int roof = int((hash >> 16) % 7);
                        tile.variation = style + landmark.orientation * BuildingAppearanceCount +
                                         roof * BuildingRoofStride;
                    }
                }
                Prop wall = VillageWall(town, int(localX), int(localY));
                if (wall != Prop::None)
                {
                    tile.prop = wall;
                    tile.variation = town;
                }
            }
            if (wx == 2 && wy == 1)
            {
                tile.prop = Prop::Beacon;
            }
        }
    }
    return chunk;
}

bool World::Save(ChunkKey key, const Chunk& chunk)
{
    try
    {
        const auto destination = Path(key);
        auto temporary = destination;
        temporary += L".tmp";
        std::ofstream out(temporary, std::ios::trunc);
        out << "GSE_CHUNK " << chunk.generationVersion << ' ' << seed_ << ' ' << key.first << ' '
            << key.second << '\n';
        for (const Tile& tile : chunk.tiles)
        {
            out << int(tile.ground) << ' ' << int(tile.prop) << ' ' << tile.variation << ' '
                << tile.lit << '\n';
        }
        out.flush();
        if (!out)
        {
            throw std::runtime_error("Cannot write chunk");
        }
        out.close();
        if (!out)
        {
            throw std::runtime_error("Cannot close chunk");
        }
        // The previous file remains valid until a complete replacement is ready.
        if (!MoveFileExW(temporary.c_str(),
                         destination.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            throw std::runtime_error("Cannot commit chunk file");
        }
        return true;
    }
    catch (const std::exception& e)
    {
        error_ = "SAVE ERROR " + std::to_string(key.first) + ":" + std::to_string(key.second) +
                 " " + e.what();
        return false;
    }
}

bool World::Read(ChunkKey key, Chunk& chunk)
{
    try
    {
        if (!std::filesystem::exists(Path(key)))
        {
            chunk = Generate(key);
            if (!Save(key, chunk))
            {
                return false;
            }
            ++generated_;
            return true;
        }
        std::ifstream in(Path(key));
        std::string magic;
        int version = 0;
        std::uint64_t seed = 0;
        WorldInt x = 0, y = 0;
        if (!(in >> magic >> version >> seed >> x >> y) || magic != "GSE_CHUNK" ||
            (version < 2 || version > ChunkGenerationVersion) || seed != seed_ || x != key.first ||
            y != key.second)
        {
            throw std::runtime_error("Invalid chunk header; original file preserved");
        }
        chunk.generationVersion = version;
        int maxVariation = version >= 15   ? BuildingRoofStride * 7 - 1
                           : version >= 14 ? 195
                           : version >= 11 ? 27
                                           : 6;
        for (Tile& tile : chunk.tiles)
        {
            int ground, prop, variation, lit;
            if (!(in >> ground >> prop >> variation >> lit) || ground < 0 || ground > 3 ||
                prop < 0 ||
                prop > (version >= 7   ? int(Prop::WallTower)
                        : version >= 4 ? int(Prop::Graves)
                                       : int(Prop::Beacon)) ||
                variation < 0 || variation > maxVariation || lit < 0 || lit > 1)
            {
                throw std::runtime_error("Invalid chunk data; original file preserved");
            }
            tile = {static_cast<Ground>(ground), static_cast<Prop>(prop), variation, lit != 0};
        }
        in.close();
        if (version < ChunkGenerationVersion)
        {
            // Keep old chunks recoverable; seed and gameplay saves are not reset.
            auto backupDirectory = directory_ / L"Backups" / L"before_settlements_v15";
            std::filesystem::create_directories(backupDirectory);
            std::filesystem::copy_file(Path(key),
                                       backupDirectory / Path(key).filename(),
                                       std::filesystem::copy_options::skip_existing);
            Chunk updated = Generate(key);
            auto beaconFits = [&](int index)
            {
                const auto& tile = updated.tiles[index];
                if (tile.prop == Prop::Beacon)
                {
                    return true;
                }
                if (tile.prop != Prop::None || tile.ground == Ground::Water)
                {
                    return false;
                }
                WorldPoint point{key.first * ChunkSize + double(index % ChunkSize) + .5,
                                 key.second * ChunkSize + double(index / ChunkSize) + .5};
                if (VillageRoad(point.x, point.y))
                {
                    return false;
                }
                for (int town = 0; town < VillageCount; ++town)
                {
                    if (!VillageContains(town, point.x, point.y, -4))
                    {
                        continue;
                    }
                    auto center = Villages()[town].center;
                    for (const auto& building : VillageBuildings(town, seed_))
                    {
                        if (std::abs(point.x - center.x - building.x) < 2.5 &&
                            std::abs(point.y - center.y - building.y) < 2.5)
                        {
                            return false;
                        }
                    }
                }
                return true;
            };
            for (size_t i = 0; i < chunk.tiles.size(); ++i)
            {
                if (chunk.tiles[i].prop == Prop::Beacon && !beaconFits(int(i)))
                {
                    // Keep the persistent beacon without punching a hole in a new wall.
                    int bx = int(i % ChunkSize), by = int(i / ChunkSize);
                    bool moved = false;
                    for (int radius = 1; radius <= ChunkSize && !moved; ++radius)
                    {
                        for (int ty = 0; ty < ChunkSize && !moved; ++ty)
                        {
                            for (int tx = 0; tx < ChunkSize; ++tx)
                            {
                                if (std::abs(tx - bx) + std::abs(ty - by) != radius)
                                {
                                    continue;
                                }
                                auto& target = updated.tiles[ty * ChunkSize + tx];
                                if (target.prop == Prop::None && beaconFits(ty * ChunkSize + tx))
                                {
                                    auto ground = target.ground;
                                    target = chunk.tiles[i];
                                    target.ground = ground;
                                    moved = true;
                                    break;
                                }
                            }
                        }
                    }
                    if (!moved)
                    {
                        throw std::runtime_error(
                            "Cannot relocate preserved beacon around village wall");
                    }
                }
                else if (chunk.tiles[i].prop == Prop::Beacon)
                {
                    // Beacon coordinates and their lit state are persistent discoveries.
                    auto ground = updated.tiles[i].ground;
                    updated.tiles[i] = chunk.tiles[i];
                    updated.tiles[i].ground = ground;
                }
            }
            if (!Save(key, updated))
            {
                return false;
            }
            auto trees = [](const Chunk& value)
            {
                return std::count_if(value.tiles.begin(),
                                     value.tiles.end(),
                                     [](const Tile& tile)
                                     {
                                         return tile.prop == Prop::Tree;
                                     });
            };
            std::ofstream audit(backupDirectory / L"migration.log", std::ios::app);
            audit << key.first << ':' << key.second << " version=" << version << "->"
                  << ChunkGenerationVersion << " trees=" << trees(chunk) << "->" << trees(updated)
                  << '\n';
            audit.close();
            if (!audit)
            {
                std::cerr << "[WorldMigration] Could not append migration.log\n";
            }
            chunk = std::move(updated);
            std::cout << "[WorldMigration] " << key.first << ":" << key.second << " v" << version
                      << " -> v" << ChunkGenerationVersion << "; original backed up\n";
        }
        ++loaded_;
        return true;
    }
    catch (const std::exception& e)
    {
        error_ = std::string("LOAD ERROR: ") + e.what();
        return false;
    }
}

void World::Stream(double x, double y, int radius)
{
    if (!error_.empty())
    {
        return;
    }
    ChunkKey center{ChunkOf(static_cast<WorldInt>(std::floor(x))),
                    ChunkOf(static_cast<WorldInt>(std::floor(y)))};
    std::vector<ChunkKey> missing;
    for (int dy = -radius; dy <= radius; ++dy)
    {
        for (int dx = -radius; dx <= radius; ++dx)
        {
            ChunkKey key{center.first + dx, center.second + dy};
            if (chunks_.find(key) == chunks_.end())
            {
                missing.push_back(key);
            }
        }
    }
    std::sort(missing.begin(),
              missing.end(),
              [center](ChunkKey a, ChunkKey b)
              {
                  auto distance = [center](ChunkKey key)
                  {
                      auto dx = key.first - center.first, dy = key.second - center.second;
                      return dx * dx + dy * dy;
                  };
                  auto da = distance(a), db = distance(b);
                  return da == db ? a < b : da < db;
              });
    // Bounded synchronous I/O for the first prototype. Worker streaming is a later step.
    int budget = (std::min)(int(missing.size()), 3);
    for (int i = 0; i < budget; ++i)
    {
        Chunk chunk;
        if (!Read(missing[i], chunk))
        {
            return;
        }
        for (int j = 0; j < int(chunk.tiles.size()) && knownLitBeacons_.size() < ChapterBeaconGoal; ++j)
        {
            if (chunk.tiles[j].prop == Prop::Beacon && chunk.tiles[j].lit)
            {
                knownLitBeacons_.emplace(missing[i].first * ChunkSize + j % ChunkSize,
                                         missing[i].second * ChunkSize + j / ChunkSize);
            }
        }
        chunks_.emplace(missing[i], std::move(chunk));
        ++streamRevision_;
    }
    pending_ = int(missing.size()) - budget;
    for (auto it = chunks_.begin(); it != chunks_.end();)
    {
        if (std::abs(it->first.first - center.first) > radius + 1 ||
            std::abs(it->first.second - center.second) > radius + 1)
        {
            it = chunks_.erase(it);
            ++streamRevision_;
        }
        else
        {
            ++it;
        }
    }
}

const Tile* World::Find(WorldInt x, WorldInt y) const
{
    ChunkKey key{ChunkOf(x), ChunkOf(y)};
    auto it = chunks_.find(key);
    if (it == chunks_.end())
    {
        return nullptr;
    }
    return &it->second.tiles[LocalTileIndex(x, y)];
}

double World::PropHalfExtent(Prop prop)
{
    return prop == Prop::Cottage || prop == Prop::Chapel || prop == Prop::Watchtower ? 1.15 : 0.5;
}

bool World::CanWalk(double x, double y) const
{
    // Circle against blocked tile AABBs, including unavailable chunks.
    constexpr double radius = 0.19;
    WorldInt bx = static_cast<WorldInt>(std::floor(x));
    WorldInt by = static_cast<WorldInt>(std::floor(y));
    // The largest half extent is 1.15 tiles. With the player radius, 1.34 is
    // still less than the minimum 1.5 distance to centers two cells away.
    for (WorldInt ty = by - 1; ty <= by + 1; ++ty)
    {
        for (WorldInt tx = bx - 1; tx <= bx + 1; ++tx)
        {
            const Tile* tile = Find(tx, ty);
            if (tile && tile->ground != Ground::Water && tile->prop == Prop::None)
            {
                continue;
            }
            double extent = tile ? PropHalfExtent(tile->prop) : 0.5;
            double nx = std::clamp(x, tx + 0.5 - extent, tx + 0.5 + extent);
            double ny = std::clamp(y, ty + 0.5 - extent, ty + 0.5 + extent);
            double dx = x - nx, dy = y - ny;
            if (dx * dx + dy * dy < radius * radius)
            {
                return false;
            }
        }
    }
    return true;
}

bool World::ClearLine(double fromX, double fromY, double toX, double toY) const
{
    double dx = toX - fromX;
    double dy = toY - fromY;
    int steps = (std::max)(1, int(std::ceil(std::hypot(dx, dy) / 0.12)));
    for (int step = 0; step <= steps; ++step)
    {
        double t = double(step) / steps;
        if (!CanWalk(fromX + dx * t, fromY + dy * t))
        {
            return false;
        }
    }
    return true;
}

World::LightResult World::LightNearest(double x, double y)
{
    if (!error_.empty())
    {
        return LightResult::SaveError;
    }
    double nearest = 2.4 * 2.4;
    Tile* selected = nullptr;
    ChunkKey selectedChunk{};
    ChunkKey position{};
    bool alreadyLit = false;
    for (WorldInt ty = WorldInt(std::floor(y)) - 3; ty <= WorldInt(std::floor(y)) + 3; ++ty)
    {
        for (WorldInt tx = WorldInt(std::floor(x)) - 3; tx <= WorldInt(std::floor(x)) + 3; ++tx)
        {
            ChunkKey key{ChunkOf(tx), ChunkOf(ty)};
            auto it = chunks_.find(key);
            if (it == chunks_.end())
            {
                continue;
            }
            auto& tile = it->second.tiles[LocalTileIndex(tx, ty)];
            double dx = tx + 0.5 - x, dy = ty + 0.5 - y, distance = dx * dx + dy * dy;
            if (tile.prop == Prop::Beacon && distance < nearest)
            {
                if (tile.lit)
                {
                    alreadyLit = true;
                    continue;
                }
                nearest = distance;
                position = {tx, ty};
                selected = &tile;
                selectedChunk = key;
            }
        }
    }
    if (!selected)
    {
        return alreadyLit ? LightResult::AlreadyLit : LightResult::OutOfRange;
    }
    selected->lit = true;
    if (!Save(selectedChunk, chunks_.at(selectedChunk)))
    {
        selected->lit = false;
        return LightResult::SaveError;
    }
    if (knownLitBeacons_.size() < ChapterBeaconGoal)
    {
        knownLitBeacons_.insert(position);
    }
    return LightResult::Lit;
}
