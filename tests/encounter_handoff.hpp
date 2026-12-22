#pragma once
#include "sdk_consumer/local_process.hpp"
#include "server/checkpoint_digest.hpp"
#include "server/encounter_authority.hpp"

namespace ngen::test::loopback {
// Only the stopped server holds the other end of this private socket. Require
// both packets before storage; neither a digest nor EOF proves a complete cut.
inline server::EncounterAuthority::Cut receive_handoff(int channel) {
    using Authority = server::EncounterAuthority;
    Authority::Cut cut;
    cut.digest = receive_value<Authority::Digest>(channel, 12s);
    cut.bytes = receive_value<Authority::Checkpoint>(channel);
    Authority::Digest digest{};
    check(server::detail::checksum(cut.bytes, digest) && digest == cut.digest,
          "invalid checkpoint handoff");
    return cut;
}
} // namespace ngen::test::loopback
