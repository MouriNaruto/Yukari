# Yukari

Yukari is a layered implementation of Vulkan graphics and compute functionality
built on top of Microsoft's Direct3D 10/11 API.

![FurMark running in Vulkan mode on Yukari for Direct3D 10](Screenshot.png)

**Work In Progress**

## Why named Yukari?

Read https://touhou.fandom.com/wiki/Yukari_Yakumo for more information.

## Motivation

The creation of Yukari is driven by two main goals:

- Enable [ncnn](https://github.com/Tencent/ncnn) to leverage GPU acceleration on
  legacy hardware that lacks native Vulkan support.
- Explore an elegant solution to fulfill my boss's vision of unifying the
  company's media player rendering backend onto the Vulkan API, without dropping
  support for older devices.

To ensure long-term continuity for the open-source community, my boss graciously
agreed to let me host Yukari under my personal GitHub profile and maintain it
during work hours, with a friendly warning: "You'd better not look too closely
at the GPT-generated code, or it'll spike your blood pressure."

## Features

- Provide Yukari10 for Direct3D 10 and 10.1.
- Provide Yukari11 for Direct3D 11.
- Target Vulkan 1.1 for graphics and compute. Yukari is not yet conformant.
- By default, try hardware adapters in order and fall back to WARP if no
  suitable hardware adapter is available.
- Expose the following extensions beyond Vulkan 1.1 core:
  - VK_KHR_surface extension.
  - VK_KHR_win32_surface extension.
  - VK_KHR_swapchain extension.
  - VK_KHR_create_renderpass2 extension.
  - VK_KHR_draw_indirect_count extension.
  - VK_KHR_driver_properties extension.
  - VK_EXT_host_query_reset extension.
  - VK_KHR_sampler_mirror_clamp_to_edge extension.
  - VK_EXT_pipeline_creation_cache_control extension.
- Use Shader Model 4.0 (Feature Level 10_0) by default.
  - Set `YUKARI_FEATURE_LEVEL=10_1` for Shader Model 4.1 on either driver.
  - Set `YUKARI_FEATURE_LEVEL=11_0` for Shader Model 5.0 on Yukari11.
- Support cube map arrays and independent blending per color attachment with
  Shader Model 4.1 or later.
- Run Vulkan compute shaders through the graphics pipeline on Yukari10.
- Use DirectCompute on Yukari11, falling back to the graphics pipeline when
  DirectCompute 4.x is unavailable or disabled.
- Test Yukari on WARP with the
  [Vulkan Conformance Test Suite](https://github.com/KhronosGroup/VK-GL-CTS).
- Use [Mile.Windows.UniCrt](https://github.com/ProjectMile/Mile.Windows.UniCrt)
  toolchain to make the binary size smaller.

## System Requirements

- Supported OS: Windows 10 Version 2004 (Build 19041) or later.
- Supported Platforms: x86, x86-64(AMD64) and ARM64.

## Usage

Open a non-elevated Command Prompt in the folder containing the Yukari binaries
for your application's architecture. Keep each `.json` file next to its matching
`.dll` file.

To use Vulkan on Direct3D 11, run:

```cmd
set "VK_DRIVER_FILES=%CD%\Yukari11.json"
```

To use Direct3D 10 instead, run:

```cmd
set "VK_DRIVER_FILES=%CD%\Yukari10.json"
```

Launch your Vulkan application from the same Command Prompt. For example, if
`vkcube.exe` is on your `PATH`, run `vkcube.exe`.

This setting only affects the current Command Prompt and programs you launch
from it. To restore the default driver selection for subsequent launches, close
the Command Prompt or run:

```cmd
set "VK_DRIVER_FILES="
```

## Documents

- [License](License.md)
- [Release Notes](ReleaseNotes.md)
- [Versioning](Versioning.md)
