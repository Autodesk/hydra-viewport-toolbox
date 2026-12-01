# Tiled Rendering

## Overview

Tiled rendering produces an image too large (or inconvenient) for a single render buffer — a
high-resolution export or print, 15000 pixels and beyond — by splitting it into tiles that each
render into a small buffer, then compositing the valid regions into one full-resolution image.

Splitting alone is not enough: two properties of screen-space effects make naive tiling produce
visible seams at tile borders, and this subsystem handles both.

1. **Kernels need neighbors.** SSAO, blur and similar effects sample pixels around the one being
   shaded. At a tile border those neighbors lie outside the tile, so every tile renders a
   **margin** band beyond its valid region and the composite skips the band (`ComputeTileLayout`
   sizes the margin from the effects).
2. **SSAO needs full-image depth.** Its samples must know what lies in front anywhere in the
   image — including outside the current tile. A **depth guide** (a downsampled, min-reduced
   full-image depth texture) provides that context (`DepthGuideBuilder`).

Two ways to use it:

- **`TiledRenderManager`** — one object owns the whole workflow: planning, the optional depth
  guide, the tile loop, read-back, compositing, GPU waits, cancellation. Recommended; the how-to
  is `howTo24_UseTiledRenderManager.cpp`.
- **The raw path** — `ComputeTileLayout` + `TileIterator` + `TileCompositor`, driven by hand.
  For clients that want full control, and the base the manager automates; the how-to is
  `howTo23_UseTileIterator.cpp`.

The manager and the compositor **simplify** orchestration on top of stock Hydra; the depth guide
and the effect-aware margins **extend** what Hydra provides.

---

## Units

Each layer can be used without the one above it. Implementations live in `source/engine/`
beside their headers; the guide's reduction shader is
`include/hvt/resources/shaders/depthGuide.glslfx`.

| Unit | Header | Role |
|------|--------|------|
| `ComputeTileLayout` | `include/hvt/engine/tileLayout.h` | Free function: runs the task commit functions, sums the margins the effects require for the view, applies the cap/even/grow policy, returns `TileLayout {margin, tileSize}`. |
| `TileIterator` | `include/hvt/engine/tileIterator.h` | Pure tiling math: splits the image, produces `TileContext` (full-image position, framing). No engine includes. |
| `DepthGuideBuilder` | `include/hvt/engine/depthGuideBuilder.h` | The depth-only prepass that min-reduces the full-image depth into the guide texture (GPU compute, CPU fallback). |
| `TileCompositor` | `include/hvt/engine/tileCompositor.h` | Composites the valid region of each tile into one image — an owned `TiledImage`, or a client destination through a row-writer callback. |
| `TiledRenderManager` | `include/hvt/engine/tiledRenderManager.h` | The orchestrator. Never renders itself: every render goes through client hooks. |
| `FramePassTileRenderer` | `include/hvt/engine/framePassTileRenderer.h` | The hook implementation for clients that render with `FramePass` itself — plain HVT. |

---

## The manager workflow

`TiledRenderManager::Render` runs the whole sequence:

1. Validates the settings and the hooks.
2. Flushes the task commit functions, so the planning below sees the values they set.
3. Decides the depth guide prepass: it runs only when `settings.depthGuide` is set **and** an
   enabled SSAO task consumes the guide.
4. Renders the prepass tiles through `hooks.renderDepthPrepassTile`, min-reduces each into the
   guide, and wires the guide into the SSAO task parameters (`SetSSAODepthGuide`).
5. Computes the tile layout from the effects (`ComputeTileLayout`).
6. Renders every tile through `hooks.renderShadedTile`, waits for the GPU, reads the returned
   texture back as 8-bit RGBA.
7. Composites each tile — into the owned image, or through `hooks.tileOutput` when the client
   manages the image.
8. Clears the guide from the task parameters on **every** exit path — success, cancellation,
   failure — and returns the `RenderResult`.

The manager owns every GPU wait; the hooks just render. The read-back conversion keeps the test
framework's rounding, so tiled output matches single-buffer baselines. The manager is
re-runnable: batch export calls `Render` repeatedly. Everything on the frame pass params
(lights, material, ambient, section planes, AOVs, color space, background, presentation) stays
the client's. The manager and the guide builder release GPU resources in their destructors:
destroy them while the Hgi instance is alive — and, on GL, with the context current.

### The hook contract

The manager never drives a frame pass and never reads through one — clients like Revit/ARG
render on their own engine. Every render goes through a hook that returns **the texture it
rendered**:

```cpp
using RenderTileFn = std::function<HgiTextureHandle(TileRenderRequest const& request)>;
// TileRenderRequest: the tile (with its framing), the phase (DepthPrepass or Tiles), and the
// planning view — given per call, so a hook never captures a stale view.
```

The manager reads back and reduces that texture. The tile must be rendered with `tile.framing`
whenever an effect or the guide is active: SSAO keys its sampling pattern on the full-image
framing.

The hooks:

- `renderShadedTile` — required. Returns the resolved color texture.
- `renderDepthPrepassTile` — required when a guide is built. Returns the resolved depth
  texture. Clients whose architecture adds depth-writing tasks a preset pass would not run
  (e.g. Revit's DirectContext3D) render the prepass through their own draw path.
- `tileOutput` — optional; switches to client-managed composition.
- `progress` — optional; called after each prepass or shaded tile. Returning `false` cancels
  the render — mid-prepass included — and `Render` returns `Status::Cancelled`.

### Plain HVT usage

`FramePassTileRenderer` implements the hooks over a configured frame pass:

```cpp
// Configure the shaded pass once, as for any frame (view, lights, background...).
hvt::FramePassTileRenderer tiles(*sceneFramePass);
hvt::TiledRenderManager tiled(*sceneFramePass->GetTaskManager(), hgi);

hvt::TiledRenderManager::Settings settings;
settings.imageSize    = imageSize;
settings.tileSizeHint = GfVec2i(256, 256);
settings.view         = tiles.MakeMarginContext(imageSize); // the planning view
settings.depthGuide   = { /*scale=*/4 };                    // optional

hvt::TiledRenderManager::Hooks hooks;
hooks.renderShadedTile      = tiles.MakeShadedTileHook();
hooks.renderDepthPrepassTile = tiles.MakeDepthPrepassTileHook();

// The whole render runs inside one frame callback: the GPU context must be current.
hvt::TiledRenderManager::RenderResult result;
context.run([&]() { result = tiled.Render(settings, hooks); return false; },
    sceneFramePass.get());

if (result) { /* result.image: full-resolution 8-bit RGBA, top row first */ }
```

`MakeShadedTileHook` restores the pass's framing and render buffer size after every tile.
`MakeDepthPrepassTileHook` lazily creates a DepthOnly-preset pass on the shaded pass's render
index and reconfigures it, at every tile, from the request's planning view and the shaded
pass's depth inputs — with the shaded pass's free-camera path cleared, so the prepass never
renders through a stale camera. `MakeMarginContext` assumes the free camera; a client
rendering from a scene camera builds the `MarginContext` itself.

### Composition: owned image, row writer, or client-managed

- Default: `RenderResult::image` — a `TiledImage`: packed 8-bit RGBA, top row first.
- `hooks.tileOutput`: the client receives each tile's pixels and owns the image; `Render`
  returns an empty image with `Status::Completed`. The natural place to composite into a client
  container is a `TileCompositor` built with a `WriteRowFn` (below). On `Status::Cancelled` the
  client must discard what it received.
- `RenderResult::layout` reports the tile layout the render used.

### Failures

`Status::Failed` carries a `FailureReason` (`InvalidSettings`, `MissingShadedHook`,
`MissingDepthPrepassHook`, `RenderReturnedNoTexture`, `TextureMismatch`,
`UnsupportedTextureFormat`, `DepthPrepassFailed`, `LayoutInvalid`) and a short message; the
matching coding error carries the same detail.

---

## Planning: margins from the effects

`ComputeTileLayout(taskManager, tileSizeHint, maxTileSize, view)`:

- Runs the task **commit functions first**, so the values they set are visible to planning —
  the commit function stays the single source of effect parameters, nothing duplicated into
  initial parameters.
- Sums the margins the `ScreenSpaceKernelEffect` tasks require for the **view** (a
  `MarginContext`: view and projection matrices, window policy, world extent, image
  resolution). A screen-relative SSAO radius is a fraction of the image width, and the world
  extent can shrink the margin by anchoring the reach at real geometry.
- Caps the margin at a quarter of `maxTileSize` (rounded down to even, with a once-only warning
  when the effects need more), grows the tile size to at least four times the margin, clamps
  the hint to `maxTileSize`, rounds down to even.

The layout reports the uncapped requirement (`requiredMargin`), so a client sees a capped,
seam-prone margin on every render — not only in the process's first warning.

The commit functions run outside any render: they must be idempotent and must not depend on
state `FramePass::GetRenderTasks` sets up.

---

## The depth guide

The guide is a full-image R32F texture holding, per texel, the raw depth of the closest surface
of its `scale × scale` block of image pixels (a min-reduce). SSAO samples it for depth context
outside the current tile; it is wired into the SSAO task parameters with
`SetSSAODepthGuide(taskManager, guide)`.

`DepthGuideBuilder` produces it with a depth-only prepass over the image:

- `Build(prepassFramePass, imageSize, scale, prepassTileSizeHint, renderTile)` — the one-shot
  form, over a dedicated DepthOnly-preset pass.
- `Begin(imageSize, scale)` + `AccumulateTile(tile, resolvedTileDepth)` + `IsComplete()` +
  `GetGuide()` — the lower-level form for hand-driven prepass loops. This is what
  `TiledRenderManager` uses, so the prepass goes through the client's hooks.
- `Reduction::Gpu` (default) reduces each tile straight into the guide with a compute pass — no
  read-back; `Reduction::Cpu` is the reference implementation and the fallback where compute is
  unavailable.
- `GetDepthPrepassMargin(scale)` — the prepass tile margin (scale − 1, rounded up to even): a
  pixel block straddling a tile border stays inside its owner's render buffer, so every guide
  texel is written exactly once and no clear is needed.
- `ChooseScale(imageSize, budgetBytes)` — the smallest of {1, 2, 4} whose guide fits the byte
  budget and the maximum texture dimension.

The guide is shared (`DepthGuidePtr`): it outlives the builder, and a rebuild leaves the guides
already handed out untouched. `Reset()` releases the guide being built and the builder's
reference to a completed one.

Memory stays bounded by the guide plus one tile's buffers; no full-image CPU buffer is
allocated on the GPU path. At 15000² with scale 4, the guide is a 3750² R32F texture (~56 MB).

---

## The compositor

`TileCompositor` places each tile's valid region — the tile minus its margin band — at the
tile's full-image position, handling the backend row order (top-down on Metal, bottom-up on
GL/Vulkan; `IsTopDownTextureRowOrder` in `tileFramingUtils.h` reports which).

