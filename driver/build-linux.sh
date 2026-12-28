#!/bin/sh
# Build the driver for desktop Linux (arm64, glibc, Wayland and X11) and package it for DroidDeck, whose Linux side
# (Steam, gamescope, the games) loads a glibc driver over the same /dev/mali0.
#
# usage: ./build-linux.sh [path-to-android-ndk]
#   Run ./build.sh first: its host tools are used, and with its libvulkan_panfrost.so the DroidDeck package has both
#   halves (DroidDeck takes no package with one). Only the compiler comes from the NDK.
#   SYSROOT points at a directory made by linux/sysroot.sh (default: build-linux-sysroot, made when missing).
#   BUILD_DIR overrides the build directory (default: build-linux), JOBS the number of compile jobs.
#   ANDROID_LIB, OUT and TAG: the Android driver, the output directory (default: dist) and a label for the packages.
#   OPT=0 builds for plain armv8-a. PGO=off ignores the profile (linux/driver.profdata, or the one in android/pgo),
#   PGO=generate builds a driver that counts what it executes (use another BUILD_DIR; see android/pgo/README.md).
set -eu

cd "$(dirname "$0")"

NDK="${1:-${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}}"
BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
if [ -z "$NDK" ] || [ ! -x "$BIN/clang" ]; then
   echo "error: pass the Android NDK path or set ANDROID_NDK_HOME" >&2
   exit 1
fi
HOSTBIN="$PWD/build-host/bin"
if [ ! -x "$HOSTBIN/panfrost_compile" ]; then
   echo "error: no host tools in build-host/bin; run ./build.sh first" >&2
   exit 1
fi

SYSROOT="${SYSROOT:-$PWD/build-linux-sysroot}"
[ -d "$SYSROOT" ] || sh linux/sysroot.sh "$SYSROOT"
BUILD="${BUILD_DIR:-build-linux}"
mkdir -p "$BUILD/host"

# meson insists on a scanner of the version of the libwayland it links; the output of a newer one works as well.
SCANNER=$(command -v wayland-scanner || echo "$SYSROOT/host/usr/bin/wayland-scanner")
WAYLAND=$(sed -n 's/^Version: *//p' "$SYSROOT/usr/lib/aarch64-linux-gnu/pkgconfig/wayland-client.pc")
cat > "$BUILD/host/wayland-scanner" <<EOF
#!/bin/sh
[ "\$1" = --version ] && { echo "wayland-scanner $WAYLAND" >&2; exit 0; }
exec '$SCANNER' "\$@"
EOF
chmod +x "$BUILD/host/wayland-scanner"
PATH="$PWD/$BUILD/host:$HOSTBIN:$PATH"
export PATH

TARGET="'--target=aarch64-linux-gnu', '--sysroot=$SYSROOT'"
LINK="$TARGET, '-fuse-ld=lld', '--rtlib=libgcc', '--unwindlib=libgcc'"
if [ "${PGO:-use}" = generate ]; then
   # The NDK has the runtime that writes the counters for Android only. It needs little of the C library: errno has
   # another name in glibc, and the messages to stderr go nowhere.
   RT="$PWD/$BUILD/host/libprofile.a"
   "$BIN/llvm-objcopy" --redefine-sym __errno=__errno_location --redefine-sym fprintf=g2_no_message \
      "$(find "$BIN/../lib" -name libclang_rt.profile-aarch64-android.a | head -n 1)" "$RT"
   printf 'char __sF[1024];\nint g2_no_message(void) { return 0; }\n' > "$BUILD/host/profile_glibc.c"
   "$BIN/clang" --target=aarch64-linux-gnu --sysroot="$SYSROOT" -fPIC -O1 -c "$BUILD/host/profile_glibc.c" \
      -o "$BUILD/host/profile_glibc.o"
   "$BIN/llvm-ar" r "$RT" "$BUILD/host/profile_glibc.o"
   LINK="$LINK, '-Wl,-u,__llvm_profile_runtime', '$RT'"
fi
cat > "$BUILD/cross.ini" <<EOF
[binaries]
c = ['$BIN/clang', $TARGET]
cpp = ['$BIN/clang++', $TARGET, '-stdlib=libstdc++']
ar = '$BIN/llvm-ar'
strip = '$BIN/llvm-strip'
pkg-config = 'pkg-config'

[properties]
sys_root = '$SYSROOT'
pkg_config_libdir = '$SYSROOT/usr/lib/aarch64-linux-gnu/pkgconfig:$SYSROOT/usr/share/pkgconfig'

[built-in options]
c_link_args = [$LINK]
cpp_link_args = [$LINK]

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF
cat > "$BUILD/native.ini" <<EOF
[binaries]
wayland-scanner = '$PWD/$BUILD/host/wayland-scanner'
mesa_clc = '$HOSTBIN/mesa_clc'
vtn_bindgen2 = '$HOSTBIN/vtn_bindgen2'
panfrost_compile = '$HOSTBIN/panfrost_compile'
EOF

# The same code generation as build.sh. The profile names functions, not a system, but the two record differently.
ARGS=
[ "${OPT:-1}" = 0 ] || ARGS="-march=armv8.6-a -mtune=cortex-x925"
PROFDATA="$PWD/linux/driver.profdata"
[ -f "$PROFDATA" ] || PROFDATA="$PWD/android/pgo/driver.profdata"
case "${PGO:-use}" in
off) ;;
generate) # -fprofile-generate, without the driver looking for a runtime of its own
   ARGS="$ARGS -Xclang -fprofile-instrument=llvm" ;;
*) [ ! -f "$PROFDATA" ] ||
   ARGS="$ARGS -fprofile-use=$PROFDATA -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled" ;;
esac

if [ ! -f "$BUILD/build.ninja" ]; then
   meson setup "$BUILD" --cross-file "$BUILD/cross.ini" --native-file "$BUILD/native.ini" \
      -Dbuildtype=debugoptimized -Db_ndebug=true -Dplatforms=wayland,x11 \
      -Dvulkan-drivers=panfrost -Dgallium-drivers= -Dvulkan-layers= -Dtools= -Dvideo-codecs= \
      -Dmesa-clc=system -Dprecomp-compiler=system \
      -Dllvm=disabled -Dlmsensors=disabled -Dperfetto=false -Dxmlconfig=disabled \
      -Dopengl=false -Dglx=disabled -Dgbm=disabled -Degl=disabled
fi
[ "${LSFG:-0}" = 1 ] && LSFG_OPT=true || LSFG_OPT=false # see build.sh
meson configure "$BUILD" -Dc_args="$ARGS" -Dcpp_args="$ARGS" -Dpanvk-g2-lsfg=$LSFG_OPT
ninja ${JOBS:+-j "$JOBS"} -C "$BUILD" src/panfrost/vulkan/libvulkan_panfrost.so

"$BIN/llvm-strip" -o "$BUILD/libvulkan_panfrost.so" "$BUILD/src/panfrost/vulkan/libvulkan_panfrost.so"
ANDROID_LIB="${ANDROID_LIB:-build-android/libvulkan_panfrost.so}"
if [ -f "$ANDROID_LIB" ]; then
   python3 linux/package.py "$BIN/llvm-readelf" "$BUILD/libvulkan_panfrost.so" "${OUT:-dist}" "${TAG:-}" "$ANDROID_LIB"
else
   python3 linux/package.py "$BIN/llvm-readelf" "$BUILD/libvulkan_panfrost.so" "${OUT:-dist}" "${TAG:-}"
fi
