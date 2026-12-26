// Copyright (c) 2026 the Hot++ project.
// This work is licensed under the terms of the MIT license.
// For a copy, see <https://opensource.org/licenses/MIT> or the accompanying LICENSE file.

// Hand-written generation 2 of the Player class.
//
// Changes against generation 1:
//   - The Tick body is different: the actor moves twice as fast and no heal runs.
//   - The field hp has the new name health: @was("hp").
//   - The new field shield = 25.
//   - The heal body is different: it heals twice the amount.
//
// The shell is the same as in generation 1. The thunk of heal is in
// generation 1 and is not repeated here.
#include "Actor.h"
#include "hot/runtime.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <new>

constexpr uint32_t GEN = 2;

enum : unsigned
{
    SLOT_Tick = 0,
    SLOT_TakeDamage_f = 1,
    SLOT_TakeDamage_Af = 2,
    SLOT_heal = 3,
    SLOT_COUNT = 4,
};

extern hot::ClassRecord Player_record;

// ---------------------------------------------------------------- shell
struct Player_Shell final
    : Actor
    , hot::ShellBase
{
    template <class... A>
    explicit Player_Shell(hot::Construct, A&&... a)
        : Actor(std::forward<A>(a)...)
    {
        hot::init_state(this, &Player_record);
    }
    ~Player_Shell() override { hot::destroy_state(this); }

    void Tick(float dt) override { return hot::call<void(Actor*, float)>(this, SLOT_Tick, dt); }
    void TakeDamage(float a) override { return hot::call<void(Actor*, float)>(this, SLOT_TakeDamage_f, a); }
    void TakeDamage(Actor& src, float a) override
    {
        return hot::call<void(Actor*, Actor&, float)>(this, SLOT_TakeDamage_Af, src, a);
    }
};

// ---------------------------------------------------------------- state
struct PlayerState_g2
{
    hot::ShellBase* __hot_owner; // the runtime writes it (has_owner)
    float health;
    float speed;
    float shield;

    void Tick(float dt);
    void TakeDamage_f(float amount);
    void TakeDamage_Af(Actor& src, float amount);
    void heal(float amount);
};

static void init_health(void*, void* f)
{
    new (f) float(100.0f);
}
static void init_speed(void*, void* f)
{
    new (f) float(5.0f);
}
static void init_shield(void*, void* f)
{
    new (f) float(25.0f);
}
static void move_float(void* dst, const void* src)
{
    new (dst) float(*static_cast<const float*>(src));
}

constexpr uint8_t kFloatFlags = hot::kTriviallyCopyable | hot::kNothrowMove;

static const hot::FieldInfo Player_fields[] = {
    {"health", "hp", typeid(float).name(), offsetof(PlayerState_g2, health), sizeof(float), alignof(float), kFloatFlags,
        init_health, move_float, nullptr},
    {"speed", nullptr, typeid(float).name(), offsetof(PlayerState_g2, speed), sizeof(float), alignof(float),
        kFloatFlags, init_speed, move_float, nullptr},
    {"shield", nullptr, typeid(float).name(), offsetof(PlayerState_g2, shield), sizeof(float), alignof(float),
        kFloatFlags, init_shield, move_float, nullptr, nullptr, nullptr, nullptr, nullptr, hot::field_blank<float>()},
};

static const hot::StateLayout Player_layout = {
    "PlayerState_g2",
    sizeof(PlayerState_g2),
    alignof(PlayerState_g2),
    3,
    Player_fields,
    true,
};

// ------------------------------------------------- generation functions
void PlayerState_g2::heal(float amount)
{
    if (HOT_UNLIKELY(hot::active_generation != GEN))
        return hot::stale_call("Player::heal");
    [[maybe_unused]] auto* self = static_cast<Player_Shell*>(__hot_owner);
    [[maybe_unused]] auto* st = this;
    st->health = std::min(st->health + 2.0f * amount, 100.0f);
    std::printf("[gen2] %s: heal %.1f (x2) -> health=%.1f\n", self->Name.c_str(), amount, st->health);
}

void PlayerState_g2::Tick(float dt)
{
    if (HOT_UNLIKELY(hot::active_generation != GEN))
        return hot::stale_call("Player::Tick");
    [[maybe_unused]] auto* self = static_cast<Player_Shell*>(__hot_owner);
    [[maybe_unused]] auto* st = this;
    self->Move({2.0f * st->speed * dt, 0, 0});
    std::printf("[gen2] %s: Tick dt=%.4f pos.x=%.4f health=%.1f shield=%.1f\n", self->Name.c_str(), dt,
        self->Position.x, st->health, st->shield);
}

void PlayerState_g2::TakeDamage_f(float amount)
{
    if (HOT_UNLIKELY(hot::active_generation != GEN))
        return hot::stale_call("Player::TakeDamage(float)");
    [[maybe_unused]] auto* self = static_cast<Player_Shell*>(__hot_owner);
    [[maybe_unused]] auto* st = this;
    st->health = std::max(st->health - amount, 0.0f);
    std::printf("[gen2] %s: TakeDamage %.1f -> health=%.1f\n", self->Name.c_str(), amount, st->health);
}

void PlayerState_g2::TakeDamage_Af(Actor& src, float amount)
{
    if (HOT_UNLIKELY(hot::active_generation != GEN))
        return hot::stale_call("Player::TakeDamage(Actor&, float)");
    [[maybe_unused]] auto* self = static_cast<Player_Shell*>(__hot_owner);
    [[maybe_unused]] auto* st = this;
    std::printf("[gen2] %s: hit by %s\n", self->Name.c_str(), src.Name.c_str());
    self->TakeDamage(amount);
}

// ------------------------------------------------------ record and entry
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif
static const hot::SlotFn Player_slots[SLOT_COUNT] = {
    reinterpret_cast<hot::SlotFn>(&PlayerState_g2::Tick),
    reinterpret_cast<hot::SlotFn>(&PlayerState_g2::TakeDamage_f),
    reinterpret_cast<hot::SlotFn>(&PlayerState_g2::TakeDamage_Af),
    reinterpret_cast<hot::SlotFn>(&PlayerState_g2::heal),
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

hot::ClassRecord Player_record = {
    "Player",
    GEN,
    Player_slots,
    SLOT_COUNT,
    &Player_layout,
    nullptr,
    "Actor",
    hot::shell_layout_hash("Actor", sizeof(Player_Shell), alignof(Player_Shell), 3),
};

static hot::Instance Player_create()
{
    auto* p = new Player_Shell(hot::Construct{}, std::string("Player"));
    return {static_cast<Actor*>(p), p};
}

extern "C" void script_register(hot::Registry& reg)
{
    reg.add(&Player_record, &Player_create);
}
