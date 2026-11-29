// haruka_debug_client — the engine's --debug-client WITHOUT a game: the DGS cluster as boxes and points
// (Network/DebugClient.h). Same as `<any game> --debug-client`, for when there is no game at hand.
//   haruka_debug_client [host[:port]]      env: DGS_OBSERVE_TOKEN, DGS_UDP_KEY, DGS_CHUNK_SIZE
#include "Haruka/Core/Application.h"

#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::vector<char*> args{ argv[0], const_cast<char*>("--debug-client") };
    for (int i = 1; i < argc; ++i) args.push_back(argv[i]);
    Haruka::Core::Application app;
    return app.runDebugClientIfRequested((int)args.size(), args.data()) ? 0 : 1;
}
