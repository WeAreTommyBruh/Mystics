# Source this before building (build.sh does). Clears a couple of environment variables that can
# point the project's own compiler probe (ps2-native-recomp/scripts/cxx.sh) at a broken compiler,
# and self-heals the one specific case seen in this project's own sandbox: a `clang` on PATH whose
# own bundled config file (clang.cfg) forces an old sysroot lacking <format>, where passing
# `--no-default-config` and letting it fall onto the system's own libstdc++ instead fixes it. Does
# nothing beyond that: a plain working clang on PATH (the common case) is left alone, and cxx.sh's
# own search (candidates on PATH, trying "" then -stdlib=libc++) runs exactly as it normally would.
L2_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
unset LDFLAGS CFLAGS CPPFLAGS

probe=$(mktemp -d)
cat > "$probe/t.cpp" << 'PROBE'
#include <format>
typedef int v4i __attribute__((vector_size(16)));
int main() {
    v4i a = {1, 2, 3, 4};
    return __builtin_reduce_or(__builtin_elementwise_min(a, a)) != 7 || std::format("{}", 1).size() != 1;
}
PROBE
works() { "$1" -std=c++20 "$probe/t.cpp" -o "$probe/t" 2> /dev/null; }

# An already-set CXX is only left alone if it actually works: this machine's shells start with
# CXX/CC pre-set to a broken compiler (see below), so "already set" alone can't mean "intentional
# and fine" the way it would on a plain machine.
if [ -n "${CXX:-}" ] && works "${CXX:-}"; then
    :
else
    found=""
    for cxx in $(compgen -c clang++- 2> /dev/null | grep -E '^clang\+\+-[0-9]+$' | sort -t- -k2 -rn | uniq) clang++; do
        cxx_path=$(command -v "$cxx" 2> /dev/null) || continue
        # the matching clang binary beside it: clang++-18 -> clang-18, clang++ -> clang
        cc_path="$(dirname "$cxx_path")/$(basename "$cxx_path" | sed 's/^clang++/clang/')"
        [ -x "$cc_path" ] || cc_path="$cxx_path"
        if "$cxx_path" -std=c++20 "$probe/t.cpp" -o "$probe/t" 2> /dev/null; then
            found="$cxx_path"; found_cc="$cc_path"
            break
        fi
        # exactly the sandbox case above: the plain compiler fails its own bundled config, but
        # works once that config (and the old sysroot it points at) is skipped
        if "$cxx_path" --no-default-config -std=c++20 "$probe/t.cpp" -o "$probe/t" 2> /dev/null; then
            mkdir -p "$L2_ROOT/deps/bin"
            printf '#!/bin/sh\nexec "%s" --no-default-config "$@"\n' "$cxx_path" > "$L2_ROOT/deps/bin/clang++"
            printf '#!/bin/sh\nexec "%s" --no-default-config "$@"\n' "$cc_path" > "$L2_ROOT/deps/bin/clang"
            chmod +x "$L2_ROOT/deps/bin/clang" "$L2_ROOT/deps/bin/clang++"
            found="$L2_ROOT/deps/bin/clang++"; found_cc="$L2_ROOT/deps/bin/clang"
            break
        fi
    done
    [ -z "$found" ] || export CC="$found_cc" CXX="$found"
fi
rm -rf "$probe"

export CMAKE_PREFIX_PATH="$L2_ROOT/deps/sdl2${CMAKE_PREFIX_PATH:+:$CMAKE_PREFIX_PATH}"
export LD_LIBRARY_PATH="$L2_ROOT/deps/sdl2/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
# ps2-native-recomp's setup.sh (v0.1.0) checks SDL2 through sdl2-config: the local copy's. Added even before build.sh has built it
# (the first build needs it later in the same run). Not `[ -x ... ] && export`: as the last line that makes sourcing this file fail,
# and build.sh (set -e) then ended without a word.
export PATH="$L2_ROOT/deps/sdl2/bin:$PATH"
