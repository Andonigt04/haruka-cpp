# ================================================================================================
# Toolchain: Windows x64 programs built ON LINUX with MinGW-w64 (`export.sh windows` of any game uses it).
# The container with the compiler is cmake/mingw64.Containerfile. Building on Windows itself uses MSVC instead.
#
# What runs WHILE building cannot be a Windows program here: the shader compiler and mapc are taken from a Linux
# build of the same game (HARUKA_HOST_GLSLANG, HARUKA_HOST_MAPC).
# ================================================================================================
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR x86_64)
set(CMAKE_C_COMPILER   x86_64-w64-mingw32-gcc)
set(CMAKE_CXX_COMPILER x86_64-w64-mingw32-g++)
set(CMAKE_RC_COMPILER  x86_64-w64-mingw32-windres)
set(CMAKE_FIND_ROOT_PATH /usr/x86_64-w64-mingw32/sys-root/mingw)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# OpenSSL configures itself and reads its tools from here: without this it takes the Linux ones.
set(ENV{CC} ${CMAKE_C_COMPILER})
set(ENV{RC} ${CMAKE_RC_COMPILER})
set(ENV{AR} x86_64-w64-mingw32-ar)
set(ENV{RANLIB} x86_64-w64-mingw32-ranlib)
