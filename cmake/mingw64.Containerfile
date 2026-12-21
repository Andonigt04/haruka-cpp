# The compiler for Windows, for Linux (see cmake/mingw64.cmake). `export.sh windows` builds and uses it by itself.
FROM registry.fedoraproject.org/fedora:45
RUN dnf install -y --setopt=install_weak_deps=False \
        mingw64-gcc-c++ mingw64-winpthreads mingw64-vulkan-headers mingw64-vulkan-loader mingw32-nsis \
        cmake ninja-build make git patch python3 gcc-c++ perl perl-FindBin perl-IPC-Cmd perl-Time-Piece \
    && ln -s make /usr/bin/mingw32-make && dnf clean all      # the name OpenSSL's build asks for
