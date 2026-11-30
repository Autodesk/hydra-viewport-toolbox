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

#include <hvt/engine/tileCompositor.h>
#include <hvt/engine/tileIterator.h>
#include <hvt/engine/tileLayout.h>
#include <hvt/tasks/depthGuide.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>

#include <pxr/base/gf/vec2i.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

PXR_NAMESPACE_OPEN_SCOPE
class Hgi;
PXR_NAMESPACE_CLOSE_SCOPE

namespace HVT_NS
{

class DepthGuideBuilder;
class FramePass;

/// The outcome of a tiled render.
enum class Status
{
    Completed, ///< Every tile was rendered and composited (or handed to tileOutput).
    Cancelled, ///< A progress hook stopped the render; any handed-over tiles must be discarded.
    Failed     ///< Invalid settings or a failure; a coding error was posted.
};

/// The result of TiledRenderManager::Render.
struct RenderResult
{
    /// The composited image: empty when tileOutput is set (the client owns the image), or
    /// when the render was cancelled or failed.
    TiledImage image;
    /// What happened.
    Status status { Status::Failed };

    /// Returns true when the render completed.
    explicit operator bool() const { return status == Status::Completed; }
};

/// Orchestrates a tiled render of an image too large (or inconvenient) for a single render
/// buffer: plans the tiles from the post-processing effects of the shaded frame pass, optionally
/// builds the SSAO depth guide with a depth-only sweep, renders every tile, and composites the
/// valid regions of the tiles into one full-resolution image — or hands each tile's read-back
/// pixels to a client hook, for client-managed composition.
///
/// The manager owns the sequence, not the rendering. Clients sit on layers above the frame
/// pass — Revit/ARG draws through RhSceneRendererUnit::draw(), on its own engine — so every
/// render goes through a client hook that returns the texture it rendered, and the shaded
/// frame pass is a planning handle: it carries the task manager used for the commit flush,
/// ComputeTileLayout and SetSSAODepthGuide. HVT's own clients render through the same hooks,
/// filled from FramePassTileRenderer; the manager itself never drives a frame pass.
/// Everything on the shaded pass params (lights, material, ambient, section planes, AOVs,
/// color space, background, presentation) stays the client's.
class HVT_API TiledRenderManager
{
public:
    /// Renders one tile through the client's rendering architecture and returns the texture
    /// it rendered into: the resolved color AOV for a shaded tile, the resolved depth AOV for
    /// a sweep tile. The manager reads back and reduces that texture — never
    /// FramePass::GetRenderTexture, which only sees the frame pass's own engine, while
    /// clients like Revit render on theirs (RhViewportPipeline::draw / getTargetTexture).
    /// The tile must be rendered with tile.framing whenever a post-processing effect or the
    /// guide is active: SSAO addresses the guide and keys its sampling pattern on the
    /// full-image framing (ssaoTask.cpp). The manager waits for the GPU after the callback
    /// returns, so the callback must not.
    using RenderTileFn = std::function<PXR_NS::HgiTextureHandle(TileContext const& tile)>;

    /// The depth guide options (see DepthGuideBuilder).
    struct DepthGuideSettings
    {
        /// The guide downsampling scale; 0 chooses the smallest of {1, 2, 4} that fits the
        /// budget and the maximum texture dimension.
        int scale { 4 };
        /// The guide memory budget used when scale is 0.
        size_t budgetBytes { 64 << 20 };
    };

    /// The parameters of one tiled render.
    struct Settings
    {
        /// The full image size, in pixels.
        PXR_NS::GfVec2i imageSize { 0, 0 };
        /// The desired tile render buffer size, in pixels; grown to at least four times the
        /// effect margin, clamped to the maximum tile size. Also the sweep tile size hint,
        /// grown to the sweep margin's needs and clamped the same way.
        PXR_NS::GfVec2i tileSizeHint { 256, 256 };
        /// The largest tile size accepted, in pixels; also given to the manager's tile
        /// iterators, which silently reject a larger layout.
        int maxTileSize { TileIterator::kMaxTileSize };
        /// The planning view (a MarginContext: matrices, window policy, world extent; its
        /// imageResolution must equal imageSize). Required: the client's rendering
        /// architecture holds the view — FramePassTileRenderer::MakeMarginContext builds it
        /// from a frame pass's params.
        ScreenSpaceKernelEffect::MarginContext view;
        /// The depth guide; when unset, no guide is built, and the tile margin covers the
        /// full reach of the effects (e.g. the SSAO sample radius) — unless the task
        /// parameters already hold a guide the client stored itself, which the layout then
        /// accounts for. When set, the guide is built only if an enabled SSAO task consumes
        /// it; any guide already in the task parameters is then replaced, and cleared at the
        /// end of the render.
        std::optional<DepthGuideSettings> depthGuide;
    };

