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

#include <hvt/engine/tileLayout.h>

#include <hvt/engine/taskManager.h>
#include <hvt/engine/tileIterator.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <atomic>
#include <limits>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

TileLayout ComputeTileLayout(TaskManager& taskManager, GfVec2i const& tileSizeHint,
    int maxTileSize, ScreenSpaceKernelEffect::MarginContext const& view)
{
    // A non-positive maximum falls back to the TileIterator class default, like its constructor.
    maxTileSize = maxTileSize > 0 ? maxTileSize : TileIterator::kMaxTileSize;

    // Run the task commit functions first, so the values they set are seen below — the same
    // call FramePass::Render() makes before executing tasks, with no GPU side effect.
    taskManager.CommitTaskValues(TaskFlagsBits::kExecutableBit);

    // Ask each post-processing effect for the margin it needs, with its parameters as stored in
    // the task manager. An effect reads the output of the previous ones, so their reaches add up.
    SdfPathVector taskPaths;
    taskManager.GetTaskPaths(TaskFlagsBits::kExecutableBit, /*ignoreDisabled=*/true, taskPaths);

    int requiredMargin = 0;
    for (SdfPath const& taskPath : taskPaths)
    {
        HdTaskSharedPtr const task = taskManager.GetTask(taskPath);
        if (ScreenSpaceKernelEffect const* effect =
                dynamic_cast<ScreenSpaceKernelEffect const*>(task.get()))
        {
            const VtValue params = taskManager.GetTaskValue(taskPath, HdTokens->params);
            const int margin     = std::max(0, effect->ComputeRequiredMargin(view, params));
            // Saturates instead of overflowing on huge margins.
            requiredMargin =
                std::min(requiredMargin, std::numeric_limits<int>::max() - margin) + margin;
        }
    }

    // Cap the margin to a quarter of the maximum tile size, so a tile keeps at least half its
    // width and height (a quarter of its pixels) valid.
    const int marginCap = (maxTileSize / 4) & ~1;

    if (requiredMargin > marginCap)
    {
        // The effects then read pixels the margin does not cover, so the tiled image can show
        // seams at the tile borders. Warned once per process — atomically, since layouts can
        // be computed on different threads — because every subsequent tiling of the same
        // effects would only repeat the message; the uncapped requirement is reported in the
        // layout instead.
        static std::atomic<bool> warned { false };
        if (!warned.exchange(true))
        {
            warned = true;
            TF_WARN(
                "ComputeTileLayout: the post-processing effects require a %d-pixel margin, "
                "more than the %d-pixel cap; the tiles are rendered with the cap, so the "
                "image can show seams at the tile borders.",
                requiredMargin, marginCap);
        }
    }

    // An even margin keeps the tile pixel parity for effects working on 2x2 pixel quads (SSAO).
    int tileMargin = std::min(requiredMargin, marginCap);
    tileMargin     = std::min(tileMargin + (tileMargin & 1), marginCap);

    // Grow the tile size to at least four times the margin, so the valid region of a tile spans
    // at least twice the margin. The hint is clamped to the maximum tile size, instead of being
    // rejected, and rounded down to an even value, which keeps the 2x2 pixel quads of an effect
    // aligned between tiles like the even margin does.
    GfVec2i tileSize = tileSizeHint;
    tileSize[0]      = std::min(std::max(tileSize[0], 4 * tileMargin), maxTileSize) & ~1;
    tileSize[1]      = std::min(std::max(tileSize[1], 4 * tileMargin), maxTileSize) & ~1;

    return { tileMargin, tileSize, requiredMargin };
}

} // namespace HVT_NS
