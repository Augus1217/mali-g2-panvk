# Compiler profile

`driver.profdata` tells clang which parts of the driver run often. `build.sh` uses it, `build-linux.sh` uses `linux/driver.profdata`, and `PGO=off` ignores both. The files hold names of driver functions and branch counts, nothing of the applications. Functions changed since a profile was made are compiled without it, so a new one is only worth making after large changes to command recording.

To make one for Android:

1. Build with `PGO=generate BUILD_DIR=build-pgo ./build.sh <ndk>`. This driver is slow.
2. Run a game with it. Once it is past loading, `setprop debug.mesa.panvk.g2.pgo reset`; some minutes later, `setprop debug.mesa.panvk.g2.pgo write:<file the app may write>`.
3. Merge with the NDK's `llvm-profdata merge -sparse -weighted-input=8,<playing> -weighted-input=1,<loading> -o driver.profdata`. Without the weights the shader compiler, which only runs while loading, has most of the counts.

For Linux, build with `PGO=generate BUILD_DIR=build-linux-pgo ./build-linux.sh <ndk>`, run a game with `LLVM_PROFILE_FILE` set to the output file, and merge the same way into `linux/driver.profdata`. The file is written when the program exits.
