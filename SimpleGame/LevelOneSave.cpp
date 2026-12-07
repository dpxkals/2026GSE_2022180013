#include "stdafx.h"
#include "LevelOne.h"
#include "WorldSimulation.h"
#include "VillageLayout.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <set>
#include <stdexcept>

namespace
{
    void WriteLife(std::ostream& out, const LifeRecord& life)
    {
        out << life.seconds << ' ' << life.distance << ' ' << life.damageTaken << ' ' << life.shots
            << ' ' << life.kills << ' ' << life.souls << ' ' << life.heals << ' '
            << life.conversations << '\n';
    }

    void ReadLife(std::istream& in, LifeRecord& life)
    {
        if (!(in >> life.seconds >> life.distance >> life.damageTaken >> life.shots >> life.kills >>
              life.souls >> life.heals >> life.conversations))
        {
            throw std::runtime_error("Invalid life record");
        }
        for (double value : {life.seconds, life.distance, life.damageTaken})
        {
            if (!std::isfinite(value) || value < 0.0 || value > 1.0e12)
            {
                throw std::runtime_error("Invalid life measurements");
            }
        }
        for (int count : {life.shots, life.kills, life.souls, life.heals, life.conversations})
        {
            if (count < 0 || count > 1000000000)
            {
                throw std::runtime_error("Invalid life counters");
            }
        }
    }

    bool ValidPoint(WorldPoint point)
    {
        return std::isfinite(point.x) && std::isfinite(point.y) && std::abs(point.x) < 1.0e12 &&
               std::abs(point.y) < 1.0e12;
    }
}

bool LevelOne::Save()
{
    return SaveTo(savePath_);
}

