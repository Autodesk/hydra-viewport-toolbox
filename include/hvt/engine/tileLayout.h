// Copyright 2026 Autodesk, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

#include <hvt/api.h>

#include <hvt/tasks/screenSpaceKernelEffect.h>

#include <pxr/base/gf/vec2i.h>

namespace HVT_NS
{

class TaskManager;

/// The tile layout of a task-driven tiled render.
struct TileLayout
{
    /// The margin on every side of a tile, in pixels.
    int margin { 0 };
    /// The tile render buffer size including the margins, in pixels.
    PXR_NS::GfVec2i tileSize { 0, 0 };
    /// The margin the effects required before the cap. When it exceeds margin, the cap
    /// applied: the tiles render with the smaller margin, so the image can show seams at the
    /// tile borders (a once-per-process warning is posted).
    int requiredMargin { 0 };
};

/// Computes the tile layout for the post-processing effects of a task manager: runs the task
/// commit functions first (so values they set are seen), sums the margins the
/// ScreenSpaceKernelEffect tasks require for the given view, caps the margin at a quarter of
/// maxTileSize (rounded down to even, with a once-only warning when the effects need more), and
/// grows the tile size to at least four times the margin, clamping the hint to maxTileSize and
/// rounding it down to even.
///
/// \param taskManager The task manager holding the effect tasks and their parameters.
/// \param tileSizeHint The desired tile render buffer size, in pixels.
/// \param maxTileSize The largest tile size accepted, in pixels; a non-positive value falls
/// back to TileIterator's class default, like its constructor does. It must match the maximum
/// tile size of the TileIterator the layout initializes, or that Initialize silently rejects
/// the layout's tile size.
/// \param view The view the tiles will be rendered with, given to each effect. Its
/// imageResolution is the full image size the tiling splits — the layout depends on it (a
/// screen-relative SSAO radius is a fraction of the image width).
/// \return The layout to initialize a TileIterator with:
/// \code
/// const HVT_NS::TileLayout layout =
///     HVT_NS::ComputeTileLayout(*taskManager, hint, maxTileSize, view);
/// HVT_NS::TileIterator iterator(maxTileSize);
/// iterator.Initialize(view.imageResolution, layout.margin, layout.tileSize);
/// \endcode
/// \note The task commit functions run here, outside any render. They must be idempotent and
/// must not depend on state FramePass::GetRenderTasks sets up (framing, render buffer size,
/// camera, lighting, task enabling): their output is used for the effect parameters only, and
/// the next render re-commits with current values.
HVT_API TileLayout ComputeTileLayout(TaskManager& taskManager, PXR_NS::GfVec2i const& tileSizeHint,
    int maxTileSize, ScreenSpaceKernelEffect::MarginContext const& view);

} // namespace HVT_NS
