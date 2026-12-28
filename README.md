# PanVK for Mali-G2

[简体中文](README.zh-CN.md) · [Changelog](CHANGELOG.md) · [Settings](docs/settings.md)

A Vulkan driver for Arm Mali-G2-Ultra-NX (Valhall v15) on stock Android and on DroidDeck's Linux runtime. It is Mesa's PanVK running on the kernel driver the device already has (kbase, `/dev/mali0`), so it needs no root and leaves the system driver in place.

It is based on [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk), the port of PanVK to kbase, and on [Mesa](https://gitlab.freedesktop.org/mesa/mesa).

## Status

Experimental. Tested only on a Xiaomi tablet with XRing O3. There is a separate, untested build for [XRing O1](#xring-o1-untested). Other Mali GPUs are not supported by this project.

| | Requirement |
| --- | --- |
| CPU | Armv8.6-A, 64-bit |
| Android | 12 (API 31) or later |
| Linux runtime | glibc 2.38 or later |

PanVK is not a conformant Vulkan implementation on this GPU. Keep a driver that works for you at hand.

## Install

Download from [panvk.dotslash.pro](https://panvk.dotslash.pro) or [Releases](../../releases). Use the first one if GitHub does not load.

**O3 Driver Assistant (optional, in Chinese)**

`O3-Driver-Assistant-0.8.apk` checks for new versions and downloads the driver to the `Download/PanVK` folder on the tablet; you then import it as below. It also sets driver options for Android games. The driver works without it.

**Driver**

| Use | ZIP | Steps |
| --- | --- | --- |
| Android app with a Vulkan driver picker | `PanVK-Mali-G2-Preview3-Android.zip` | Import it in the app's GPU driver settings, select it, restart the app. |
| DroidDeck 0.9.0 | `PanVK-Mali-G2-Preview3-Pair.zip` | More → Components → GPU drivers → Mix and match → Import .zip. |

In DroidDeck, choose Preview 3 as the Linux runtime driver and leave the Android display driver as imported (Auto). Tapping Auto again can clear the runtime driver and turn MaliBridge back on. Keep MaliBridge and Venus off, then restart the session.

To go back, select your previous driver in the same place and restart the app or session. In DroidDeck, also restore your MaliBridge and Venus settings.

**Draw the Steam interface with Vulkan**

Also download `droiddeck-env` from the release, put it in `Android/data/com.droiddeck.launcher/files/` on the tablet and restart the session. The interface is smoother, and the game stays visible behind the overlay menus. Keep the file name as it is, without an extension such as `.txt`.

With adb:

```sh
adb push droiddeck-env /sdcard/Android/data/com.droiddeck.launcher/files/
```

DroidDeck leaves this off on this GPU, because another Mali phone restarted with it. It was tested only on a tablet with XRing O3; do not use it on XRing O1. To undo it, delete the file and restart the session.

If a game gets slower, try turning [early depth testing](docs/settings.md) off.

## XRing O1 (untested)

**This build has never run on a real XRing O1 device.** It was only checked on a PC, with a stand-in for the kernel driver that does not draw anything. Expect wrong graphics, crashes, or a device that hangs and restarts. Save your work first.

Download it from [XRing O1 Experimental 1](../../releases/tag/v0.1.0-o1-experimental.1). The steps are the same as above, with these ZIPs:

| Use | ZIP |
| --- | --- |
| Android app with a Vulkan driver picker | `PanVK-XRing-O1-Experimental1-Android.zip` |
| DroidDeck 0.9.0 | `PanVK-XRing-O1-Experimental1-Pair.zip` |

If you try it, please open an [issue](../../issues) with your device, the app or game, what you saw and a log if you have one. "It works" helps too. On XRing O3, use Preview 3.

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