void LevelOne::RecoverPairedSave(const std::filesystem::path& directory)
{
    const auto pending = directory / L"transaction.pending";
    if (!std::filesystem::exists(pending))
    {
        return;
    }
    // A missing source means its atomic replacement already succeeded before interruption.
    for (const auto* name : {L"level_one.dat", L"world_simulation.dat"})
    {
        const auto staged = pending / name;
        if (std::filesystem::exists(staged) &&
            !MoveFileExW(staged.c_str(), (directory / name).c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            throw std::runtime_error("Cannot finish paired gameplay save");
        }
    }
    std::filesystem::remove(pending);
}

bool LevelOne::SaveWithSociety()
{
    try
    {
        const auto directory = savePath_.parent_path();
        const auto staging = directory / L"transaction.staging";
        const auto pending = directory / L"transaction.pending";
        std::filesystem::create_directories(staging);
        if (!SaveTo(staging / savePath_.filename()) ||
            !simulation_->SaveTo(staging / simulation_->path_.filename()))
        {
            throw std::runtime_error("Cannot stage paired gameplay save: " +
                                     error_ + " " + simulation_->Error());
        }
        // Publish only after both complete snapshots exist. Startup replays a published pair.
        if (!MoveFileExW(staging.c_str(), pending.c_str(), MOVEFILE_WRITE_THROUGH))
        {
            throw std::runtime_error("Cannot publish paired gameplay save");
        }
        RecoverPairedSave(directory);
        urgentSave_ = false;
        return true;
    }
    catch (const std::exception& e)
    {
        // Prevent independent autosaves or shutdown saves from writing half of the transaction.
        error_ = simulation_->error_ = e.what();
        return false;
    }
}

bool LevelOne::SaveTo(const std::filesystem::path& destination)
{
    if (!error_.empty())
    {
        return false;
    }
    try
    {
        auto temporary = destination;
        temporary += L".tmp";
        std::ofstream out(temporary, std::ios::trunc);
        out << std::setprecision(17);
        out << "GSE_LEVEL_ONE 6 " << seed_ << '\n';
        out << player_.position.x << ' ' << player_.position.y << ' ' << player_.level << ' '
            << player_.experience << ' ' << player_.health << ' ' << player_.weaponRank << ' '
            << player_.kills << ' ' << player_.retreats << ' ' << player_.souls << ' '
            << player_.upgrades << ' ' << player_.potions << ' ' << player_.magnets << '\n';
        out << int(phase_) << ' ' << nextId_ << ' ' << magnetTime_ << '\n';
        out << enemies_.size() << '\n';
        for (const Enemy& enemy : enemies_)
        {
            out << enemy.id << ' ' << int(enemy.kind) << ' ' << enemy.position.x << ' '
                << enemy.position.y << ' ' << enemy.health << ' ' << enemy.maxHealth << ' '
                << enemy.playerDamage << ' ' << enemy.beaconWave << '\n';
        }
        out << drops_.size() << '\n';
        for (const ItemDrop& drop : drops_)
        {
            out << drop.id << ' ' << int(drop.kind) << ' ' << drop.position.x << ' '
                << drop.position.y << ' ' << drop.amount << '\n';
        }
        WriteLife(out, life_);
        out << soulNpcs_.size() << '\n';
        for (const SoulNpc& soul : soulNpcs_)
        {
            out << soul.id << ' ' << soul.deathNumber << ' ' << soul.position.x << ' '
                << soul.position.y << ' ' << soul.inheritedLevel << ' ' << soul.inheritedWeapon
                << ' ' << soul.meetings << ' ' << soul.feeling << '\n';
            WriteLife(out, soul.life);
        }
        out << "RPG 1\n";
        for (int value : rpg_.inventory)
        {
            out << value << ' ';
        }
        out << '\n';
        for (int value : rpg_.equipped)
        {
            out << value << ' ';
        }
        out << '\n';
        for (bool value : rpg_.claimed)
        {
            out << value << ' ';
        }
        out << '\n'
            << rpg_.hunts << ' ' << rpg_.finds << ' ' << rpg_.trades << ' ' << rpg_.bosses << ' '
            << rpg_.visited << ' ' << rpg_.bountyBaseline << ' ' << rpg_.bountyRound << ' '
            << rpg_.bossTimer << ' ' << rpg_.bossVillage << ' ' << rpg_.lastBossVillage << '\n';
        out << beaconStage_ << ' ' << waveUnspawned_ << ' ' << chapterBeacons_.size() << '\n';
        for (const auto& beacon : chapterBeacons_)
        {
            out << beacon.first << ' ' << beacon.second << '\n';
        }
        out << random_ << '\n';
        out.flush();
        if (!out)
        {
            throw std::runtime_error("Cannot write level checkpoint");
        }
        out.close();
        if (!out || !MoveFileExW(temporary.c_str(),
                                 destination.c_str(),
                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        {
            throw std::runtime_error("Cannot commit level checkpoint");
        }
        return true;
    }
    catch (const std::exception& e)
    {
        error_ = std::string("LEVEL SAVE: ") + e.what();
        return false;
    }
}

void LevelOne::Load()
{
    try
    {
        if (!std::filesystem::exists(savePath_))
        {
            Save();
            return;
        }
        std::ifstream in(savePath_);
        std::string magic;
        int version = 0;
        std::uint64_t seed = 0;
        if (!(in >> magic >> version >> seed) || magic != "GSE_LEVEL_ONE" ||
            (version < 1 || version > 6) || seed != seed_)
        {
            throw std::runtime_error("Invalid level header; original preserved");
        }

        PlayerProgress player;
        if (!(in >> player.position.x >> player.position.y >> player.level >> player.experience >>
              player.health >> player.weaponRank >> player.kills >> player.retreats >>
              player.souls >> player.upgrades >> player.potions >> player.magnets) ||
            !ValidPoint(player.position) || player.level < 1 || player.level > MaxCharacterLevel ||
            player.experience < 0 || player.experience >= player.ExperienceNeeded() ||
            !std::isfinite(player.health) || player.health <= 0.0 ||
            player.health > player.MaxHealth() + (version >= 3 ? 130 : 0) ||
            player.weaponRank < 0 || player.weaponRank > 20)
        {
            throw std::runtime_error("Invalid player data; original preserved");
        }
        for (int count : {player.kills,
                          player.retreats,
                          player.souls,
                          player.upgrades,
                          player.potions,
                          player.magnets})
        {
            if (count < 0 || count > 1000000)
            {
                throw std::runtime_error("Invalid player counters; original preserved");
            }
        }

        int phase = 0;
        std::uint64_t nextId = 0;
        double magnet = 0.0;
        if (!(in >> phase >> nextId >> magnet) || phase < 0 || phase > 2 || nextId == 0 ||
            !std::isfinite(magnet) || magnet < 0.0 || magnet > 8.0)
        {
            throw std::runtime_error("Invalid level progress; original preserved");
        }
        std::vector<Enemy> enemies;
        std::vector<ItemDrop> drops;
        std::set<std::uint64_t> ids;
        size_t count = 0;
        int bosses = 0;
        if (!(in >> count) || count > 1000000)
        {
            throw std::runtime_error("Invalid enemy count");
        }
        for (size_t i = 0; i < count; ++i)
        {
            Enemy enemy;
            int kind = 0;
            if (!(in >> enemy.id >> kind >> enemy.position.x >> enemy.position.y >> enemy.health >>
                  enemy.maxHealth) ||
                kind < 0 || kind > 2 || !ValidPoint(enemy.position) ||
                !std::isfinite(enemy.health) || !std::isfinite(enemy.maxHealth) ||
                enemy.health <= 0.0 || enemy.maxHealth > 10000.0 ||
                enemy.health > enemy.maxHealth || enemy.id == 0 || enemy.id >= nextId ||
                !ids.insert(enemy.id).second)
            {
                throw std::runtime_error("Invalid enemy data; original preserved");
            }
            enemy.kind = static_cast<EnemyKind>(kind);
            if (version >= 3 &&
                (!(in >> enemy.playerDamage) || !std::isfinite(enemy.playerDamage) ||
                 enemy.playerDamage < 0 || enemy.playerDamage > 10000000))
            {
                throw std::runtime_error("Invalid boss participation");
            }
            if (version >= 5 && (!(in >> enemy.beaconWave) ||
                                 (enemy.beaconWave && enemy.kind == EnemyKind::Boss)))
            {
                throw std::runtime_error("Invalid wave enemy");
            }
            if (version < 3 && enemy.kind == EnemyKind::Boss)
            {
                enemy.health = enemy.health / enemy.maxHealth * VillageBossHealth;
                enemy.maxHealth = VillageBossHealth;
            }
            enemy.attackTimer = 2.0;
            enemy.attackPoint = enemy.position;
            bosses += enemy.kind == EnemyKind::Boss ? 1 : 0;
            enemies.push_back(enemy);
        }
        if ((phase == int(LevelPhase::BossFight) && bosses != 1) ||
            (phase != int(LevelPhase::BossFight) && bosses != 0))
        {
            throw std::runtime_error("Inconsistent boss state; original preserved");
        }
        if (!(in >> count) || count > 1000000)
        {
            throw std::runtime_error("Invalid drop count");
        }
        for (size_t i = 0; i < count; ++i)
        {
            ItemDrop drop;
            int kind = 0;
            if (!(in >> drop.id >> kind >> drop.position.x >> drop.position.y >> drop.amount) ||
                kind < 0 || kind > (version >= 3 ? 4 : 3) ||
                (kind == 4 && drop.amount > RpgItemCount) || !ValidPoint(drop.position) ||
                drop.amount <= 0 || drop.amount > 10000 || drop.id == 0 || drop.id >= nextId ||
                !ids.insert(drop.id).second)
            {
                throw std::runtime_error("Invalid item data; original preserved");
            }
            drop.kind = static_cast<DropKind>(kind);
            drops.push_back(drop);
        }
        LifeRecord life;
        std::vector<SoulNpc> souls;
        if (version >= 2)
        {
            ReadLife(in, life);
            if (!(in >> count) || count > 1000000)
            {
                throw std::runtime_error("Invalid soul count");
            }
            std::set<int> deaths;
            for (size_t i = 0; i < count; ++i)
            {
                SoulNpc soul;
                if (!(in >> soul.id >> soul.deathNumber >> soul.position.x >> soul.position.y >>
                      soul.inheritedLevel >> soul.inheritedWeapon >> soul.meetings >>
                      soul.feeling) ||
                    soul.id == 0 || soul.id >= nextId || !ids.insert(soul.id).second ||
                    soul.deathNumber <= 0 || soul.deathNumber > player.retreats ||
                    !deaths.insert(soul.deathNumber).second || !ValidPoint(soul.position) ||
                    soul.inheritedLevel < 1 || soul.inheritedLevel > MaxCharacterLevel ||
                    soul.inheritedWeapon < 0 || soul.inheritedWeapon > 20 || soul.meetings < 0 ||
                    soul.meetings > 1000000000 || soul.feeling < 0 || soul.feeling > 2)
                {
                    throw std::runtime_error("Invalid soul identity; original preserved");
                }
                ReadLife(in, soul.life);
                souls.push_back(soul);
            }
        }
        RpgProgress rpg;
        if (version >= 3)
        {
            std::string section;
            int schema = 0;
            if (!(in >> section >> schema) || section != "RPG" || schema != 1)
            {
                throw std::runtime_error("Invalid RPG header");
            }
            for (int& value : rpg.inventory)
            {
                if (!(in >> value) || value < 0 || value > 999)
                {
                    throw std::runtime_error("Invalid inventory");
                }
            }
            for (int slot = 0; slot < 3; ++slot)
            {
                int& id = rpg.equipped[slot];
                if (!(in >> id) || id < -1 || id >= RpgItemCount ||
                    (id >= 0 && (int(ItemCatalog()[id].slot) != slot || rpg.inventory[id] <= 0 ||
                                 player.level < ItemCatalog()[id].requiredLevel)))
                {
                    throw std::runtime_error("Invalid equipment");
                }
                if (id >= 0)
                {
                    player.gearHealth += ItemCatalog()[id].health;
                }
            }
            if (player.health > player.MaxHealth())
            {
                throw std::runtime_error("Health exceeds equipped maximum");
            }
            for (bool& flag : rpg.claimed)
            {
                int value = 0;
                if (!(in >> value) || value < 0 || value > 1)
                {
                    throw std::runtime_error("Invalid quest claim");
                }
                flag = value != 0;
            }
            if (!(in >> rpg.hunts >> rpg.finds >> rpg.trades >> rpg.bosses >> rpg.visited >>
                  rpg.bountyBaseline >> rpg.bountyRound >> rpg.bossTimer >> rpg.bossVillage >>
                  rpg.lastBossVillage))
            {
                throw std::runtime_error("Invalid RPG progress");
            }
            for (int value : {rpg.hunts,
                              rpg.finds,
                              rpg.trades,
                              rpg.bosses,
                              rpg.bountyBaseline,
                              rpg.bountyRound})
            {
                if (value < 0 || value > 1000000000)
                {
                    throw std::runtime_error("Invalid RPG counters");
                }
            }
            if (rpg.visited < 0 || rpg.visited >= (1 << VillageCount) ||
                rpg.bountyBaseline > rpg.hunts || !std::isfinite(rpg.bossTimer) ||
                rpg.bossTimer < 0 || rpg.bossTimer > BossInterval || rpg.bossVillage < -1 ||
                rpg.bossVillage >= VillageCount || rpg.lastBossVillage < -1 ||
                rpg.lastBossVillage >= VillageCount || (bosses && rpg.bossVillage < 0))
            {
                throw std::runtime_error("Invalid boss schedule");
            }
        }
        else if (bosses)
        {
            double nearest = 1e30;
            for (const auto& enemy : enemies)
            {
                if (enemy.kind != EnemyKind::Boss)
                {
                    continue;
                }
                for (int i = 0; i < VillageCount; ++i)
                {
                    auto center = Villages()[i].center;
                    double d = std::hypot(center.x - enemy.position.x, center.y - enemy.position.y);
                    if (d < nearest)
                    {
                        nearest = d;
                        rpg.bossVillage = rpg.lastBossVillage = i;
                    }
                }
            }
            rpg.bossTimer = BossInterval;
        }
        if (phase == int(LevelPhase::Cleared))
        {
            phase = int(LevelPhase::Farming);
        }
        if (version >= 5)
        {
            int lit = 0;
            constexpr int previousBeaconGoal = 5;
            const int goal = version == 5 ? previousBeaconGoal : ChapterBeaconGoal;
            if (!(in >> beaconStage_ >> waveUnspawned_ >> lit) ||
                beaconStage_ < 0 || beaconStage_ > 4 || lit < 0 || lit > goal ||
                (beaconStage_ == 0 ? lit >= goal : (lit != goal && lit != previousBeaconGoal)))
            {
                throw std::runtime_error("Invalid beacon chapter");
            }
            const int waveSize = beaconStage_ == 4 ? 0 :
                                 (version == 5 ? beaconStage_ * 6 : BeaconWaveSize(beaconStage_));
            int alive = int(std::count_if(enemies.begin(), enemies.end(),
                                          [](const Enemy& e) { return e.beaconWave; }));
            if (waveUnspawned_ < 0 || waveUnspawned_ > waveSize || alive > waveSize - waveUnspawned_)
            {
                throw std::runtime_error("Invalid wave population");
            }
            if (version == 5 && beaconStage_ >= 1 && beaconStage_ <= 3)
            {
                waveUnspawned_ += BeaconWaveSize(beaconStage_) - waveSize;
            }
            for (int i = 0; i < lit; ++i)
            {
                ChunkKey beacon;
                if (!(in >> beacon.first >> beacon.second) || !chapterBeacons_.insert(beacon).second)
                {
                    throw std::runtime_error("Invalid beacon coordinates");
                }
            }
        }
        std::mt19937 random;
        if (!(in >> random))
        {
            throw std::runtime_error("Invalid random generator state; original preserved");
        }

        if (version < 4)
        {
            auto backup = savePath_;
            backup += L".before_settlements_v4.bak";
            if (!std::filesystem::exists(backup))
            {
                std::filesystem::copy_file(savePath_, backup);
            }
            if (rpg.bossVillage >= 0)
            {
                for (auto& enemy : enemies)
                {
                    if (enemy.kind == EnemyKind::Boss)
                    {
                        enemy.position = enemy.attackPoint = VillageApproach(rpg.bossVillage);
                    }
                }
            }
        }
        player_ = player;
        rpg_ = rpg;
        RebuildEquipment();
        enemies_ = std::move(enemies);
        drops_ = std::move(drops);
        phase_ = static_cast<LevelPhase>(phase);
        nextId_ = nextId;
        magnetTime_ = magnet;
        random_ = random;
        life_ = life;
        soulNpcs_ = std::move(souls);
        invulnerable_ = 2.0;
    }
    catch (const std::exception& e)
    {
        error_ = std::string("LEVEL LOAD: ") + e.what();
    }
}
