#pragma once
#include "aot_demo.shell.h"
#ifndef HOT_IFACE_CLASSES_ONLY

// ---------------------------------------------------------------- struct Tagged
struct Tagged;
struct Tagged {
    int32_t Order;
#line 8 "aot_demo.hot"
    Tagged()
#line 8 "aot_demo.hot"
        : Order()
#line 8 "aot_demo.hot"
 {}
    template <class S_ = Tagged> bool operator==(const Tagged& o) const { const auto& __o = static_cast<const S_&>(o); return this->Order == __o.Order; }
    template <class S_ = Tagged> bool operator!=(const Tagged& o) const { return !(*this == static_cast<const S_&>(o)); }
#line 44 "aot_demo.hot.cpp"
    static constexpr bool __hot_can_blank() { return hot::can_blank<decltype(Tagged::Order)>(); }
    static void __hot_blank(void* p) { [[maybe_unused]] auto* s = static_cast<Tagged*>(p); hot::blank_member(s->Order); }
};

#line 8 "aot_demo.hot"
static void Tagged__init_Order(void*, void* f) { using T = int32_t; new (f) T(); }
#line 51 "aot_demo.hot.cpp"
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winvalid-offsetof"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Winvalid-offsetof"
#endif
static const hot::FieldInfo Tagged_fields[] = {
    {"Order", nullptr, typeid(hot::typekey_t<int32_t>).name(), offsetof(Tagged, Order), sizeof(int32_t),
     alignof(int32_t), hot::field_flags<int32_t>(), Tagged__init_Order, hot::move_field<int32_t>, hot::field_destroyer<int32_t>(), nullptr, nullptr, nullptr, hot::field_copy<int32_t>(), hot::field_blank<int32_t>(), nullptr, 1469598103934665603ull},
};
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
[[maybe_unused]] static const hot::StateLayout Tagged_layout = {
    "Tagged", sizeof(Tagged), alignof(Tagged), 1, Tagged_fields,
};

#endif
// ---------------------------------------------------------------- state
struct hot_state_Fighter {
    hot::ShellBase* __hot_owner;
    int32_t hp;
    int32_t ticks;
    float shield_raw;
    int32_t __p_Level;

    void ctor(int32_t start);
    void dtor();
    int32_t Power();
    int32_t Attack();
    void Tick(float dt);
    void TakeDamage_f(float amount);
    int32_t get_Level();
    void set_Level(int32_t value);
    float get_Shield();
    void set_Shield(float value);
    // Not overridden: call the implementation of Actor.
#line 10 "aot_demo.hot"
    HOT_NODEBUG void __fwd_TakeDamage_Af(Actor& a0, float a1)
#line 10 "aot_demo.hot"
    {
#line 10 "aot_demo.hot"
        return static_cast<Fighter_Shell*>(__hot_owner)->__hot_base_TakeDamage_Af(a0, a1);
#line 10 "aot_demo.hot"
    }
#line 185 "aot_demo.hot.cpp"
};

// ---------------------------------------------------------------- state
struct hot_state_Veteran : hot_state_Fighter {
    int32_t rage;
    int32_t parent_power;

    void ctor(int32_t start, int32_t r);
    void dtor();
    int32_t Power();
    int32_t Attack();
    void Tick(float dt);
};

// ---------------------------------------------------------------- state
struct hot_state_Spawner {
    hot::ShellBase* __hot_owner;
    std::shared_ptr<Fighter> kid;
    int32_t power;
    int32_t attack;
    bool is_veteran;

    void dtor();
    void Tick(float dt);
    // Not overridden: call the implementation of Actor.
#line 70 "aot_demo.hot"
    HOT_NODEBUG void __fwd_TakeDamage_f(float a0)
#line 70 "aot_demo.hot"
    {
#line 70 "aot_demo.hot"
        return static_cast<Spawner_Shell*>(__hot_owner)->__hot_base_TakeDamage_f(a0);
#line 70 "aot_demo.hot"
    }
#line 1157 "aot_demo.hot.cpp"
    // Not overridden: call the implementation of Actor.
#line 70 "aot_demo.hot"
    HOT_NODEBUG void __fwd_TakeDamage_Af(Actor& a0, float a1)
#line 70 "aot_demo.hot"
    {
#line 70 "aot_demo.hot"
        return static_cast<Spawner_Shell*>(__hot_owner)->__hot_base_TakeDamage_Af(a0, a1);
#line 70 "aot_demo.hot"
    }
#line 1167 "aot_demo.hot.cpp"
};

