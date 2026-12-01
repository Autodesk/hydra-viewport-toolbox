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
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

namespace
{

// Waits for the GPU: a memory-barrier blit submitted with WaitUntilCompleted drains everything
// the render callbacks submitted — every backend skips an empty submit, a barrier gives it an
// op to wait on — so the manager owns every wait and the callbacks just render.
void WaitForGpu(Hgi* hgi)
{
    HgiBlitCmdsUniquePtr blitCmds = hgi->CreateBlitCmds();
    blitCmds->InsertMemoryBarrier(HgiMemoryBarrierAll);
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
        return false;
    }
}

// Reads one tile's texture back as 8-bit RGBA, in the row order of the backend's textures.
// The raw texture bytes land in src, the converted pixels in tilePixels; both are reused
// across tiles by the caller. The failure reason says why a false came back.
bool ReadBackTile(Hgi* hgi, HgiTextureHandle const& texture, TileContext const& tile,
    std::vector<uint8_t>& src, std::vector<uint8_t>& tilePixels,
    TiledRenderManager::FailureReason* reason)
{
    if (!texture)
    {
        *reason = TiledRenderManager::FailureReason::RenderReturnedNoTexture;
        return false;
    }

    const GfVec2i bufferSize(tile.framing.dataWindow.GetWidth(),
        tile.framing.dataWindow.GetHeight());
    const HgiTextureDesc& desc = texture->GetDescriptor();
    if (desc.dimensions[0] != bufferSize[0] || desc.dimensions[1] != bufferSize[1])
    {
        TF_CODING_ERROR(
            "TiledRenderManager: the rendered texture (%d, %d) does not match the tile "
            "framing data window (%d, %d).",
            desc.dimensions[0], desc.dimensions[1], bufferSize[0], bufferSize[1]);
        *reason = TiledRenderManager::FailureReason::TextureMismatch;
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
        *reason = TiledRenderManager::FailureReason::UnsupportedTextureFormat;
        return false;
    }

    const size_t pixelCount = static_cast<size_t>(bufferSize[0]) * bufferSize[1];
    const size_t srcByteSize =
        HgiGetDataSize(desc.format, GfVec3i(bufferSize[0], bufferSize[1], 1));
    src.resize(srcByteSize);

    HgiTextureGpuToCpuOp readBackOp {};
    readBackOp.cpuDestinationBuffer      = src.data();
    readBackOp.destinationBufferByteSize = srcByteSize;
    readBackOp.destinationByteOffset     = 0;
    readBackOp.gpuSourceTexture          = texture;
    readBackOp.mipLevel                  = 0;
    readBackOp.sourceTexelOffset         = GfVec3i(0);
    HgiBlitCmdsUniquePtr blitCmds = hgi->CreateBlitCmds();
    blitCmds->CopyTextureGpuToCpu(readBackOp);
    hgi->SubmitCmds(blitCmds.get(), HgiSubmitWaitTypeWaitUntilCompleted);

    if (!ConvertToRGBA8(src, pixelCount, desc.format, tilePixels))
    {
        // ConvertToRGBA8 only fails on the formats rejected above.
        *reason = TiledRenderManager::FailureReason::UnsupportedTextureFormat;
        return false;
    }
    return true;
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

TiledRenderManager::TiledRenderManager(TaskManager& taskManager, Hgi* hgi) :
    _taskManager(&taskManager), _hgi(hgi)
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

TiledRenderManager::RenderResult TiledRenderManager::Render(
    Settings const& settings, Hooks const& hooks)
{
    RenderResult result;

    // A local helper to fail: posts nothing by itself, the callers post the coding error.
    auto fail = [&result](FailureReason reason, std::string message)
    {
        result.status  = Status::Failed;
        result.reason  = reason;
        result.message = std::move(message);
        return result;
    };

    if (!_taskManager || !_hgi || !_builder)
    {
        TF_CODING_ERROR("TiledRenderManager: no task manager or Hgi instance.");
        return fail(FailureReason::InvalidSettings, "no task manager or Hgi instance");
    }
    if (settings.imageSize[0] <= 0 || settings.imageSize[1] <= 0)
    {
        TF_CODING_ERROR("TiledRenderManager: the image size (%d, %d) must be positive.",
            settings.imageSize[0], settings.imageSize[1]);
        return fail(FailureReason::InvalidSettings, "the image size must be positive");
    }
    if (settings.view.imageResolution != settings.imageSize)
    {
        TF_CODING_ERROR("TiledRenderManager: settings.view's imageResolution must equal "
                        "settings.imageSize.");
        return fail(FailureReason::InvalidSettings,
            "settings.view's imageResolution must equal settings.imageSize");
    }
    // A non-positive maximum tile size falls back to the TileIterator class default, and a
    // non-positive tile size hint to the Settings default — the same fallback TileIterator
    // applies — so the prepass sizing and the layout below see valid values on every path,
    // not only on the paths that clamp.
    const int maxTileSize =
        settings.maxTileSize > 0 ? settings.maxTileSize : TileIterator::kMaxTileSize;
    GfVec2i tileSizeHint = settings.tileSizeHint;
    tileSizeHint[0]      = tileSizeHint[0] > 0 ? tileSizeHint[0] : 256;
    tileSizeHint[1]      = tileSizeHint[1] > 0 ? tileSizeHint[1] : 256;
    if (!hooks.renderShadedTile)
    {
        TF_CODING_ERROR("TiledRenderManager: the renderShadedTile hook is required — the "
                        "manager never drives a frame pass; FramePassTileRenderer provides "
                        "one for a plain frame pass.");
        return fail(FailureReason::MissingShadedHook, "the renderShadedTile hook is required");
    }

    // The planning view: the client's rendering architecture holds it.
    const ScreenSpaceKernelEffect::MarginContext view = settings.view;

    // Flush the task commit functions, so the prepass decision and the layout below see the
    // values they set. ComputeTileLayout flushes again; the commit functions are idempotent.
    _taskManager->CommitTaskValues(TaskFlagsBits::kExecutableBit);

    // The guide this render wires is cleared from the SSAO parameters on every exit path, and
    // the builder's reference is released.
    GuideGuard guideGuard;
    guideGuard.taskManager = _taskManager;
    guideGuard.builder     = _builder.get();

    // The depth guide prepass: only when a live SSAO task consumes it.
    if (settings.depthGuide && HasEnabledSSAOTask(*_taskManager))
    {
        if (!hooks.renderDepthPrepassTile)
        {
            TF_CODING_ERROR("TiledRenderManager: the renderDepthPrepassTile hook is required when "
                            "a guide is built — the manager never drives a frame pass; "
                            "FramePassTileRenderer provides one.");
            return fail(FailureReason::MissingDepthPrepassHook,
                "the renderDepthPrepassTile hook is required when a guide is built");
        }

        // No stale guide doubles the memory while the new one is built.
        SetSSAODepthGuide(*_taskManager, nullptr);

        const int scale = settings.depthGuide->scale > 0 ? settings.depthGuide->scale
            : DepthGuideBuilder::ChooseScale(
                settings.imageSize, settings.depthGuide->budgetBytes);
        if (scale <= 0)
        {
            TF_CODING_ERROR("TiledRenderManager: no depth guide scale fits the image (%d, %d) "
                            "within the budget.",
                settings.imageSize[0], settings.imageSize[1]);
            return fail(FailureReason::InvalidSettings, "no depth guide scale fits the budget");
        }

        // The prepass tile size: the hint grown to the prepass margin's needs, clamped to the
        // maximum tile size and rounded down to even, like the shaded tile size.
        const int prepassMargin = DepthGuideBuilder::GetDepthPrepassMargin(scale);
        GfVec2i prepassTileSize = tileSizeHint;
        prepassTileSize[0] =
            std::min(std::max(prepassTileSize[0], 2 * prepassMargin + 2), maxTileSize) & ~1;
        prepassTileSize[1] =
            std::min(std::max(prepassTileSize[1], 2 * prepassMargin + 2), maxTileSize) & ~1;

        TileIterator prepassIterator(maxTileSize);
        if (!prepassIterator.Initialize(settings.imageSize, prepassMargin, prepassTileSize))
        {
            TF_CODING_ERROR("TiledRenderManager: no prepass tile size fits the image (%d, %d) "
                            "within the maximum tile size %d.",
                settings.imageSize[0], settings.imageSize[1], maxTileSize);
            return fail(FailureReason::InvalidSettings, "no prepass tile size fits the image");
        }

        if (!_builder->Begin(settings.imageSize, scale))
        {
            return fail(FailureReason::DepthPrepassFailed, "the guide allocation failed");
        }
        guideGuard.begun = true;

        const unsigned int prepassCount = prepassIterator.GetNumberOfTiles();
        for (unsigned int index = 0; index < prepassCount; ++index)
        {
            TileContext const prepassTile = prepassIterator.Next();

            TileRenderRequest request;
            request.tile  = prepassTile;
            request.phase = Phase::DepthPrepass;
            request.view  = &view;

            const HgiTextureHandle depthTexture = hooks.renderDepthPrepassTile(request);
            WaitForGpu(_hgi);
            if (!depthTexture)
            {
                TF_CODING_ERROR("TiledRenderManager: the prepass render returned no texture.");
                return fail(FailureReason::RenderReturnedNoTexture,
                    "the prepass render returned no texture");
            }
            if (!_builder->AccumulateTile(prepassTile, depthTexture))
            {
                return fail(FailureReason::DepthPrepassFailed, "the prepass reduction failed");
            }

            if (hooks.progress && !hooks.progress(Phase::DepthPrepass, index + 1, prepassCount))
            {
                result.status = Status::Cancelled;
                return result;
            }
        }

        if (!_builder->IsComplete())
        {
            TF_CODING_ERROR("TiledRenderManager: the prepass left guide texels unwritten.");
            return fail(FailureReason::DepthPrepassFailed, "the prepass left guide texels unwritten");
        }

        // The guide is only ever read from here on; the Vulkan backend needs the explicit
        // transition. This is the epilogue of DepthGuideBuilder::Build, driven directly here
        // so the prepass can be cancelled and go through the client's hooks.
        const DepthGuidePtr guide = _builder->GetGuide();
        guide->GetTexture()->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
        SetSSAODepthGuide(*_taskManager, guide);
        guideGuard.wired = true;
    }

    // The tile layout, from the effects of the flushed parameters.
    result.layout = ComputeTileLayout(*_taskManager, tileSizeHint, maxTileSize, view);
    TileIterator iterator(maxTileSize);
    if (!iterator.Initialize(settings.imageSize, result.layout.margin, result.layout.tileSize))
    {
        TF_CODING_ERROR("TiledRenderManager: the tile layout is invalid for the iterator's "
                        "maximum tile size.");
        return fail(FailureReason::LayoutInvalid, "the tile layout is invalid");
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

        TileRenderRequest request;
        request.tile  = tile;
        request.phase = Phase::Tiles;
        request.view  = &view;

        const HgiTextureHandle colorTexture = hooks.renderShadedTile(request);
        WaitForGpu(_hgi);
        FailureReason readBackReason = FailureReason::None;
        if (!ReadBackTile(
                _hgi, colorTexture, tile, readBackBuffer, tilePixels, &readBackReason))
        {
            if (readBackReason == FailureReason::TextureMismatch)
            {
                // ReadBackTile posted the coding error with the sizes.
                return fail(readBackReason, "a returned texture does not match its tile");
            }
            if (readBackReason == FailureReason::UnsupportedTextureFormat)
            {
                return fail(readBackReason, "a returned texture's format is unsupported");
            }
            TF_CODING_ERROR("TiledRenderManager: the render returned no texture.");
            return fail(readBackReason, "the render returned no texture");
        }

        if (hooks.tileOutput)
        {
            hooks.tileOutput(tile, tilePixels.data(), isTopDown);
        }
        else if (!compositor->CompositeTile(tile, tilePixels.data(), isTopDown))
        {
            // CompositeTile posted the coding error.
            return fail(FailureReason::TextureMismatch, "a tile was rejected by the composite");
        }

        if (hooks.progress && !hooks.progress(Phase::Tiles, index + 1, tileCount))
        {
            result.status = Status::Cancelled;
            return result;
        }
    }

    if (hooks.tileOutput)
    {
        result.status = Status::Completed; // The client owns the image.
        return result;
    }
    result.image  = compositor->TakeImage();
    result.status = Status::Completed;
    return result;
}

} // namespace HVT_NS
