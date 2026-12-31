# 编译驱动

[English](README.md)

两种编译都在 Linux 上进行（WSL 也可以），用 Android NDK 交叉编译到 arm64。

## 需要的工具

| 工具 | 版本 |
| --- | --- |
| Android NDK | r29 |
| Meson | 1.4.0 及以上 |
| Python | 3.10 及以上，带 `mako`、`packaging`、`pyyaml` |
| glslangValidator | 12.2 及以上 |
| LLVM、clang、libclc、SPIR-V LLVM translator | 主版本号要相同 |
| Ninja、pkg-config | 较新的版本即可 |

Ubuntu 上这样装，`21` 换成你的系统里有的 LLVM 版本：

```sh
sudo apt install meson ninja-build glslang-tools pkg-config python3-mako python3-packaging \
    python3-yaml llvm-21-dev libclang-21-dev clang-21 libclc-21-dev libllvmspirvlib-21-dev
```

第一次配置会下载 libdrm、zlib 和 Expat，需要联网。

## Android

```sh
./build.sh /path/to/android-ndk
```

脚本先在 `build-host/` 编译几个本机工具，再在 `build-android/` 编译驱动，最后把含 `libvulkan_panfrost.so`、`meta.json` 和 `NOTICE.txt` 的 ZIP 写到 `dist/`。

驱动通过设备的 gralloc（IMapper 4.0）查询缓冲区布局，没有这个接口时自己解析 Arm 和联发科的缓冲区句柄。用到的 Android 平台头文件在 `android/gralloc/include`，链接用的库是编译时生成的空壳。有些应用不让驱动看到平台库，这时要用 `GRALLOC=0` 编译。

## Linux 和 DroidDeck

```sh
./build-linux.sh /path/to/android-ndk
```

先跑 `build.sh`。这个脚本用 `apt-get` 和 `dpkg-deb` 把 Ubuntu 24.04 的 arm64 库下载到 `build-linux-sysroot/`，不会安装到系统里，也不需要 root。`dist/` 里会多出两个 ZIP：单独的 Linux 驱动，以及 DroidDeck 导入用的 Android/Linux 合包。

## 选项

用环境变量传给脚本。

| 名称 | 作用 |
| --- | --- |
| `BUILD_DIR` | 换一个编译目录。 |
| `OPT=0` | 按 Armv8-A 编译，默认是 Armv8.6-A。 |
| `PGO=off` | 不用 [profile](android/pgo/README.md)。 |
| `GRALLOC=0` | 只用于 `build.sh`：去掉 IMapper 4.0 代码。 |
| `FRAYXEL=0` | 去掉 [Frayxel](src/panfrost/vulkan/frayxel/LICENSE) 2× 补帧。`build.sh` 默认编入此功能（`FRAYXEL=1`）。要启用它，在 O3 驱动助手中选择 **Frayxel 2×**，或设置 `PANVK_G2_FRAMEGEN=6`，然后重启游戏。 |
| `LSFG=1` | 只用于 `build.sh`：编入 [LSFG](src/panfrost/vulkan/lsfg/LICENSE.md) 补帧。这样编出的驱动整体按 GPL-3.0-or-later 授权。 |
| `JOBS` | 只用于 `build-linux.sh`：编译任务数。 |

## 驱动无法启动时

| 名称 | 作用 |
| --- | --- |
| `PANVK_DEBUG=startup` | 在日志里写明设备创建失败的原因。 |
| `MESA_LOG=file` | 把日志写到文件。 |
