#include "Haruka/Core/Application.h"
#include "Haruka/Core/GameInterface.h"
#include <filesystem>
#include "Haruka/Core/Platform.h"   // last: windows.h on Windows

extern "C" Haruka::Core::GameInterface* getGameInterface();

int main(int argc, char** argv) {
    auto exeDir = Haruka::Platform::executablePath().parent_path();   // /proc/self/exe or GetModuleFileNameW
    std::filesystem::current_path(exeDir);

    Haruka::Core::Application app;
    // `--debug-client [host[:port]]`: el clúster DGS como cajas y puntos, sin juego (Network/DebugClient.h).
    if (app.runDebugClientIfRequested(argc, argv)) return 0;
    app.setGameInterface(getGameInterface());
    app.run("scenes/main.scene");
    return 0;
}
