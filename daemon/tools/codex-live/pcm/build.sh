#!/bin/sh
# macOS arm64 host. All downloads, caches and build outputs stay in PCM_WORKDIR.
set -eu
umask 077
cd "$(dirname "$0")"
repo=$PWD
work=${PCM_WORKDIR:-"$repo/.build"}
ndk=${ANDROID_NDK_HOME:-"$HOME/Library/Android/sdk/ndk/28.2.13676358"}
target=${1:-darwin}
case "$target" in darwin|linux|android|all) ;; *) echo "Use darwin, linux, android or all" >&2; exit 64;; esac
[ "$(uname -sm)" = "Darwin arm64" ] || { echo "Requires macOS arm64 host" >&2; exit 1; }
mkdir -p "$work"
work=$(cd "$work" && pwd)
case "$work" in *" "*) echo "Select PCM_WORKDIR without spaces for CGO flags" >&2; exit 1;; esac
tools="$work/tools"
out="${PCM_OUT:-$work/bin}"
mkdir -p "$tools" "$out" "$work/home" "$work/tmp"
export HOME="$work/home" GOPATH="$work/go" GOMODCACHE="$work/cache/mod" GOCACHE="$work/cache/build"
export GOENV=off GOTELEMETRY=off GOWORK=off TMPDIR="$work/tmp" GOTOOLCHAIN=local
export ZIG_GLOBAL_CACHE_DIR="$work/cache/zig" ZIG_LOCAL_CACHE_DIR="$work/cache/zig-local"
export PATH="$tools/go/bin:$tools/zig:$PATH" GOMAXPROCS="${GOMAXPROCS:-4}"
export CGO_ENABLED=1 GOARCH=arm64
unset SDKROOT MACOSX_DEPLOYMENT_TARGET
if [ "${PCM_OFFLINE:-0}" = 1 ]; then export GOPROXY=off; fi

fetch() {
    archive="$tools/$1"
    if [ ! -f "$archive" ]; then
        [ "${PCM_OFFLINE:-0}" = 0 ] || { echo "Missing cached archive: $1" >&2; exit 1; }
        curl -q -fsSL --retry 2 --max-time 180 "$2" -o "$archive.part"
        mv "$archive.part" "$archive"
    fi
    printf '%s  %s\n' "$3" "$archive" | shasum -a 256 -c -
}
fetch go.tar.gz https://go.dev/dl/go1.27.5.darwin-arm64.tar.gz fc3e42ad253316ca380b8c79650e5949a2070035240bcba14020400eef19d2b0
fetch opus.tar.gz https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz 6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
if [ ! -x "$tools/go/bin/go" ]; then tar -C "$tools" -xzf "$tools/go.tar.gz"; fi
if [ ! -f "$tools/opus/CMakeLists.txt" ]; then
    mkdir -p "$tools/opus"
    tar -C "$tools/opus" --strip-components=1 -xf "$tools/opus.tar.gz"
fi
go version
go mod download
go mod verify
cp "$tools/opus/COPYING" "$out/OPUS-COPYING"

make_target() (
    platform=$1
    build="$work/build/$1"
    flags="-s -w"
    set -- -G Ninja -S "$tools/opus" -B "$build" -DCMAKE_BUILD_TYPE=Release \
       -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DOPUS_BUILD_TESTING=OFF \
       -DOPUS_BUILD_PROGRAMS=OFF -DOPUS_BUILD_SHARED_LIBRARY=OFF
    case "$platform" in
      darwin)
        export CC=/usr/bin/clang SDKROOT="$(/usr/bin/xcrun --show-sdk-path)"
        ;;
      android)
        export CC="$ndk/toolchains/llvm/prebuilt/darwin-x86_64/bin/aarch64-linux-android28-clang"
        [ -x "$CC" ] || { echo "Set ANDROID_NDK_HOME to an installed NDK" >&2; exit 1; }
        set -- "$@" -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
            -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-28
        ;;
      linux)
        fetch zig.tar.xz https://ziglang.org/download/0.15.2/zig-aarch64-macos-0.15.2.tar.xz 3cc2bab367e185cdfb27501c4b30b1b0653c28d9f73df8dc91488e66ece5fa6b
        if [ ! -x "$tools/zig/zig" ]; then
            mkdir -p "$tools/zig"
            tar -C "$tools/zig" --strip-components=1 -xf "$tools/zig.tar.xz"
        fi
        printf '%s\n' '#!/bin/sh' 'exec zig cc -target aarch64-linux-musl -mcpu=baseline "$@"' > "$tools/zigcc"
        printf '%s\n' '#!/bin/sh' 'exec zig ar "$@"' > "$tools/zigar"
        printf '%s\n' '#!/bin/sh' 'exec zig ranlib "$@"' > "$tools/zigranlib"
        chmod +x "$tools/zigcc" "$tools/zigar" "$tools/zigranlib"
        export CC="$tools/zigcc"
        set -- "$@" -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
            -DCMAKE_AR="$tools/zigar" -DCMAKE_RANLIB="$tools/zigranlib" -DCMAKE_C_COMPILER="$CC"
        flags="$flags -linkmode=external -extldflags=-static"
        ;;
    esac
    cmake "$@"
    cmake --build "$build" --target opus --parallel "$GOMAXPROCS"
    export GOOS="$platform" CGO_CFLAGS="-O2 -I$tools/opus/include" CGO_LDFLAGS="-L$build"
    binary="$out/rt-pcm-$platform-arm64"
    go build -buildvcs=false -mod=readonly -trimpath -ldflags="$flags" -o "$binary" .
    file "$binary"
    shasum -a 256 "$binary"
    if [ "$platform" = darwin ] && [ "${PCM_TEST:-1}" = 1 ]; then
        go test -buildvcs=false -mod=readonly -trimpath -count=1 ./...
        python3 loopback.py "$binary"
        python3 loopback.py "$binary" --jitter
    fi
)
if [ "$target" = all ]; then
    make_target darwin
    make_target android
    make_target linux
else
    make_target "$target"
fi
