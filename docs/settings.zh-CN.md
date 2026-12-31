# 设置

[English](settings.md)

驱动在游戏启动时读取，改完要重启游戏。

| 名称 | 取值 | 作用 |
| --- | --- | --- |
| `PANVK_G2_EARLY_ZS` | `1`（默认）、`0` | 提前深度测试。物体互相遮挡时省掉一部分绘制，没有遮挡时可能稍慢。 |
| `PANVK_G2_ANISO` | `0`（默认）、`2` 到 `16` | 三线性纹理的各向异性过滤下限，不会降低游戏自己的设置。 |
| `PANVK_G2_FPS_LIMIT` | `0`（默认）、`10` 到 `240` | 限制帧率。 |
| `PANVK_G2_HUD` | `0`（默认）、`1`、`2` | 性能浮层：`1` 显示帧率，`2` 再加帧时间。 |
| `PANVK_G2_HUD_POS` | `0` 到 `3` | 左上（默认）、右上、左下、右下。 |
| `PANVK_G2_HUD_SIZE` | `1` 到 `4`，默认 `2` | 浮层大小。 |
| `PANVK_G2_FRAMEGEN` | `0`、`3`、`6` | 补帧：`3` 在游戏的两帧之间插入一帧，`6` 用 Frayxel 2× 插帧（Android 应用）。只有 TOTKDroid 默认打开。 |

也可以用 O3 驱动助手设置。

补帧时，浮层显示 `FPS 游戏帧率 > 屏幕帧率`，例如 `FPS 37 > 75`。

## Android

在 `/storage/emulated/0/Android/data/<包名>/files/panvk.conf` 里按 `名称=值` 每行写一个：

```
PANVK_G2_EARLY_ZS=0
PANVK_G2_HUD=1
```

有「所有文件访问」权限的应用也可以用 `/storage/emulated/0/panvk/<包名>.conf`，同一文件夹里的 `all.conf` 对所有这类应用生效。

也可以用 adb 对所有应用设置，重启设备后失效。属性名是 `debug.mesa.` 加上小写的名称，下划线换成点。它优先于上面的文件。

```sh
adb shell setprop debug.mesa.panvk.g2.early.zs 0
```

## DroidDeck

对 Steam 里启动的游戏有效。给 DroidDeck「所有文件访问」权限，然后写在 `/storage/emulated/0/panvk/com.droiddeck.launcher.conf`，格式同上。

只对一个游戏设置，就在 Steam 设置 → Games → Game environment → Custom 里填名称和值，例如 `PANVK_G2_EARLY_ZS` 和 `0`。它优先于文件。

补帧和 DroidDeck 自带的帧生成只开一个。
