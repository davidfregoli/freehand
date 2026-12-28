# Freehand

Freehand is a small native 3D rendering engine with a C interface, C11 geometry
utilities and C++17 backends for Direct3D 12 and Vulkan 1.3. The host supplies
a window or requests offscreen rendering, owns the scene and submits draw lists.
The included example draws a shadow-tested triangle without external assets.

## Build on Windows x64

Install Visual Studio 2022 Build Tools with Desktop development with C++ and a
Windows SDK, Python 3.10 or later, and the Vulkan SDK. Put a release of
[DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler/releases)
with SPIR-V support first on PATH. The Windows SDK copy of DXC may lack that
backend. Alternatively, place DXC and its companion DLLs in `build/dxc/bin/x64`.
The build reads headers from `%VULKAN_SDK%\Include`. To use standalone
[Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers), set
`VULKAN_HEADERS` to their include directory.

From a regular command prompt at the repository root, run

```bat
build.cmd test
```

This compiles eleven HLSL entry points to both DXIL and SPIR-V, builds
`build/freehand.lib`, and runs CPU and GPU tests. The GPU test needs hardware
and drivers supporting both D3D12 Shader Model 6.0 and Vulkan 1.3. It reads
back BGRA pixels at two sizes on each backend and checks foreground and
background colors. Run `build.cmd` to build everything and run only the CPU
checks for geometry partitioning, orthographic visibility and viewport mapping.
Generated files stay in `build`. The Vulkan source also contains an SDL2 path
for Linux. This build script and test procedure target Windows.

## Submit a frame

Start with [the offscreen example](tests/render.cpp) and the
[frame contract](src/dr_backend.h). Link the static library with the platform
libraries listed in [build.cmd](build.cmd). The shader pack starts with a
36-byte header, followed by DXIL and then SPIR-V in program enum order.
Each blob has a little-endian 32-bit byte count.

1. Choose a backend and call `Start` with its shader array. Use a single render
   thread and one active context per backend. Call `Resize` before drawing.
2. Upload indexed triangle meshes with `Mesh`. For static geometry,
   `DrCellsBuild` can reorder indices before upload. `DrCellsVisible` returns
   merged index ranges for each orthographic camera or shadow view.
3. Fill a `dr_frame` with constants and ordered batches. The reference shader
   takes two column-major matrices, an RGBA tint and a directional light with
   ambient intensity. Use world-space positions and normals. Instanced draws
   take translation, uniform scale and tint in two float4s.
4. Call `Draw`. Keep optional GPU timing storage alive through `Drain`.
   Drain before releasing resources, then call `FreeMesh` and `Stop`.

The backends support depth shadows, a half-resolution reflection target,
a depth prepass, linear HDR opaque and transparent rendering, particles,
fullscreen processing, a premultiplied overlay, texture arrays, timestamps
and capture. The minimal shader uses direct lighting and shadow comparison.
It leaves motion and reactive outputs at zero and does not sample the
reflection or GI textures. Rendering runs at native resolution.

## Dependencies

The source tree contains no bundled SDKs, drivers, third-party libraries or
compiled shaders. Python uses only its standard library. The Windows build
creates a Vulkan import library from the API symbol list in `tools/vulkan.def`.
External tools and SDKs retain their own licenses.
