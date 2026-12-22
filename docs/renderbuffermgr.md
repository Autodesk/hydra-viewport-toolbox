# RenderBufferManager

## Overview

The `RenderBufferManager` maintains render buffer Bprims (GPU-backed AOV targets) through the shared `TaskBackend` (SI or SD) owned by the parent [FramePass](framepass.md); see [FramePass -- TaskBackend abstraction](framepass.md#taskbackend-abstraction) for how the backend is selected and shared across managers. It does **not** set task parameters directly; instead it exposes AOV settings that task commit functions consult through the `RenderBufferSettingsProvider` interface.

## How Buffer Data Is Stored

Each render buffer is a Bprim registered in the `HdRenderIndex`, conforming to `HdRenderBufferSchema`. The underlying data source holds:

| Field | Purpose |
|---|---|
| `dimensions` | Width and height of the buffer |
| `format` | Pixel format (e.g., `HdFormatFloat16Vec4`) |
| `multiSampled` | Whether the buffer uses MSAA |

On the SI backend the Bprim lives in the shared `HdRetainedSceneIndex`; on the SD backend it is inserted directly into the render index (`HdRenderIndex::InsertBprim`) and its descriptor is served by the `SyncDelegate`. Buffers are created under the `FramePass` uid namespace (e.g., `/framePass_Main_1/aov_color`, `/framePass_Main_1/aov_depth`) in both cases.

## Key Operations

### SetRenderOutputs

```cpp
bool changed = bufferManager->SetRenderOutputs(
    HdAovTokens->color,          // AOV to visualize
    { HdAovTokens->color, HdAovTokens->depth },  // outputs to create
    inputBindings,                // optional bindings from a previous pass
    viewport);
```

Removes old Bprims and adds new ones when the AOV configuration changes (e.g., switching renderers or adding a new AOV). Returns `true` when buffers were recreated, signaling the caller to re-dirty tasks that reference them.

This method updates the internal AOV parameter cache and the viewport AOV setting but does **not** touch any task parameters.

### SetRenderOutputFormats

```cpp
bufferManager->SetRenderOutputFormats({ { HdAovTokens->Neye, HdFormatFloat16Vec4 } });
```

Overrides the render delegate's default format of some AOVs; the others keep their default one. A
change takes effect at the next `SetRenderOutputs` call, which recreates the render buffers. A
`FramePass` forwards `FramePassParams::renderOutputFormats` here every frame.

Use it when the default format loses data: Storm stores `Neye` as `UNorm8Vec4`, so the negative
components of the eye-space normal read back as zero.

> **Note:** with Storm, bind `Neye` after the id AOVs (`primId`, `instanceId`) in the render
> outputs. When `Neye` comes first, Storm leaves it unwritten.

### SetBufferSizeAndMsaa

```cpp
bufferManager->SetBufferSizeAndMsaa(GfVec2i(1920, 1080), 4, true);
```

Updates the data source fields for all existing Bprims and calls `DirtyPrims` if anything changed. The render index re-allocates the GPU buffers during the next sync.

### SetRenderOutputClearColor

```cpp
bufferManager->SetRenderOutputClearColor(HdAovTokens->color, VtValue(GfVec4f(0, 0, 0, 1)));
```

Updates clear-value data in the AOV parameter cache, which tasks consult during their commit functions.

## AOV Settings Provider

`RenderBufferManager` implements `RenderBufferSettingsProvider`, exposing read-only accessors that task commit functions use:

| Accessor | Returns |
|---|---|
| `GetViewportAov()` | The AOV token being visualized |
| `GetRenderBufferSize()` | Current buffer dimensions |
| `GetAovParamCache()` | AOV bindings and clear values |
| `GetPresentationParams()` | Framebuffer / interop / window target |
| `IsAovSupported()` | Whether the render delegate supports Bprims |
| `IsProgressiveRenderingEnabled()` | Whether progressive rendering is active |

Tasks read these during `CommitTaskValues` (see [TaskManager -- Commit Functions](taskmgr.md#commit-functions)) to build their `HdRenderPassAovBinding` vectors.

## Presentation

The manager supports three presentation modes:

- **Framebuffer** (`SetPresentationOutput`) -- classic OpenGL framebuffer target.
- **Interop** (`SetInteropPresentation`) -- GPU interop handle for cross-API compositing.
- **Window** (`SetWindowPresentation`) -- direct window surface presentation with optional vsync.

These settings are stored in `PresentationParams` and read by the `HdxPresentTask` commit function.

## Sharing Buffers Between Passes

Render buffers from one pass can be forwarded to another via `FramePass::GetRenderBufferBindingsForNextPass`. The receiving pass supplies these bindings as the `inputs` argument to `SetRenderOutputs`. See [FramePass -- Sharing Render Buffers](framepass.md#sharing-render-buffers-between-passes).

An incoming buffer is only reused when it comes from the same render delegate **and** its `IsMultiSampled()` matches the receiving pass's MSAA setting; otherwise that AOV gets a freshly allocated buffer.

Depth is handled separately, as copying it would lose sub-pixel information:

- **Same delegate** -- never copied. A reused buffer keeps the previous pass's depth; a freshly allocated one (sample-count mismatch) is cleared instead, so the receiving pass is not occluded by the previous pass's geometry.
- **Different delegates** -- copied, since a copy is the only way to carry depth across delegates.

## Related Documentation

- [FramePass](framepass.md) -- Owns the shared `TaskBackend` and orchestrates the render loop.
- [TaskManager](taskmgr.md) -- Task commit functions that consume AOV settings.
- [LightingManager](lightingmgr.md) -- Light prims managed through the same task backend.

## Reference

- [HdRenderBufferSchema](https://openusd.org/release/api/class_hd_render_buffer_schema.html) -- The schema for render buffer Bprims (SI backend).
- [HdRetainedSceneIndex](https://openusd.org/release/api/class_hd_retained_scene_index.html) -- The mutable in-memory scene index (SI backend).
- [HdSceneDelegate](https://openusd.org/release/api/class_hd_scene_delegate.html) -- The base class implemented by `SyncDelegate` (SD backend).
