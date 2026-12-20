#include <Jolt/Jolt.h>

#include "physics/world.hpp"
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/StateRecorderImpl.h>
#include <Jolt/RegisterTypes.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>

namespace ngen::physics {
namespace {
class Runtime {
  public:
    Runtime() {
        JPH::RegisterDefaultAllocator();
        factory_ = std::make_unique<JPH::Factory>();
        JPH::Factory::sInstance = factory_.get();
        JPH::RegisterTypes();
    }
    ~Runtime() {
        JPH::UnregisterTypes();
        JPH::Factory::sInstance = nullptr;
    }
    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;

  private:
    std::unique_ptr<JPH::Factory> factory_;
};
class Broadphase final : public JPH::BroadPhaseLayerInterface {
    JPH::uint GetNumBroadPhaseLayers() const override { return 2; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer layer) const override {
        return JPH::BroadPhaseLayer(static_cast<JPH::BroadPhaseLayer::Type>(layer));
    }
};
class ObjectBroadphase final : public JPH::ObjectVsBroadPhaseLayerFilter {
    bool ShouldCollide(JPH::ObjectLayer object, JPH::BroadPhaseLayer broadphase) const override {
        return object != 0 || broadphase.GetValue() != 0;
    }
};
class ObjectPair final : public JPH::ObjectLayerPairFilter {
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override {
        return a != 0 || b != 0;
    }
};
JPH::Vec3 vector(std::array<float, 3> value) { return {value[0], value[1], value[2]}; }
constexpr double authored_position_limit = 8192;
bool position_fits(const std::array<double, 3> &position, double limit = authored_position_limit) {
    return std::ranges::all_of(position, [limit](double x) { return std::abs(x) <= limit; });
}
struct Wrench {
    JPH::Vec3 force, torque;
};
bool motion_fits(const JPH::Body &body, const Wrench &wrench, float mass_scale = 1) {
    const auto *motion = body.GetMotionProperties();
    const auto linear = body.GetLinearVelocity() +
                        (body.GetAccumulatedForce() + wrench.force) *
                            (motion->GetInverseMass() * mass_scale / World::ticks_per_second);
    const auto angular =
        body.GetAngularVelocity() +
        body.GetInverseInertia().Multiply3x3(body.GetAccumulatedTorque() + wrench.torque) *
            (mass_scale / World::ticks_per_second);
    const auto speed_squared = linear.LengthSq(), spin_squared = angular.LengthSq();
    return std::isfinite(speed_squared) && std::isfinite(spin_squared) &&
           speed_squared <= motion->GetMaxLinearVelocity() * motion->GetMaxLinearVelocity() &&
           spin_squared <= motion->GetMaxAngularVelocity() * motion->GetMaxAngularVelocity();
}
} // namespace
struct World::Impl {
    struct Slot {
        JPH::BodyID native;
        std::uint64_t generation{};
        double mass{};
        bool dynamic{}, live{}, constrained{};
    };
    JPH::JobSystemSingleThreaded jobs{1024};
    Broadphase broadphase;
    ObjectBroadphase object_broadphase;
    ObjectPair object_pair;
    std::thread::id owner{std::this_thread::get_id()};
    coordinates::Frame frame;
    JPH::TempAllocatorImpl temporary;
    std::vector<Slot> slots;
    std::vector<std::array<double, 3>> positions;
    std::array<JPH::Ref<JPH::TwoBodyConstraint>, body_capacity> constraints{};
    std::size_t constraint_count{};
    bool failed{}, started{}, optimize_first_step;
    const Contact contact;
    // Destroy the system before its borrowed filters, scratch and job owner.
    JPH::PhysicsSystem physics;
    Impl(std::uint64_t id, const coordinates::Position &origin, Tick initial_tick, Contact mode,
         std::size_t limit)
        : frame{.stamp = {id, 1, initial_tick}, .origin = origin},
          temporary(std::size_t{limit > body_capacity ? 32U : 8U} * 1024 * 1024), slots(limit),
          positions(limit), optimize_first_step(limit > body_capacity), contact(mode) {
        physics.Init(static_cast<JPH::uint>(limit), 0, 8192, 4096, broadphase, object_broadphase,
                     object_pair);
        physics.SetGravity(JPH::Vec3::sZero());
        if (contact == Contact::buffered) {
            auto settings = physics.GetPhysicsSettings();
            // Keep translation before a sweep and allowed penetration inside
            // the shell even for the largest admitted box (256 m half extent).
            settings.mLinearCastThreshold = .0001F;
            settings.mLinearCastMaxPenetration = .0001F;
            physics.SetPhysicsSettings(settings);
        }
    }
    ~Impl() {
        for (std::size_t i = 0; i < constraint_count; ++i) {
            physics.RemoveConstraint(constraints[i].GetPtr());
            constraints[i] = nullptr;
        }
        auto &bodies = physics.GetBodyInterface();
        for (const auto &slot : slots)
            if (slot.live) {
                bodies.RemoveBody(slot.native);
                bodies.DestroyBody(slot.native);
            }
    }
    bool owns_thread() const { return owner == std::this_thread::get_id(); }
    bool valid(BodyId id) const {
        return id.world == frame.stamp.id && id.slot < slots.size() && slots[id.slot].live &&
               slots[id.slot].generation == id.generation;
    }
};
World::World(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
World::~World() = default;
Result<std::unique_ptr<World>> World::create(coordinates::Position origin, Tick initial_tick,
                                             Contact contact, std::size_t body_limit) {
    if (body_limit == 0 || body_limit > max_body_capacity ||
        (contact != Contact::solid && contact != Contact::buffered))
        return Error::invalid;
    const auto canonical = coordinates::normalize(origin);
    if (const auto *error = std::get_if<Error>(&canonical))
        return *error;
    if (std::get<coordinates::Position>(canonical) != origin)
        return Error::invalid;
    try {
        static Runtime runtime;
        static std::atomic<std::uint64_t> domains{};
        auto domain = domains.load();
        do {
            if (domain == std::numeric_limits<std::uint64_t>::max())
                return Error::overflow;
        } while (!domains.compare_exchange_weak(domain, domain + 1));
        return std::unique_ptr<World>(new World(
            std::make_unique<Impl>(domain + 1, origin, initial_tick, contact, body_limit)));
    } catch (const std::bad_alloc &) {
        return Error::capacity;
    }
}
Result<BodyId> World::add_two_section_hull(const Box &section) {
    return add_shape(section, true, {});
}
Result<std::monostate> World::constrain_distance(BodyId a, BodyId b, float metres) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(a) || !impl_->valid(b))
        return Error::stale;
    const auto &first = impl_->slots[a.slot];
    const auto &second = impl_->slots[b.slot];
    if (a == b || (!first.dynamic && !second.dynamic) || !(metres >= 0.1F && metres <= 8192))
        return Error::invalid;
    if (impl_->constraint_count == impl_->constraints.size())
        return Error::capacity;

