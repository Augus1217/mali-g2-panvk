# PanVK for Mali-G2

[简体中文](README.zh-CN.md) · [Changelog](CHANGELOG.md) · [Settings](docs/settings.md)

A Vulkan driver for Arm Mali-G2-Ultra-NX (Valhall v15) on stock Android and on DroidDeck's Linux runtime. It is Mesa's PanVK running on the kernel driver the device already has (kbase, `/dev/mali0`), so it needs no root and leaves the system driver in place.

It is based on [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk), the port of PanVK to kbase, and on [Mesa](https://gitlab.freedesktop.org/mesa/mesa).

## Status

Experimental. Tested only on a Xiaomi tablet with XRing O3. Older Mali GPUs are not supported by this project.

| | Requirement |
| --- | --- |
| CPU | Armv8.6-A, 64-bit |
| Android | 12 (API 31) or later |
| Linux runtime | glibc 2.38 or later |

PanVK is not a conformant Vulkan implementation on this GPU. Keep a driver that works for you at hand.

## Install

Download one ZIP from [Releases](../../releases).

| Use | ZIP | Steps |
| --- | --- | --- |
| Android app with a Vulkan driver picker | `PanVK-Mali-G2-Preview1-Android.zip` | Import it in the app's GPU driver settings, select it, restart the app. |
| DroidDeck 0.9.0 | `PanVK-Mali-G2-Preview1-Pair.zip` | More → Components → GPU drivers → Mix and match → Import .zip. |

In DroidDeck, choose Preview 1 as the Linux runtime driver and leave the Android display driver as imported (Auto). Tapping Auto again can clear the runtime driver and turn MaliBridge back on. Keep MaliBridge and Venus off, then restart the session.

To go back, select your previous driver in the same place and restart the app or session. In DroidDeck, also restore your MaliBridge and Venus settings.

If a game gets slower, try turning [early depth testing](docs/settings.md) off.

## Build

On Linux or WSL, with Android NDK r29:

```sh
cd driver
./build.sh /path/to/android-ndk          # Android
./build-linux.sh /path/to/android-ndk    # Linux and DroidDeck, after build.sh
```

The ZIPs are in `driver/dist/`. See [Building the driver](driver/README.md) for the tools and options.

## License

MIT, see [LICENSE](LICENSE). Some files are under other licenses, listed in [THIRD_PARTY_NOTICES.md](driver/THIRD_PARTY_NOTICES.md).

`driver/src/panfrost/vulkan/lsfg` is GPL-3.0-or-later. It is off by default and not in the released ZIPs. A driver built with `LSFG=1` is GPL-3.0-or-later as a whole.

The code was written with heavy use of AI tools. This project is not affiliated with Arm, Xiaomi, Google, DroidDeck or the Mesa project.
