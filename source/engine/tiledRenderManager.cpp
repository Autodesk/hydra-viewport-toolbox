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

#include <hvt/engine/tiledRenderManager.h>

#include <hvt/engine/depthGuideBuilder.h>
#include <hvt/engine/framePass.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/taskManager.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>
#include <hvt/tasks/ssaoTask.h>
#include <hvt/tasks/tileFramingUtils.h>

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/enums.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/types.h>
#include <pxr/usd/sdf/path.h>

#include <algorithm>
#include <cstring>
#include <optional>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

namespace
{

// Waits for the GPU: an empty blit submitted with WaitUntilCompleted drains everything the
// render callbacks submitted, so the manager owns every wait and the callbacks just render.
void WaitForGpu(Hgi* hgi)
{
    HgiBlitCmdsUniquePtr blitCmds = hgi->CreateBlitCmds();
    hgi->SubmitCmds(blitCmds.get(), HgiSubmitWaitTypeWaitUntilCompleted);
}

// Converts a read-back texture buffer to 8-bit RGBA with the same rounding as the test
// framework's capture, so the pixels match the existing baselines.
bool ConvertToRGBA8(std::vector<uint8_t> const& src, size_t pixelCount, HgiFormat srcFormat,
    std::vector<uint8_t>& rgba)
{
    auto clampToByte = [](float value) -> uint8_t
    { return static_cast<uint8_t>(std::min(255.0f, std::max(0.0f, value * 255.0f + 0.5f))); };

    rgba.resize(pixelCount * 4);
    switch (srcFormat)
    {
    case HgiFormatFloat16Vec4:
    {
        auto const* src16 = reinterpret_cast<GfHalf const*>(src.data());
        for (size_t i = 0; i < pixelCount; ++i)
        {
            rgba[i * 4 + 0] = clampToByte(static_cast<float>(src16[i * 4 + 0]));
            rgba[i * 4 + 1] = clampToByte(static_cast<float>(src16[i * 4 + 1]));
            rgba[i * 4 + 2] = clampToByte(static_cast<float>(src16[i * 4 + 2]));
            rgba[i * 4 + 3] = clampToByte(static_cast<float>(src16[i * 4 + 3]));
        }
        return true;
    }
    case HgiFormatFloat32Vec4:
    {
        auto const* src32 = reinterpret_cast<float const*>(src.data());
        for (size_t i = 0; i < pixelCount; ++i)
        {
            rgba[i * 4 + 0] = clampToByte(src32[i * 4 + 0]);
            rgba[i * 4 + 1] = clampToByte(src32[i * 4 + 1]);
            rgba[i * 4 + 2] = clampToByte(src32[i * 4 + 2]);
            rgba[i * 4 + 3] = clampToByte(src32[i * 4 + 3]);
        }
        return true;
    }
    case HgiFormatUNorm8Vec4:
    {
        std::memcpy(rgba.data(), src.data(), pixelCount * 4);
        return true;
    }
    default:
        TF_CODING_ERROR("TiledRenderManager: the render texture format is not supported by "
                        "the tiled read-back.");
        return false;
    }
}

// Reads one tile's texture back as 8-bit RGBA, in the row order of the backend's textures.
// The raw texture bytes land in src, the converted pixels in tilePixels; both are reused
// across tiles by the caller.
bool ReadBackTile(Hgi* hgi, HgiTextureHandle const& texture, TileContext const& tile,
    std::vector<uint8_t>& src, std::vector<uint8_t>& tilePixels)
{
    if (!texture)
    {
        TF_CODING_ERROR("TiledRenderManager: the render returned no texture.");
        return false;
    }

    const GfVec2i bufferSize(tile.framing.dataWindow.GetWidth(),
        tile.framing.dataWindow.GetHeight());
    HgiTextureDesc const& desc = texture->GetDescriptor();
    if (desc.dimensions[0] != bufferSize[0] || desc.dimensions[1] != bufferSize[1])
    {
        TF_CODING_ERROR(
            "TiledRenderManager: the rendered texture (%d, %d) does not match the tile "
            "framing data window (%d, %d).",
            desc.dimensions[0], desc.dimensions[1], bufferSize[0], bufferSize[1]);
        return false;
    }

    // Reject the unsupported formats before the read-back runs.
    switch (desc.format)
    {
    case HgiFormatFloat16Vec4:
    case HgiFormatFloat32Vec4:
    case HgiFormatUNorm8Vec4:
        break;
    default:
        TF_CODING_ERROR("TiledRenderManager: the render texture format is not supported by "
                        "the tiled read-back.");
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(bufferSize[0]) * bufferSize[1];
    const size_t srcByteSize =
        HgiGetDataSize(desc.format, GfVec3i(bufferSize[0], bufferSize[1], 1));
    src.resize(srcByteSize);

    HgiTextureGpuToCpuOp readBackOp {};
    readBackOp.cpuDestinationBuffer       = src.data();
    readBackOp.destinationBufferByteSize = srcByteSize;
    readBackOp.destinationByteOffset      = 0;
    readBackOp.gpuSourceTexture          = texture;
    readBackOp.mipLevel                  = 0;
    readBackOp.sourceTexelOffset         = GfVec3i(0);
    HgiBlitCmdsUniquePtr blitCmds = hgi->CreateBlitCmds();
    blitCmds->CopyTextureGpuToCpu(readBackOp);
    hgi->SubmitCmds(blitCmds.get(), HgiSubmitWaitTypeWaitUntilCompleted);

    return ConvertToRGBA8(src, pixelCount, desc.format, tilePixels);
}

// True when an enabled SSAO task with ao.isEnabled would consume a depth guide.
bool HasEnabledSSAOTask(TaskManager& taskManager)
{
    SdfPathVector taskPaths;
    taskManager.GetTaskPaths(TaskFlagsBits::kExecutableBit, /*ignoreDisabled=*/true, taskPaths);
    for (SdfPath const& taskPath : taskPaths)
    {
        HdTaskSharedPtr const task = taskManager.GetTask(taskPath);
        if (!dynamic_cast<SSAOTask const*>(task.get()))
        {
            continue;
        }

        const VtValue value = taskManager.GetTaskValue(taskPath, HdTokens->params);
        if (value.IsHolding<SSAOTaskParams>() && value.UncheckedGet<SSAOTaskParams>().ao.isEnabled)
        {
            return true;
        }
    }
    return false;
}

// Ends the guide lifecycle of a render, on every exit path: the guide wired into the SSAO
// parameters is cleared — the client's next interactive frame never renders against an
// export guide — and the builder's reference, partial or complete, is released (the guides
// already handed out stay alive with their holders).
struct GuideGuard
{
    TaskManager* taskManager { nullptr };
    DepthGuideBuilder* builder { nullptr };
    bool wired { false };
    bool begun { false };

    ~GuideGuard()
    {
        if (taskManager && wired)
        {
            SetSSAODepthGuide(*taskManager, nullptr);
        }
        if (builder && begun)
        {
            builder->Reset();
        }
    }
};

} // namespace

TiledRenderManager::TiledRenderManager(FramePass& shadedPass, Hgi* hgi) :
    _shadedPass(&shadedPass), _hgi(hgi)
{
    if (!_hgi)
    {
        TF_CODING_ERROR("TiledRenderManager: the Hgi instance must not be null.");
        return;
    }

    // The builder persists across Render calls, so its GPU reduction resources are created
    // once.
    _builder = std::make_unique<DepthGuideBuilder>(_hgi);
}

TiledRenderManager::~TiledRenderManager() = default;

RenderResult TiledRenderManager::Render(Settings const& settings, Hooks const& hooks)
{
    _lastLayout = TileLayout {};
    _lastGuide.reset();

    if (!_shadedPass || !_hgi || !_builder)
    {
        TF_CODING_ERROR("TiledRenderManager: no shaded frame pass or Hgi instance.");
        return { {}, Status::Failed };
    }
    if (!_shadedPass->IsInitialized())
    {
        TF_CODING_ERROR("TiledRenderManager: the shaded frame pass is not initialized.");
        return { {}, Status::Failed };
    }
    if (settings.imageSize[0] <= 0 || settings.imageSize[1] <= 0)
    {
        TF_CODING_ERROR("TiledRenderManager: the image size (%d, %d) must be positive.",
            settings.imageSize[0], settings.imageSize[1]);
        return { {}, Status::Failed };
    }
    TaskManager* const taskManager = _shadedPass->GetTaskManager().get();
    if (!taskManager)
    {
        TF_CODING_ERROR("TiledRenderManager: the shaded frame pass has no task manager.");
        return { {}, Status::Failed };
    }

    // The planning view: the client's rendering architecture holds it.
    if (settings.view.imageResolution != settings.imageSize)
    {
        TF_CODING_ERROR("TiledRenderManager: settings.view's imageResolution must equal "
                        "settings.imageSize.");
        return { {}, Status::Failed };
    }
    if (!hooks.renderShadedTile)
    {
        TF_CODING_ERROR("TiledRenderManager: the renderShadedTile hook is required — the "
                        "manager never drives a frame pass; FramePassTileRenderer provides "
                        "one for a plain frame pass.");
        return { {}, Status::Failed };
    }
    const ScreenSpaceKernelEffect::MarginContext view = settings.view;

    // Flush the task commit functions, so the sweep decision and the layout below see the
    // values they set. ComputeTileLayout flushes again; the commit functions are idempotent.
    taskManager->CommitTaskValues(TaskFlagsBits::kExecutableBit);

    // The guide this render wires is cleared from the SSAO parameters on every exit path, and
    // the builder's reference is released.
    GuideGuard guideGuard;
    guideGuard.taskManager = taskManager;
    guideGuard.builder     = _builder.get();

    // The depth guide sweep: only when a live SSAO task consumes it.
    if (settings.depthGuide && HasEnabledSSAOTask(*taskManager))
    {
        if (!hooks.renderSweepTile)
        {
            TF_CODING_ERROR("TiledRenderManager: the renderSweepTile hook is required when "
                            "a guide is built — the manager never drives a frame pass; "
                            "FramePassTileRenderer provides one.");
            return { {}, Status::Failed };
        }

        // No stale guide doubles the memory while the new one is built.
        SetSSAODepthGuide(*taskManager, nullptr);

        const int scale = settings.depthGuide->scale > 0 ? settings.depthGuide->scale
            : DepthGuideBuilder::ChooseScale(
                settings.imageSize, settings.depthGuide->budgetBytes);
        if (scale <= 0)
        {
            TF_CODING_ERROR("TiledRenderManager: no depth guide scale fits the image (%d, %d) "
                            "within the budget.",
                settings.imageSize[0], settings.imageSize[1]);
            return { {}, Status::Failed };
        }

        // The sweep tile size: the hint grown to the sweep margin's needs, clamped to the
        // maximum tile size and rounded down to even, like the shaded tile size.
        const int sweepMargin = DepthGuideBuilder::GetSweepMargin(scale);
        GfVec2i sweepTileSize = settings.tileSizeHint;
        sweepTileSize[0] = std::min(std::max(sweepTileSize[0], 2 * sweepMargin + 2),
            settings.maxTileSize) & ~1;
        sweepTileSize[1] = std::min(std::max(sweepTileSize[1], 2 * sweepMargin + 2),
            settings.maxTileSize) & ~1;

        TileIterator sweepIterator(settings.maxTileSize);
        if (!sweepIterator.Initialize(settings.imageSize, sweepMargin, sweepTileSize))
        {
            TF_CODING_ERROR("TiledRenderManager: no sweep tile size fits the image (%d, %d) "
                            "within the maximum tile size %d.",
                settings.imageSize[0], settings.imageSize[1], settings.maxTileSize);
            return { {}, Status::Failed };
        }

        if (!_builder->Begin(settings.imageSize, scale))
        {
            return { {}, Status::Failed }; // Begin posted the coding error.
        }
        guideGuard.begun = true;

        const unsigned int sweepCount = sweepIterator.GetNumberOfTiles();
        for (unsigned int index = 0; index < sweepCount; ++index)
        {
            TileContext const sweepTile = sweepIterator.Next();

            const HgiTextureHandle depthTexture = hooks.renderSweepTile(sweepTile);
            WaitForGpu(_hgi);
            if (!_builder->AccumulateTile(sweepTile, depthTexture))
            {
                return { {}, Status::Failed }; // The coding error was posted.
            }

            if (hooks.progress && !hooks.progress(Phase::Sweep, index + 1, sweepCount))
            {
                return { {}, Status::Cancelled };
            }
        }

        if (!_builder->IsComplete())
        {
            TF_CODING_ERROR("TiledRenderManager: the sweep left guide texels unwritten.");
            return { {}, Status::Failed };
        }

        // The guide is only ever read from here on; the Vulkan backend needs the explicit
        // transition. This is the epilogue of DepthGuideBuilder::Build, driven directly here
        // so the sweep can be cancelled and go through the client's hooks.
        _lastGuide = _builder->GetGuide();
        _lastGuide->GetTexture()->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
        SetSSAODepthGuide(*taskManager, _lastGuide);
        guideGuard.wired = true;
    }

    // The tile layout, from the effects of the flushed parameters.
    _lastLayout =
        ComputeTileLayout(*taskManager, settings.tileSizeHint, settings.maxTileSize, view);
    TileIterator iterator(settings.maxTileSize);
    if (!iterator.Initialize(settings.imageSize, _lastLayout.margin, _lastLayout.tileSize))
    {
        TF_CODING_ERROR("TiledRenderManager: the tile layout is invalid for the iterator's "
                        "maximum tile size.");
        return { {}, Status::Failed };
    }

    std::optional<TileCompositor> compositor;
    if (!hooks.tileOutput)
    {
        compositor.emplace(settings.imageSize);
    }
    std::vector<uint8_t> readBackBuffer; // The raw texture bytes, reused across tiles.
    std::vector<uint8_t> tilePixels;     // The converted RGBA8 pixels, reused across tiles.
    const bool isTopDown = IsTopDownTextureRowOrder(_hgi);

    const unsigned int tileCount = iterator.GetNumberOfTiles();
    for (unsigned int index = 0; index < tileCount; ++index)
    {
        TileContext const tile = iterator.Next();

        const HgiTextureHandle colorTexture = hooks.renderShadedTile(tile);
        WaitForGpu(_hgi);
        if (!ReadBackTile(_hgi, colorTexture, tile, readBackBuffer, tilePixels))
        {
            return { {}, Status::Failed }; // The coding error was posted.
        }

        if (hooks.tileOutput)
        {
            hooks.tileOutput(tile, tilePixels.data(), isTopDown);
        }
        else if (!compositor->CompositeTile(tile, tilePixels.data(), isTopDown))
        {
            return { {}, Status::Failed }; // The coding error was posted.
        }

        if (hooks.progress && !hooks.progress(Phase::Tiles, index + 1, tileCount))
        {
            return { {}, Status::Cancelled };
        }
    }

    if (hooks.tileOutput)
    {
        return { {}, Status::Completed }; // The client owns the image.
    }
    return { compositor->TakeImage(), Status::Completed };
}

} // namespace HVT_NS
