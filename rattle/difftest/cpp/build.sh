#!/bin/bash
# Builds the C++ side of the differential tests and benchmarks from this repository's history, where the C++ library
# was last whole, into OUT:
#
#   rattle/difftest/cpp/build.sh OUT
#
# OUT/server_cpp, OUT/client_cpp, OUT/replay_cpp and OUT/replay_traced_cpp are the drivers for difftest/run.py and
# difftest/replay/run.py, and OUT/build/benchmarks/ has the C++ benchmarks for bench/compare*.py. The server and
# client drivers are built from the library with server_fixes.patch and fixes.patch, which mend the C++ bugs that their
# difftests would otherwise trip on, and give it the fields of packets that differ on purpose (rattle/README.md has both). These two and replay_traced_cpp have tracing compiled
# in, and print traced events only when given `trace`.
set -euo pipefail

CPP_COMMIT=5bddfeb
OUT=$(realpath -m "${1:?usage: build.sh OUT}")
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(git -C "$HERE" rev-parse --show-toplevel)
DIFFTEST=$(dirname "$HERE")
JOBS=$(nproc)

mkdir -p "$OUT"
if [ ! -d "$OUT/library" ]; then
    mkdir -p "$OUT/library"
    git -C "$REPO" archive "$CPP_COMMIT" | tar -x -C "$OUT/library"
fi
patched_copy() {
    local name=$1 fixes=$2
    if [ ! -d "$OUT/$name" ]; then
        cp -r "$OUT/library" "$OUT/$name"
        patch -s -d "$OUT/$name" -p1 < "$HERE/$fixes"
    fi
}
patched_copy fixed fixes.patch
patched_copy server_fixed server_fixes.patch

# The library, its pinned dependencies and its benchmarks, as the project's own CMake builds them.
cmake -S "$OUT/library" -B "$OUT/build" -DCMAKE_BUILD_TYPE=RelWithDebInfo -DASHIATO_SYNC_BUILD_BENCHMARKS=ON \
    -DBUILD_TESTING=OFF > "$OUT/cmake.log"
cmake --build "$OUT/build" -j "$JOBS" > "$OUT/build.log"

B=$OUT/build
DEPS="-I $B/_deps/ashiato-src/include -I $B/_deps/google_benchmark-src/include -isystem $B/_deps/spdlog-src/include"
COMMON="-std=c++17 -O1 -g -DASHIATO_SYNC_BASELINE_FRAME_DELTA_BITS=5 -DSPDLOG_COMPILED_LIB"
LIBS="$B/src/libashiato_sync.a $B/_deps/ashiato-build/libashiato.a $B/_deps/spdlog-build/libspdlog.a"
LIBS="$LIBS $B/_deps/google_benchmark-build/src/libbenchmark.a -lpthread"

c++ $COMMON -I "$OUT/library/include" -I "$OUT/library/benchmarks" $DEPS "$DIFFTEST/replay/cpp/driver.cpp" $LIBS \
    -o "$OUT/replay_cpp"

# Compiles a library whole, with the tracing that the CMake build leaves out, into OUT/NAME-obj.
TRACED="$COMMON -DASHIATO_SYNC_ENABLE_TRACING -DASHIATO_SYNC_TRACE_COMPONENT_DATA -DASHIATO_SYNC_TRACE_PACKET_LOGS"
TRACED="$TRACED -DASHIATO_ENABLE_SERIALIZATION_TRACING=1 $DEPS"
compile_traced() {
    local name=$1
    mkdir -p "$OUT/$name-obj"
    find "$OUT/$name/src" "$B/_deps/ashiato-src/src" -name '*.cpp' ! -name profiling.cpp ! -name '*.test.cpp' |
        while read -r source; do echo "$source $OUT/$name-obj/$(echo "${source#$OUT/}" | tr / _).o"; done |
        xargs -P "$JOBS" -L 1 sh -c 'c++ '"$TRACED -I $OUT/$name/include -I $OUT/$name/src"' -c "$0" -o "$1"'
}

compile_traced fixed
c++ $TRACED -I "$OUT/fixed/include" "$DIFFTEST/client/cpp/driver.cpp" "$OUT"/fixed-obj/*.o \
    "$B/_deps/spdlog-build/libspdlog.a" -lpthread -o "$OUT/client_cpp"

compile_traced server_fixed
c++ $TRACED -I "$OUT/server_fixed/include" -I "$OUT/server_fixed/benchmarks" "$DIFFTEST/server/cpp/driver.cpp" \
    "$OUT"/server_fixed-obj/*.o \
    "$B/_deps/spdlog-build/libspdlog.a" "$B/_deps/google_benchmark-build/src/libbenchmark.a" -lpthread -o "$OUT/server_cpp"

# Records like replay_cpp, and with `trace` prints the events of the payloads that it writes.
compile_traced library
c++ $TRACED -I "$OUT/library/include" -I "$OUT/library/benchmarks" "$DIFFTEST/replay/cpp/driver.cpp" \
    "$OUT"/library-obj/*.o "$B/_deps/spdlog-build/libspdlog.a" "$B/_deps/google_benchmark-build/src/libbenchmark.a" \
    -lpthread -o "$OUT/replay_traced_cpp"

echo "built $OUT/server_cpp, $OUT/client_cpp, $OUT/replay_cpp, $OUT/replay_traced_cpp and $OUT/build/benchmarks"
