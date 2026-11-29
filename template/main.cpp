#include "Haruka/Core/Application.h"
#include "Haruka/Core/GameInterface.h"
#include <filesystem>

extern "C" Haruka::Core::GameInterface* getGameInterface();

int main(int argc, char** argv) {
    auto exeDir = std::filesystem::read_symlink("/proc/self/exe").parent_path();
    std::filesystem::current_path(exeDir);

    Application app;
    // `--debug-client [host[:port]]`: el clúster DGS como cajas y puntos, sin juego (Network/DebugClient.h).
    if (app.runDebugClientIfRequested(argc, argv)) return 0;
    app.setGameInterface(getGameInterface());
    app.run("scenes/main.scene");
    return 0;
}
