# Source this before building: gives the PS2-Native-Recomp scripts a clang with <format>
# (clang 22 against the system libstdc++ 14) and a locally built SDL2, without sudo.
L2_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
unset LDFLAGS CFLAGS CPPFLAGS
export CC="$L2_ROOT/deps/bin/clang" CXX="$L2_ROOT/deps/bin/clang++"
export CMAKE_PREFIX_PATH="$L2_ROOT/deps/sdl2${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
export LD_LIBRARY_PATH="$L2_ROOT/deps/sdl2/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
