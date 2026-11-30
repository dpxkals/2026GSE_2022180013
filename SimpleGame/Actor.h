#pragma once

#include <cstdint>
#include <functional>
#include <string>

struct ActorPosition
{
    double x = 0.0;
    double y = 0.0;
};

// Presentation only: never serialized or used by collision / combat rules.
struct ActorPose
{
    float stride = 0, breath = 0, attack = 0, hurt = 0;
    float facing = 1, moving = 0, phase = 0, work = 0;
    float yaw = 1.570796327f;
    float moveSpeed = 0;
};

enum class RenderLayer
{
    Ground,
    GroundOverlay,
    World,
    Effects,
    UI
};

enum class UpdatePhase
{
    Static,
    Passive,
    Effects,
    Player,
    Enemies,
    Projectiles,
    Items
};

class SceneGraph;

// Rendering-library independent scene object. A binding can expose a saved component's
// position directly, avoiding a second transform that drifts away from gameplay state.
class Actor
{
  public:
    using Id = std::uint64_t;
    Actor(std::string key, std::string type);
    virtual ~Actor() = default;
    Actor(const Actor&) = delete;
    Actor& operator=(const Actor&) = delete;

    Id GetId() const;
    Id Parent() const;
    const std::string& Key() const;
    const std::string& Type() const;
    virtual ActorPosition Position() const;
    virtual void Update(double dt);
    ActorPose Animate(double time, double attackCooldown = 0, double health = -1);
    void BindPosition(std::function<ActorPosition()> read,
                      std::function<void(ActorPosition)> write);
    void BindUpdate(std::function<void(double)> update);
    void BindRemoval(std::function<void()> remove);

    bool active = true;
    bool visible = true;
    RenderLayer layer = RenderLayer::World;
    UpdatePhase phase = UpdatePhase::Passive;
    std::uint64_t recordId = 0;
    float opacity = 1.0f;

  private:
    friend class SceneGraph;
    void WritePosition(ActorPosition value);
    Id id_ = 0;
    Id parent_ = 0;
    std::string key_;
    std::string type_;
    ActorPosition position_;
    ActorPosition propagatedTranslation_;
    ActorPosition animationPosition_;
    double animationTime_ = -1, animationPhase_ = 0, animationAttack_ = 0;
    double animationCooldown_ = 0, animationMoving_ = 0;
    double animationHealth_ = -1, animationHurt_ = 0;
    float animationFacing_ = 1;
    float animationYaw_ = 1.570796327f;
    std::function<ActorPosition()> readPosition_;
    std::function<void(ActorPosition)> writePosition_;
    std::function<void(double)> update_;
    std::function<void()> remove_;
};
