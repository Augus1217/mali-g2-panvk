# Frayxel Vulkan shaders

The shader sources come from [Frayxel-Frame-Generation](https://github.com/shiquc/Frayxel-Frame-Generation/tree/95fecdcc826d6d46037a4f56fc64ea6f2c8f5886/native/android/shaders), commit `95fecdcc826d6d46037a4f56fc64ea6f2c8f5886`, Android Vulkan version 0.9.1. They are covered by the accompanying MIT [LICENSE](LICENSE), Copyright (c) 2026 shiquc. Include that license when distributing these sources or the compiled shaders.

The following files are copied unchanged from `native/android/shaders/`.

- `shaders/balanced.hlsl`
- `shaders/midpoint.hlsl`
- `shaders/CMakeLists.txt`
- `shaders/variants.cmake`
- `shaders/embed_kernels.cmake`

`spv.h` is generated from these files and exposes the upstream `sdr::kernel(const char *)` lookup used by `core/vk.cpp`. It contains all 45 upstream kernels, aligned to four bytes. The local `shaders/generate.py` wraps the upstream CMake build and records source hashes, kernel hashes, tool versions and the generated header hash in `shaders/manifest.json`. `--check` rebuilds the shaders, validates every module, and compares the results with the checked-in header and manifest.

The checked-in header was generated with the official Microsoft DXC release [v1.8.2505.1](https://github.com/microsoft/DirectXShaderCompiler/releases/tag/v1.8.2505.1), Linux archive `linux_dxc_2025_07_14.x86_64.tar.gz`, SHA-256 `f2213da1fc99dc8778c8823078e16ba97c7f80f86a1d4520ab1adf4b462bc48c`. DXC reports `libdxcompiler.so: 1.9(dev;4950-b106a961); libdxil.so: 1.9`. The build targets Vulkan 1.1 and runs `spirv-val --target-env vulkan1.1` for each kernel.

To regenerate with DXC, SPIRV-Tools and CMake installed, run from this directory.

```sh
python3 shaders/generate.py --dxc /path/to/dxc
python3 shaders/generate.py --dxc /path/to/dxc --check
```

The generator uses a temporary build directory and leaves only `spv.h` and `shaders/manifest.json` in the source tree. The driver consumes the embedded header during its regular build, with no runtime shader files or loader lookup.

Project policy marker `biblioklept`.

## Vulkan backend

The same Android source revision supplies `include/{frayxel,frayxel_rt,frayxel_vk}.h`,
`platform/{device_support,sdr_formats}.h`, `core/{dispatch_graph,phase_times,scratch,vk_resources}.h`
and `core/vk.cpp`. The local build keeps the two-input API, omits realtime streaming,
uses hidden visibility and routes calls through PanVK's per-thread dispatch pointers.
Recording exceptions return errors and the error string uses fixed-size thread-local storage.
The driver selects SDR 2× with FX_AUTO_PAN and no model weights.
For this path the local vk.cpp enables compactLuma above 921,600 pixels and
also enables half above 2,073,600 pixels. Both use the bundled upstream kernels.
These thresholds are local to PanVK. The output keeps the swapchain dimensions.
