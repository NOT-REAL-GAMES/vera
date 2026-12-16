#!/usr/bin/env bash
# Cross-compile and link the real project targets on a Linux host. The generated
# import archives check symbol references. Use vendor DLLs on Windows for runtime tests.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/build-windows"
sdk="$root/.deps/mingw-x64"
triplet=x86_64-w64-mingw32
slang=${SLANGC:-$(command -v slangc || true)}
if [[ ! -x "$slang" ]]; then
    echo "Set SLANGC to a native Slang compiler or put slangc on PATH" >&2
    exit 1
fi
for program in cmake ninja python3 pkg-config nm "$triplet-gcc-posix" "$triplet-g++-posix" "$triplet-dlltool"; do
    command -v "$program" >/dev/null || { echo "Missing $program" >&2; exit 1; }
done
pkg-config --exists vulkan glm sdl3
mkdir -p "$sdk/include" "$sdk/lib"
# Limit the target include search to platform-neutral headers, keeping host
# libc and STL headers out of the target compiler's include path.
for header in vulkan vk_video glm SDL3; do
    case "$header" in
        glm) package=glm ;;
        SDL3) package=sdl3 ;;
        *) package=vulkan ;;
    esac
    path="$(pkg-config --variable=includedir "$package")/$header"
    test -d "$path"
    ln -sfnT "$path" "$sdk/include/$header"
done
# No binaries are downloaded or executed. Both libraries expose C symbols
# with the same spelling on x64 Linux and Windows for the APIs used here.
make_import_archive() {
    local package="$1" library="$2" prefix="$3" dll="$4"
    local symbols="$sdk/lib/$dll.def"
    printf 'LIBRARY %s.dll\nEXPORTS\n' "$dll" > "$symbols"
    nm -D --defined-only "$(pkg-config --variable=libdir "$package")/$library" |
        awk -v prefix="$prefix" '$2=="T" && $3 ~ prefix { sub(/@.*/, "", $3); print $3 }' >> "$symbols"
    "$triplet-dlltool" --input-def "$symbols" --output-lib "$sdk/lib/lib$dll.dll.a"
}
make_import_archive vulkan libvulkan.so '^vk[A-Z]' vulkan-1
make_import_archive sdl3 libSDL3.so '^SDL_' SDL3
cat > "$sdk/glmConfig.cmake" <<'CMAKE'
add_library(glm::glm INTERFACE IMPORTED)
set_property(TARGET glm::glm PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/include")
CMAKE
cat > "$sdk/SDL3Config.cmake" <<'CMAKE'
add_library(SDL3::SDL3 UNKNOWN IMPORTED)
set_target_properties(SDL3::SDL3 PROPERTIES
    IMPORTED_LOCATION "${CMAKE_CURRENT_LIST_DIR}/lib/libSDL3.dll.a"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/include")
CMAKE
cmake -S "$root" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=AMD64 \
    -DCMAKE_C_COMPILER="$triplet-gcc-posix" -DCMAKE_CXX_COMPILER="$triplet-g++-posix" \
    -DCMAKE_FIND_ROOT_PATH="$sdk" -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER \
    -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY \
    -DVulkan_INCLUDE_DIR="$sdk/include" -DVulkan_LIBRARY="$sdk/lib/libvulkan-1.dll.a" \
    -Dglm_DIR="$sdk" -DSDL3_DIR="$sdk" -DCMAKE_DISABLE_FIND_PACKAGE_ZLIB=ON \
    -DSLANGC="$slang" -DPython3_EXECUTABLE="$(command -v python3)" \
    -DBUILD_TESTING=ON -DVERA_VIEWER=ON
cmake --build "$out" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-6}"
file "$out"/*.dll "$out"/*.exe
