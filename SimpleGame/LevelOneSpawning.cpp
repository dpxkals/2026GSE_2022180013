#include "stdafx.h"
#include "LevelOne.h"
#include "GameplayBehaviors.h"
#include <algorithm>
#include <cmath>
#include <queue>

std::wstring LevelOne::BeaconObjective() const
{
    if (beaconStage_ == 0)
    {
        return L"1장 · 등불 점화(E)  " + std::to_wstring(chapterBeacons_.size()) +
               L" / " + std::to_wstring(ChapterBeaconGoal);
    }
    if (beaconStage_ == 4)
    {
        return L"1장 완료 · 자유 탐험";
    }
    int remaining = waveUnspawned_;
    for (const auto& enemy : enemies_)
    {
        if (enemy.beaconWave && enemy.health > 0)
        {
            ++remaining;
        }
    }
    return L"웨이브 " + std::to_wstring(beaconStage_) + L"/3 · 남은 적 " +
           std::to_wstring(remaining) + (InCamp(player_.position) ? L" · 마을 밖으로" : L"");
}

void LevelOne::UpdateBeaconWave(double dt, const World& world)
{
    if (beaconStage_ == 4)
    {
        return;
    }
    if (beaconStage_ == 0)
    {
        for (const auto& beacon : world.KnownLitBeacons())
        {
            if (chapterBeacons_.insert(beacon).second)
            {
                urgentSave_ = true;
            }
            if (chapterBeacons_.size() == ChapterBeaconGoal)
            {
                break;
            }
        }
        if (chapterBeacons_.size() < ChapterBeaconGoal)
        {
            return;
        }
    }
    waveSpawnTimer_ -= dt;
    if (waveSpawnTimer_ > 0)
    {
        return;
    }
    waveSpawnTimer_ = 0.6;
    int arrivals = 0;
    const bool inCamp = InCamp(player_.position);
    for (auto& enemy : enemies_)
    {
        if (!enemy.beaconWave || enemy.health <= 0 || inCamp)
        {
            continue;
        }
        Cell cell{WorldInt(std::floor(enemy.position.x)), WorldInt(std::floor(enemy.position.y))};
        if (routes_.find(cell) != routes_.end() &&
            Gameplay::Distance(enemy.position, player_.position) <= 20)
        {
            continue;
        }
        WorldPoint position;
        if (!FindSpawnPosition(world, position))
        {
            break;
        }
        enemy.position = enemy.attackPoint = position;
        enemy.windup = 0;
        enemy.attackTimer = 1;
        if (++arrivals == 4)
        {
            break;
        }
    }
    if (waveUnspawned_ == 0)
    {
        if (std::any_of(enemies_.begin(), enemies_.end(),
                        [](const Enemy& enemy) { return enemy.beaconWave; }))
        {
            return;
        }
        ++beaconStage_;
        urgentSave_ = true;
        if (beaconStage_ == 4)
        {
            Announce(L"마지막 웨이브를 막았습니다. 1장 완료!");
            return;
        }
        waveUnspawned_ = BeaconWaveSize(beaconStage_);
        waveSpawnTimer_ = 1;
        Announce(L"등불 방어전 · " + std::to_wstring(beaconStage_) + L"단계가 시작됩니다.");
        return;
    }
    if (!inCamp)
    {
        for (int i = arrivals; i < 4 && waveUnspawned_ > 0; ++i)
        {
            if (!Spawn(waveUnspawned_ % 3 == 0 ? EnemyKind::Hound : EnemyKind::Husk, world))
            {
                break;
            }
            enemies_.back().beaconWave = true;
            --waveUnspawned_;
        }
    }
}

void LevelOne::RebuildRoutes(const World& world, const NpcSystem& npcs)
{
    Cell origin{WorldInt(std::floor(player_.position.x)), WorldInt(std::floor(player_.position.y))};
    const auto& residents = npcs.Residents();
    if (!routes_.empty() && routeOrigin_ == origin &&
        routeStreamRevision_ == world.StreamRevision() &&
        routeResidents_.size() == residents.size() &&
        std::equal(residents.begin(), residents.end(), routeResidents_.begin(),
                   [](const Npc& npc, const std::pair<double, double>& position)
                   {
                       return npc.x == position.first && npc.y == position.second;
                   }))
    {
        return;
    }
    routes_.clear();
    if (!world.Find(origin.first, origin.second))
    {
        return;
    }

    std::queue<Cell> frontier;
    routeOrigin_ = origin;
    routeStreamRevision_ = world.StreamRevision();
    routeResidents_.clear();
    for (const auto& npc : residents)
    {
        routeResidents_.emplace_back(npc.x, npc.y);
    }
    constexpr int radius = 18;
    constexpr int diameter = radius * 2 + 1;
    std::array<bool, diameter * diameter> visited{};
    visited[radius * diameter + radius] = true;
    routes_.emplace(origin, RouteCell{origin, 0});
    frontier.push(origin);
    while (!frontier.empty())
    {
        Cell cell = frontier.front();
        frontier.pop();
        int steps = routes_.at(cell).steps;
        for (auto offset : {Cell{-1, 0}, {1, 0}, {0, -1}, {0, 1}})
        {
            Cell next{cell.first + offset.first, cell.second + offset.second};
            auto x = next.first - origin.first + radius;
            auto y = next.second - origin.second + radius;
            if (x < 0 || x >= diameter || y < 0 || y >= diameter)
            {
                continue;
            }
            auto& seen = visited[size_t(y * diameter + x)];
            if (seen)
            {
                continue;
            }
            seen = true;
            if (npcs.CanWalk(next.first + 0.5, next.second + 0.5, world))
            {
                routes_.emplace(next, RouteCell{cell, steps + 1});
                frontier.push(next);
            }
        }
    }
}

bool LevelOne::FindSpawnPosition(const World& world, WorldPoint& position)
{
    std::vector<WorldPoint> candidates;
    for (const auto& route : routes_)
    {
        WorldPoint point{route.first.first + 0.5, route.first.second + 0.5};
        double distance = Gameplay::Distance(point, player_.position);
        if (distance < 6.5 || distance > 9.0 || InCamp(point) || route.second.steps > 24)
        {
            continue;
        }
        bool occupied = false;
        for (const auto& enemy : enemies_)
        {
            if (Gameplay::Distance(enemy.position, point) < 1.2)
            {
                occupied = true;
                break;
            }
        }
        if (!occupied && world.CanWalk(point.x, point.y))
        {
            candidates.push_back(point);
        }
    }
    if (candidates.empty())
    {
        return false;
    }

    position = candidates[random_() % candidates.size()];
    return true;
}

bool LevelOne::Spawn(EnemyKind kind, const World& world)
{
    Enemy enemy;
    if (!FindSpawnPosition(world, enemy.position))
    {
        return false;
    }
    enemy.id = nextId_++;
    enemy.kind = kind;
    enemy.maxHealth =
        kind == EnemyKind::Boss ? VillageBossHealth : (kind == EnemyKind::Hound ? 24.0 : 34.0);
    enemy.health = enemy.maxHealth;
    enemy.attackTimer = kind == EnemyKind::Boss ? 3.0 : 1.0;
    enemy.attackPoint = enemy.position;
    enemies_.push_back(enemy);
    return true;
}
