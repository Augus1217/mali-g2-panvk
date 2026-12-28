# Mali-G2 PanVK 驱动

[English](README.md) · [更新记录](CHANGELOG.zh-CN.md) · [设置](docs/settings.zh-CN.md)

Arm Mali-G2-Ultra-NX（Valhall v15）的 Vulkan 驱动，用于原厂 Android 系统和 DroidDeck 的 Linux 环境。它是 Mesa 的 PanVK，直接用设备自带的内核驱动（kbase，`/dev/mali0`），不需要 root，也不替换系统驱动。

本项目基于 [JimVulkan/mali-panvk](https://github.com/JimVulkan/mali-panvk)（把 PanVK 移植到 kbase 的项目）和 [Mesa](https://gitlab.freedesktop.org/mesa/mesa)。

## 状态

实验版。只在搭载玄戒 O3 的小米平板上测过。[玄戒 O1](#玄戒-o1未经实机测试) 另有一个没有实测过的包，其他 Mali GPU 不支持。

| | 要求 |
| --- | --- |
| CPU | Armv8.6-A，64 位 |
| Android | 12（API 31）及以上 |
| Linux 环境 | glibc 2.38 及以上 |

PanVK 在这款 GPU 上没有通过 Vulkan 一致性认证。请留一个能正常用的驱动备用。

## 安装

在 [panvk.dotslash.pro](https://panvk.dotslash.pro) 或 [Releases](../../releases) 下载。打不开 GitHub 就用前一个。

**O3 驱动助手（可选）**

`O3-Driver-Assistant-0.8.apk` 会检查新版本，把驱动下载到平板的「下载/PanVK」文件夹，再由你按下面的步骤导入。它还能给 Android 游戏调驱动选项。不装它也能用驱动。

**驱动**

| 用途 | ZIP | 步骤 |
| --- | --- | --- |
| 可自选 Vulkan 驱动的 Android 应用 | `PanVK-Mali-G2-Preview3-Android.zip` | 在应用的 GPU 驱动设置里导入并选中，重启应用。 |
| DroidDeck 0.9.0 | `PanVK-Mali-G2-Preview3-Pair.zip` | 更多 → 组件 → 图形驱动 → 自由搭配 → 导入 .zip。 |

在 DroidDeck 里，Linux 运行时驱动选 Preview 3，Android 显示驱动保持导入后的「自动」。再点一次「自动」可能会清空运行时驱动，并重新打开 Mali 桥接。关闭 Mali 桥接和 Venus，然后重启会话。

要换回去，在同一个地方选回原来的驱动，重启应用或会话。DroidDeck 还要恢复原来的 Mali 桥接和 Venus 设置。

**让 Steam 界面用 Vulkan 绘制**

在 Release 里再下载 `droiddeck-env`，放到平板的 `Android/data/com.droiddeck.launcher/files/`，然后重启会话。界面更流畅，打开悬浮菜单时也能看见后面的游戏。文件名不能变，不要带 `.txt` 之类的后缀。

用 adb 的话：

```sh
adb push droiddeck-env /sdcard/Android/data/com.droiddeck.launcher/files/
```

DroidDeck 默认不对这款 GPU 打开这种绘制方式，因为有别的 Mali 手机打开后重启过。只在玄戒 O3 平板上测过，玄戒 O1 不要用。想恢复，删掉这个文件，重启会话。

某个游戏变慢时，可以试着关掉[提前深度测试](docs/settings.zh-CN.md)。

## 玄戒 O1（未经实机测试）

**这个包从没在真正的玄戒 O1 设备上运行过。** 只在电脑上用模拟的内核驱动检查过，那个环境不会真的画出画面。可能花屏、闪退，也可能让设备卡死重启，试之前先存好东西。

在 [XRing O1 Experimental 1](../../releases/tag/v0.1.0-o1-experimental.1) 下载，步骤和上面一样，换成这两个 ZIP：

| 用途 | ZIP |
| --- | --- |
| 可自选 Vulkan 驱动的 Android 应用 | `PanVK-XRing-O1-Experimental1-Android.zip` |
| DroidDeck 0.9.0 | `PanVK-XRing-O1-Experimental1-Pair.zip` |

试过的话，请在 [Issues](../../issues) 告诉我们设备型号、用的应用或游戏、看到了什么，有日志请附上。能正常用也请说一声。玄戒 O3 请用 Preview 3。

## 编译

在 Linux 或 WSL 上，用 Android NDK r29：

```sh
cd driver
./build.sh /path/to/android-ndk          # Android
./build-linux.sh /path/to/android-ndk    # Linux 和 DroidDeck，先跑 build.sh
```

ZIP 在 `driver/dist/`。需要的工具和选项见[编译驱动](driver/README.zh-CN.md)。

## 许可

MIT，见 [LICENSE](LICENSE)。部分文件用其他许可，列在 [THIRD_PARTY_NOTICES.md](driver/THIRD_PARTY_NOTICES.md)。

`driver/src/panfrost/vulkan/lsfg` 是 GPL-3.0-or-later，默认不编译，发布的 ZIP 里也没有。用 `LSFG=1` 编出来的驱动整体按 GPL-3.0-or-later 授权。

代码大量借助 AI 工具编写。本项目与 Arm、小米、Google、DroidDeck 和 Mesa 项目均无隶属关系。
