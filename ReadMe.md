# Yukari

Yukari is a layered implementation of Vulkan graphics and compute functionality
built on top of Microsoft's Direct3D 10/11 API.

![FurMark running in Vulkan mode on Yukari for Direct3D 10](Screenshot.png)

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

- Implement Vulkan 1.0 with the following extensions:
  - Add some limited Vulkan 1.1 compatibility for running FurMark 2.x.
  - VK_KHR_surface extension.
  - VK_KHR_win32_surface extension.
  - VK_KHR_get_physical_device_properties2 extension.
  - VK_KHR_device_group_creation extension.
  - VK_KHR_swapchain extension.
  - VK_EXT_host_query_reset extension.
  - VK_KHR_sampler_mirror_clamp_to_edge extension.
  - VK_EXT_pipeline_creation_cache_control extension.
- Target for Direct3D 10 API with Shader Model 4.0.
- Target for Direct3D 11 API with Shader Model 4.0 a.k.a. Feature Level 10_0.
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
- [Versioning](Documents/Versioning.md)
