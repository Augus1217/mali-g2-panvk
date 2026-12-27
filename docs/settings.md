# Settings

[简体中文](settings.zh-CN.md)

Nothing here has to be set. The driver reads settings when a game starts, so restart the game after a change.

| Name | Values | Effect |
| --- | --- | --- |
| `PANVK_G2_EARLY_ZS` | `1` (default), `0` | Early depth testing. It saves work when objects cover each other and can cost a little when they do not. |
| `PANVK_G2_ANISO` | `0` (default), `2` to `16` | Least anisotropic filtering for trilinear textures. Never lowers what the game asks for. |
| `PANVK_G2_FPS_LIMIT` | `0` (default), `10` to `240` | Frame rate limit. |

Android only:

| Name | Values | Effect |
| --- | --- | --- |
| `PANVK_G2_HUD` | `0` (default), `1`, `2` | Overlay: `1` frame rate, `2` also frame times. |
| `PANVK_G2_HUD_POS` | `0` to `3` | Top left (default), top right, bottom left, bottom right. |
| `PANVK_G2_HUD_SIZE` | `1` to `4`, default `2` | Overlay size. |
| `PANVK_G2_FRAMEGEN` | `0`, `3` | Frame generation: `3` puts a generated frame between two of the game's. On by default in TOTKDroid only. |

## Android

Put `NAME=value` lines in `/storage/emulated/0/Android/data/<package>/files/panvk.conf`:

```
PANVK_G2_EARLY_ZS=0
PANVK_G2_HUD=1
```

For apps with all files access, `/storage/emulated/0/panvk/<package>.conf` works too, and `all.conf` in that folder applies to every such app.

Or set it for all apps over adb until the next reboot. The property is `debug.mesa.` plus the name in lower case, with dots for underscores. It wins over the files.

```sh
adb shell setprop debug.mesa.panvk.g2.early.zs 0
```

## DroidDeck

Steam settings → Games → Game environment → Custom, then enter the name and the value, such as `PANVK_G2_EARLY_ZS` and `0`.
