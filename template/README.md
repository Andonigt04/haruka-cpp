# A Haruka game project

A game on the Haruka engine. `scripts/` holds the game code, `scenes/` and `assets/` its data.
`CMakeLists.txt` builds two things from the same scripts:

- **`<Name>` executable**: the standalone game.
- **`<Name>` DLL / `lib<Name>.so`**: the library the editor loads for Play Mode.

The engine is the local one the editor uses (`HARUKA_ENGINE_LOCAL`) or, if that is empty, the one on GitHub (`BRANCH_NAME`).

## Build and run

The same on Linux and Windows. The toolchain and libraries are the engine's; see
[Requirements](https://github.com/Andonigt04/haruka-cpp#requirements) (Linux: GCC 16+ and the window/audio system headers; Windows: Visual Studio 2022, run from the "x64 Native
Tools Command Prompt for VS 2022"; the libraries themselves are downloaded and built by the engine's CMake). From the editor, Play / Compile does this for you.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build --config RelWithDebInfo --parallel
build/bin/<Name>                                          # Windows: build\bin\<Name>.exe
```

The engine library sits next to the executable: `libHarukaEngine.so` on Linux, or `HarukaEngine.dll`
and the package DLLs on Windows. On Linux, `./build.sh` is the same build with the editor's arguments.

## Export and package

From the editor, use the *Game Export* panel. Without it:

```bash
./export.sh [out_dir] [installer] [RelWithDebInfo]     # Linux
export.bat  [out_dir] [installer] [RelWithDebInfo]     # Windows
```

Both run the same steps:

```bash
cmake -S . -B build-export -DRELEASE=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-export --config Release --parallel
cmake --install build-export --config Release --prefix export
cpack --config build-export/CPackConfig.cmake -C Release -B export-installer   # with "installer"
```

`build-export` is separate from the dev tree `build`, so exporting does not change the build you play.

| | Linux | Windows |
|---|---|---|
| `export/` (ready to run or zip) | `<Name>`, `libHarukaEngine.so`, `assets/` with the shaders, `scenes/` | `<Name>.exe`, `<Name>.dll`, `HarukaEngine.dll`, `SDL3.dll` and `OpenAL32.dll`, the VC++ runtime, `assets\` with the shaders, `scenes\` |
| `export-installer/` | `<Name>-<ver>-<arch>.tar.gz` | `<Name>-<ver>-setup.exe` (NSIS 3 on the build machine): shortcuts, an uninstaller, no redistributable needed |

To set the name, version, vendor or an `.ico` icon, edit the `haruka_game_installer(...)` line at the
end of `CMakeLists.txt`. See [Packaging](https://github.com/Andonigt04/haruka-cpp#packaging) in the
engine README.
