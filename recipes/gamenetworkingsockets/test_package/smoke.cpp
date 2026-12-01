#include <steam/steamnetworkingsockets.h>

int main() {
    SteamNetworkingErrMsg error{};
    if (!GameNetworkingSockets_Init(nullptr, error))
        return 1;
    const bool available = SteamNetworkingSockets() != nullptr;
    GameNetworkingSockets_Kill();
    return available ? 0 : 1;
}