Two destinations:

- **Owning** — `TileCompositor(imageSize)`; `TakeImage()` returns the `TiledImage`.
- **Row writer** — `TileCompositor(imageSize, writeRow)`, for containers that are not a packed
  RGBA8 buffer: padded rows, another channel order, another memory model. The compositor owns
  the margin, placement and row-order math; the writer owns the destination:

```cpp
hvt::TileCompositor::WriteRowFn writeRow =
    [&](int x, int y, uint8_t const* rowPixels, int width)
{ clientImage.writeRow(x, y, rowPixels, width); };
```

`CompositeTile` validates the tile against the image and returns false — posting a coding
error, leaving the image unchanged — on a rejected tile, or after `TakeImage` released the
image (composite into a new compositor instead).

---

## The raw path

`howTo23_UseTileIterator.cpp` drives the pieces by hand — the base the manager automates:

```cpp
// howTo23 keeps it simple with a fixed margin; ComputeTileLayout derives the margin from
// the post-processing effects when there are any (see Planning above).
hvt::TileIterator iterator;
if (!iterator.Initialize(imageSize, /*tileMargin=*/16, tileSize))
    return;

hvt::TileCompositor compositor(imageSize);
while (!iterator.IsDone())
{
    hvt::TileContext const tile = iterator.Next();
    params.renderBufferSize = tileSize;
    params.viewInfo.framing  = tile.framing;
    framePass->Render();
    // Read the color AOV back as 8-bit RGBA, then:
    compositor.CompositeTile(tile, tilePixels, isTopDown);
}
hvt::TiledImage image = compositor.TakeImage();
```

Use it when the manager's shape does not fit — for example GPU-only composition without
read-back, which the manager does not express in v1.

---

## Unit tests

Validation lives in `test/tests/` — many tests per feature; the how-tos below demonstrate
integration.

| File | Pins |
|------|------|
| `testTileLayout.cpp` | The commit-function visibility, the margin summing, the cap/even/grow policy, the uncapped requirement reported. |
| `testTileIterator.cpp` | The tiling math: partial edge tiles, margins, the row-by-row visit order. |
| `testDepthGuideBuilder.cpp` | The prepass margin values, guide-texel ownership (each written exactly once), GPU vs CPU reduction parity, the framing contract, no color buffer, `Reset`. |
| `testTileCompositor.cpp` | Owning vs writer parity, the margin skip, the per-row flip, bounds rejection, compositing after `TakeImage`, copy and move independence. |
| `testTiledRenderManager.cpp` | Tiled vs single-buffer parity (plain, blur, SSAO + guide, orthographic), planning (the world extent shrinks the margin, `MakeMarginContext` from the pass params), non-positive settings fallback, the prepass decision (skipped without a live consumer, run for commit-set parameters), the guide lifetime on every exit path, cancellation mid-prepass and mid-tiles, failure reasons, hand-written hooks matching `FramePassTileRenderer`'s, the free-camera prepass, pass hygiene. |

## How-tos

- `howTo24_UseTiledRenderManager.cpp` — the manager: a plain tiled render, the SSAO + guide
  variant, and the blur variant, all through `FramePassTileRenderer`'s hooks and validated
  against image baselines seeded from the raw path's renders — the pixels did not change.
- `howTo23_UseTileIterator.cpp` — the raw path: the tile loop and `TileCompositor` by hand.

---

## Limitations

1. **8-bit RGBA output.** The read-back converts to RGBA8 before compositing; HDR or 16-bit
   output is not expressible in v1.
2. **Full-image CPU memory.** The owning modes allocate `W·H·4` bytes (900 MB at 15000²) — the
   deliverable itself. Clients that cannot hold it use `tileOutput` and never allocate it.
3. **One frame per tile.** The hooks render one frame per tile — the Storm model. Progressive
   delegates need a convergence loop inside the hook.
4. **GPU-only composition** (no read-back) stays on the raw path in v1.
5. **Effects must not change margins per tile.** The layout is computed once; an effect whose
   reach varies between tiles produces seams by definition.