    /// Optional hook receiving each rendered tile's read-back pixels: 8-bit RGBA, in the row
    /// order reported by isTopDownRowOrder, tile.framing.dataWindow giving the tile
    /// dimensions. When set, the manager performs no composite and allocates no full image —
    /// the client owns the image management — and Render returns an empty image with
    /// Status::Completed. The pixels are only valid during the call (the read-back buffer is
    /// reused). On Status::Cancelled the client must discard what it received.
    using TileOutputFn = std::function<void(
        TileContext const& tile, uint8_t const* tilePixels, bool isTopDownRowOrder)>;

    /// The phase a tiled render is in.
    enum class Phase
    {
        Sweep, ///< Depth-guide sweep tiles.
        Tiles  ///< Shaded tiles.
    };

    /// Optional hook called after each sweep tile is reduced and each shaded tile is output
    /// or composited. Return false to cancel the render — mid-sweep included; Render then
    /// clears the guide and returns Status::Cancelled.
    using ProgressFn = std::function<bool(Phase phase, unsigned int index, unsigned int count)>;

    /// The hooks of one tiled render; the render hooks are the only rendering the
    /// manager ever sees.
    struct Hooks
    {
        /// Renders one shaded tile through the client's rendering architecture and returns
        /// the resolved color texture (see RenderTileFn). Required: the manager never drives
        /// a frame pass — fill it from FramePassTileRenderer for a plain frame pass.
        RenderTileFn renderShadedTile;
        /// Renders one depth-only sweep tile through the client's architecture and returns
        /// the resolved depth texture. Required when a guide is built: clients whose
        /// architecture adds depth-writing tasks a preset pass would not run (e.g. Revit's
        /// DirectContext3D) render the sweep through their own draw path, which also sets
        /// what their tasks need (RhDirectContextTask::SetCurrentScene).
        RenderTileFn renderSweepTile;
        /// Called with each tile's pixels; switches the manager to client-managed composition
        /// (see TileOutputFn).
        TileOutputFn tileOutput;
        /// Called after each sweep or shaded tile (see ProgressFn).
        ProgressFn progress;
    };

    /// Constructor.
    /// \param shadedPass The frame pass whose task manager holds the effects and their
    /// commit functions: the manager's planning handle. The pass must outlive the manager —
    /// FramePassPtr is a unique_ptr, so the manager borrows the pass instead.
    /// \param hgi The Hgi instance the guide texture and the read-back run on.
    explicit TiledRenderManager(FramePass& shadedPass, PXR_NS::Hgi* hgi);
    ~TiledRenderManager();

    TiledRenderManager(TiledRenderManager const&)            = delete;
    TiledRenderManager& operator=(TiledRenderManager const&) = delete;

    /// Runs the whole workflow. The SSAO guide this render builds is cleared from the task
    /// parameters on every exit path; when a sweep runs, any guide already in the task
    /// parameters is replaced first. Must be called with the GPU context current (on GL, the
    /// context current and the core-profile VAO bound).
    RenderResult Render(Settings const& settings, Hooks const& hooks = {});

    /// Returns the tile layout of the last Render, for introspection.
    TileLayout GetTileLayout() const { return _lastLayout; }
    /// Returns the depth guide of the last Render, or null when none was built. The guide is
    /// cleared from the task parameters at exit; this accessor keeps it alive for
    /// introspection only.
    DepthGuidePtr GetDepthGuide() const { return _lastGuide; }

private:
    /// The shaded frame pass: the planning handle.
    FramePass* _shadedPass { nullptr };
    /// The Hgi instance the guide texture and the read-back run on.
    PXR_NS::Hgi* _hgi { nullptr };
    /// The guide builder, persistent so its GPU reduction resources are created once.
    std::unique_ptr<DepthGuideBuilder> _builder;

    /// The tile layout of the last Render.
    TileLayout _lastLayout;
    /// The depth guide of the last Render, kept alive for introspection.
    DepthGuidePtr _lastGuide;
};

} // namespace HVT_NS
