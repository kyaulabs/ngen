#include "client/prediction/fighter.hpp"

namespace ngen::client {
Result<std::monostate> FighterView::preload(const net::pilot::Snapshot &ack,
                                            const flight::Snapshot &carrier,
                                            const std::optional<flight::Snapshot> &fighter) {
    // The host supplies a complete subscription from one owner barrier. A switch
    // or recall can advance the lease several times without advancing the tick.
    if (!carrier_ || !fighter_ || carrier_ == fighter_ || !ack.lease.authority ||
        !ack.lease.version || (ack.lease.vessel != carrier_ && ack.lease.vessel != fighter_))
        return Error::invalid;
    if (lease_.authority &&
        (ack.lease.authority != lease_.authority || ack.tick < tick_ ||
         ack.lease.version < lease_.version ||
         (ack.lease.version == lease_.version && (ack.lease != lease_ || ack.tick == tick_))))
        return Error::stale;
    const auto stamp = carrier.frame.stamp;
    if (carrier.tick != ack.tick || stamp.id != ack.frame || stamp.epoch != ack.frame_epoch ||
        (fighter && (fighter->frame.stamp != stamp || fighter->body.id == carrier.body.id ||
                     fighter->body.id.world != carrier.body.id.world)))
        return Error::stale;
    const auto *controlled = &carrier;
    if (ack.lease.vessel == fighter_) {
        if (!fighter)
            return Error::stale;
        controlled = &*fighter;
    }
    if (controlled->body.position_metres != ack.position_metres ||
        controlled->body.rotation_xyzw != ack.rotation_xyzw)
        return Error::stale;
    const auto sample = [](flight::Snapshot pose, float radius) -> Result<flight::CameraFrame> {
        // Direct-mode mounts are translation invariant. Sample at the hull's
        // centre, then restore the domain translation in double precision. A
        // coasting neighbour may be well beyond the camera's local envelope.
        const auto position = pose.body.position_metres;
        if (pose.mode != flight::Mode::direct || !net::pilot::fits_native_position(position))
            return Error::invalid;
        pose.body.position_metres = {};
        const auto rig = std::get<flight::CameraRig>(flight::CameraRig::create(radius));
        auto sampled = rig.sample({pose, pose}, 1);
        if (auto *frame = std::get_if<flight::CameraFrame>(&sampled)) {
            frame->ship.position_metres = position;
            for (std::size_t axis = 0; axis < position.size(); ++axis)
                frame->camera.position_metres[axis] += position[axis];
        }
        return sampled;
    };
    const auto home = sample(carrier, 27);
    if (const auto *error = std::get_if<Error>(&home))
        return *error;
    std::optional<flight::CameraFrame> remote;
    if (fighter) {
        const auto frame = sample(*fighter, 3);
        if (const auto *error = std::get_if<Error>(&frame))
            return *error;
        remote = std::get<flight::CameraFrame>(frame);
    }
    home_ = std::get<flight::CameraFrame>(home);
    remote_ = remote;
    tick_ = ack.tick;
    lease_ = ack.lease;
    return std::monostate{};
}

std::optional<flight::CameraFrame> FighterView::preview(std::uint64_t vessel) const {
    if (vessel == carrier_)
        return home_;
    if (vessel == fighter_)
        return remote_;
    return {};
}
} // namespace ngen::client