    JPH::DistanceConstraintSettings settings;
    settings.mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
    settings.mMinDistance = metres;
    settings.mMaxDistance = metres;
    auto &bodies = impl_->physics.GetBodyInterface();
    JPH::Ref<JPH::TwoBodyConstraint> constraint =
        bodies.CreateConstraint(&settings, first.native, second.native);
    if (constraint == nullptr)
        return Error::invalid;
    impl_->physics.AddConstraint(constraint.GetPtr());
    impl_->constraints[impl_->constraint_count++] = constraint;
    impl_->slots[a.slot].constrained = impl_->slots[b.slot].constrained = true;
    return std::monostate{};
}
Result<bool> World::in_contact(BodyId a, BodyId b) const {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(a) || !impl_->valid(b))
        return Error::stale;
    if (a == b)
        return Error::invalid;
    return impl_->physics.WereBodiesInContact(impl_->slots[a.slot].native,
                                              impl_->slots[b.slot].native);
}
Result<std::size_t> World::save_solver(std::span<unsigned char> output) const try {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    JPH::StateRecorderImpl recorder;
    impl_->physics.SaveState(recorder);
    if (recorder.IsFailed() || recorder.GetDataSize() > output.size())
        return Error::capacity;
    const auto bytes = recorder.GetData();
    std::ranges::copy(bytes, output.begin());
    return bytes.size();
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<std::monostate> World::restore_trusted_solver(std::span<const unsigned char> state) try {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (impl_->started || state.empty())
        return Error::invalid;
    JPH::StateRecorderImpl recorder;
    recorder.WriteBytes(state.data(), state.size());
    recorder.Rewind();
    if (recorder.IsFailed())
        return Error::capacity;
    impl_->started = true;
    // Native restoration can mutate bodies before encountering a failure.
    impl_->failed = true;
    if (!impl_->physics.RestoreState(recorder) || recorder.IsFailed())
        return Error::invalid;
    unsigned char extra{};
    recorder.ReadBytes(&extra, 1);
    if (!recorder.IsEOF())
        return Error::invalid;
    impl_->failed = false;
    return std::monostate{};
} catch (const std::bad_alloc &) {
    return Error::capacity;
}

Result<std::monostate> World::retire(BodyId id) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(id))
        return Error::stale;
    auto &slot = impl_->slots[id.slot];
    if (!slot.dynamic)
        return Error::invalid;
    if (slot.constrained)
        return Error::busy;
    auto &bodies = impl_->physics.GetBodyInterface();
    bodies.RemoveBody(slot.native);
    bodies.DestroyBody(slot.native);
    slot.live = false;
    return std::monostate{};
}
Result<BodyId> World::add_box(const Box &description, const InitialMotion &motion) {
    return add_shape(description, false, motion);
}
Result<BodyId> World::add_clear_box(const Box &description) {
    return add_shape(description, false, {}, Placement::clear);
}
Result<BodyId> World::restore_box(const Box &description, const InitialMotion &motion) {
    return add_shape(description, false, motion, Placement::restored);
}
Result<BodyId> World::add_shape(const Box &description, bool two_sections,
                                const InitialMotion &motion, Placement placement) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    const auto limit = placement == Placement::restored ? coordinates::local_limit_metres
                                                        : authored_position_limit;
    if (!std::all_of(description.half_extent_metres.begin(), description.half_extent_metres.end(),
                     [](float v) { return v >= .1F && v <= 256; }) ||
        (two_sections &&
         (description.half_extent_metres[0] > 250 || impl_->contact == Contact::buffered)) ||
        (placement != Placement::authored && !description.dynamic) ||
        !position_fits(description.position_metres, limit) || !std::isfinite(description.mass_kg) ||
        description.mass_kg < 1 || description.mass_kg > 1e12)
        return Error::invalid;
    auto at = std::find_if(impl_->slots.begin(), impl_->slots.end(), [](const Impl::Slot &s) {
        return !s.live && s.generation != UINT64_MAX;
    });
    if (at == impl_->slots.end())
        return Error::capacity;
    const auto &p = description.position_metres;
    const auto half = vector(description.half_extent_metres);
    JPH::BodyCreationSettings settings;
    settings.mPosition = {p[0], p[1], p[2]};
    if (placement == Placement::clear) {
        const auto margin = impl_->contact == Contact::buffered ? buffer_metres : 0.F;
        const auto extent = half + JPH::Vec3::sReplicate(margin);
        JPH::AnyHitCollisionCollector<JPH::CollideShapeBodyCollector> occupied;
        impl_->physics.GetBroadPhaseQuery().CollideAABox(
            {settings.mPosition - extent, settings.mPosition + extent}, occupied);
        if (occupied.HadHit())
            return Error::busy;
    }
    const auto &q = motion.rotation_xyzw;
    settings.mRotation = {q[0], q[1], q[2], q[3]};
    settings.mLinearVelocity = vector(motion.velocity_mps);
    settings.mAngularVelocity = vector(motion.angular_velocity_rps);
    const auto speed = settings.mLinearVelocity.LengthSq();
    const auto spin = settings.mAngularVelocity.LengthSq();
    if ((!description.dynamic && motion != InitialMotion{}) || !settings.mRotation.IsNormalized() ||
        !std::isfinite(speed) || !std::isfinite(spin) ||
        speed > settings.mMaxLinearVelocity * settings.mMaxLinearVelocity ||
        spin > settings.mMaxAngularVelocity * settings.mMaxAngularVelocity)
        return Error::invalid;
    settings.mMotionType =
        description.dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static;
    settings.mObjectLayer = description.dynamic ? 1 : 0;
    // The native body settings own the shape from construction to admission.
    // The compound's children are colliders of that one body, not separate bodies.
    settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    settings.mMassPropertiesOverride.mMass = static_cast<float>(description.mass_kg);
    if (two_sections) {
        const auto x = half.GetX();
        auto *sections = new JPH::StaticCompoundShapeSettings;
        settings.SetShapeSettings(sections);
        sections->AddShape({-x, 0, 0}, JPH::Quat::sIdentity(), new JPH::BoxShape(half));
        sections->AddShape({x, 0, 0}, JPH::Quat::sIdentity(), new JPH::BoxShape(half));
        if (!settings.ConvertShapeSettings().IsValid())
            return Error::invalid;
    } else if (description.dynamic && impl_->contact == Contact::buffered) {
        settings.SetShape(new JPH::BoxShape(half + JPH::Vec3::sReplicate(buffer_metres)));
        settings.mRestitution = .25F;
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::MassAndInertiaProvided;
        settings.mMassPropertiesOverride.SetMassAndInertiaOfSolidBox(half * 2, 1000);
        settings.mMassPropertiesOverride.ScaleToMass(static_cast<float>(description.mass_kg));
    } else {
        settings.SetShape(new JPH::BoxShape(half));
    }
    settings.mLinearDamping = settings.mAngularDamping = 0;
    settings.mAllowSleeping = false;
    settings.mFriction = 0;
    settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    const auto native = impl_->physics.GetBodyInterface().CreateAndAddBody(
        settings,
        description.dynamic ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    if (native.IsInvalid())
        return Error::capacity;
    at->native = native;
    ++at->generation;
    at->mass = description.mass_kg;
    at->dynamic = description.dynamic;
    at->live = true;
    return BodyId{static_cast<std::uint32_t>(at - impl_->slots.begin()), at->generation,
                  impl_->frame.stamp.id};
}
Result<std::monostate> World::apply(BodyId id, std::array<float, 3> force,
                                    std::array<float, 3> torque) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(id))
        return Error::stale;
    if (!impl_->slots[id.slot].dynamic ||
        !std::all_of(force.begin(), force.end(),
                     [](float v) { return std::isfinite(v) && std::abs(v) <= 1e12F; }) ||
        !std::all_of(torque.begin(), torque.end(),
                     [](float v) { return std::isfinite(v) && std::abs(v) <= 1e15F; }))
        return Error::invalid;
    {
        JPH::BodyLockRead lock(impl_->physics.GetBodyLockInterface(), impl_->slots[id.slot].native);
        if (!lock.Succeeded())
            return Error::stale;
        if (!motion_fits(lock.GetBody(), {.force = vector(force), .torque = vector(torque)}))
            return Error::invalid;
    }
    impl_->physics.GetBodyInterface().AddForceAndTorque(impl_->slots[id.slot].native, vector(force),
                                                        vector(torque));
    return std::monostate{};
}
Result<std::monostate> World::set_mass(BodyId id, double kilograms) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(id))
        return Error::stale;
    if (!impl_->slots[id.slot].dynamic || !std::isfinite(kilograms) || kilograms < 1 ||
        kilograms > 1e12)
        return Error::invalid;
    JPH::BodyLockWrite lock(impl_->physics.GetBodyLockInterface(), impl_->slots[id.slot].native);
    if (!lock.Succeeded())
        return Error::stale;
    auto &body = lock.GetBody();
    auto *motion = body.GetMotionProperties();
    const auto scale = (1.0F / static_cast<float>(kilograms)) / motion->GetInverseMass();
    if (!motion_fits(body, {.force = JPH::Vec3::sZero(), .torque = JPH::Vec3::sZero()}, scale))
        return Error::invalid;
    motion->ScaleToMass(static_cast<float>(kilograms));
    impl_->slots[id.slot].mass = kilograms;
    return std::monostate{};
}
Result<Tick> World::step() {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    const auto upcoming = next(impl_->frame.stamp.tick);
    if (const auto *error = std::get_if<Error>(&upcoming))
        return *error;
    // Large worlds admit the initial batch one body at a time. Balance both
    // layers before the first sweep rather than traversing the insertion tree.
    if (impl_->optimize_first_step) {
        impl_->physics.OptimizeBroadPhase();
        impl_->optimize_first_step = false;
    }
    impl_->started = true;
    if (impl_->physics.Update(1.0F / ticks_per_second, 1, &impl_->temporary, &impl_->jobs) !=
        JPH::EPhysicsUpdateError::None) {
        impl_->failed = true;
        return Error::capacity;
    }
    impl_->frame.stamp.tick = std::get<Tick>(upcoming);
    return impl_->frame.stamp.tick;
}
Result<coordinates::Frame> World::frame() const {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    return impl_->frame;
}
Result<coordinates::Frame> World::rebase(coordinates::FrameStamp expected,
                                         coordinates::Position origin) {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    const auto &source = impl_->frame;
    if (expected != source.stamp)
        return Error::stale;
    if (origin == source.origin)
        return Error::invalid;
    const auto epoch = next_generation(source.stamp.epoch);
    if (const auto *error = std::get_if<Error>(&epoch))
        return *error;
    auto target = source;
    target.stamp.epoch = std::get<std::uint64_t>(epoch);
    target.origin = origin;
    const auto moved_origin = coordinates::transform({.stamp = expected}, source, target);
    if (const auto *error = std::get_if<Error>(&moved_origin))
        return *error;
    const auto &delta = std::get<coordinates::Sample>(moved_origin).position_metres;

    // Preflight every live slot before mutating native state. Body identity,
    // velocities, accumulated forces and local constraint anchors stay native.
    auto &positions = impl_->positions;
    auto &bodies = impl_->physics.GetBodyInterface();
    for (std::size_t index = 0; index < impl_->slots.size(); ++index) {
        const auto &slot = impl_->slots[index];
        if (!slot.live)
            continue;
        const auto p = bodies.GetPosition(slot.native);
        auto &out = positions[index];
        out = {p.GetX() + delta[0], p.GetY() + delta[1], p.GetZ() + delta[2]};
        if (!position_fits(out))
            return Error::invalid;
    }
    for (std::size_t index = 0; index < impl_->slots.size(); ++index) {
        const auto &slot = impl_->slots[index];
        if (!slot.live)
            continue;
        const auto &p = positions[index];
        bodies.SetPosition(slot.native, {p[0], p[1], p[2]}, JPH::EActivation::DontActivate);
    }
    impl_->frame = target;
    return target;
}
Result<BodyState> World::state(BodyId id) const {
    if (!impl_->owns_thread())
        return Error::order;
    if (impl_->failed)
        return Error::closed;
    if (!impl_->valid(id))
        return Error::stale;
    const auto &slot = impl_->slots[id.slot];
    const auto &bodies = impl_->physics.GetBodyInterface();
    const auto p = bodies.GetPosition(slot.native);
    const auto q = bodies.GetRotation(slot.native);
    const auto v = bodies.GetLinearVelocity(slot.native);
    const auto w = bodies.GetAngularVelocity(slot.native);
    return BodyState{id,
                     impl_->frame.stamp.tick,
                     {p.GetX(), p.GetY(), p.GetZ()},
                     {q.GetX(), q.GetY(), q.GetZ(), q.GetW()},
                     {v.GetX(), v.GetY(), v.GetZ()},
                     {w.GetX(), w.GetY(), w.GetZ()},
                     slot.mass,
                     impl_->frame.stamp};
}
} // namespace ngen::physics
