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
#include <hvt/tasks/screenSpaceKernelEffect.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#pragma clang diagnostic ignored "-Wextra-semi"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wgnu-anonymous-struct"
#pragma clang diagnostic ignored "-Wnested-anon-types"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#pragma clang diagnostic ignored "-Wdeprecated-copy"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4003)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcpp"
#endif
// HgiTextureHandle, the render hooks' return type.
#include <pxr/imaging/hgi/texture.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
// clang-format on

#include <pxr/base/gf/vec2i.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

PXR_NAMESPACE_OPEN_SCOPE
class Hgi;
PXR_NAMESPACE_CLOSE_SCOPE

namespace HVT_NS
{

class DepthGuideBuilder;
class TaskManager;

/// Orchestrates a tiled render of an image too large (or inconvenient) for a single render
/// buffer: plans the tiles from the post-processing effects of the task manager, optionally
/// builds the SSAO depth guide with a depth-only prepass, renders every tile, and composites the
/// valid regions of the tiles into one full-resolution image — or hands each tile's read-back
/// pixels to a client hook, for client-managed composition.
///
/// The manager owns the sequence, not the rendering. Clients sit on layers above the frame
/// pass — Revit/ARG draws through RhSceneRendererUnit::draw(), on its own engine — so every
/// render goes through a client hook that returns the texture it rendered, and the task manager
/// is the planning handle: it carries the effects, their commit functions and the guide wiring.
/// HVT's own clients render through the same hooks, filled from FramePassTileRenderer; the
/// manager itself never drives a frame pass. Everything on the frame pass params (lights,
/// material, ambient, section planes, AOVs, color space, background, presentation) stays the
/// client's.
class HVT_API TiledRenderManager
{
public:
    /// The outcome of a tiled render.
    enum class Status
    {
        Completed, ///< Every tile was rendered and composited (or handed to tileOutput).
        Cancelled, ///< A progress hook stopped the render; any handed-over tiles must be discarded.
        Failed     ///< A failure; the reason and a message say which.
    };

    /// Why a render failed; None for the other statuses.
    enum class FailureReason
    {
        None,
        InvalidSettings,
        MissingShadedHook,
        MissingDepthPrepassHook,
        RenderReturnedNoTexture,
        TextureMismatch,
        UnsupportedTextureFormat,
        DepthPrepassFailed,
        LayoutInvalid
    };

    /// The result of Render.
    struct RenderResult
    {
        /// The composited image: empty when tileOutput is set (the client owns the image), or
        /// when the render was cancelled or failed.
        TiledImage image;
        /// What happened.
        Status status { Status::Failed };
        /// Why a failed render failed; None for the other statuses.
        FailureReason reason { FailureReason::None };
        /// A short message describing a failure; empty for the other statuses. The matching
        /// coding error carries the same detail.
        std::string message;
        /// The tile layout the render used, for introspection.
        TileLayout layout;

        /// Returns true when the render completed.
        explicit operator bool() const { return status == Status::Completed; }
    };

    /// The phase a tile is rendered in.
    enum class Phase
    {
        DepthPrepass, ///< The depth-only tiles that fill the depth guide.
        Tiles         ///< Shaded tiles.
    };

    /// The input of the render hooks: the tile to render, the phase it belongs to, and the
    /// planning view (never null). A struct, so new fields can be added without breaking hook
    /// implementations.
    struct TileRenderRequest
    {
        /// The tile to render, with its full-image position and framing.
        TileContext tile;
        /// The phase the tile belongs to.
        Phase phase { Phase::Tiles };
        /// The planning view of the render, given per call — a hook never captures a stale
        /// view. Never null.
        ScreenSpaceKernelEffect::MarginContext const* view { nullptr };
    };

    /// Renders one tile through the client's rendering architecture and returns the texture
    /// it rendered into: the resolved color AOV for a shaded tile, the resolved depth AOV for
    /// a prepass tile. The manager reads back and reduces that texture — never
    /// FramePass::GetRenderTexture, which only sees the frame pass's own engine, while
    /// clients like Revit render on theirs (RhViewportPipeline::draw / getTargetTexture).
    /// The tile must be rendered with tile.framing whenever a post-processing effect or the
    /// guide is active: SSAO addresses the guide and keys its sampling pattern on the
    /// full-image framing (ssaoTask.cpp). The manager waits for the GPU after the callback
    /// returns, so the callback must not. The returned handle must stay valid until the
    /// hook's next call: the read-back happens after the callback returns.
    using RenderTileFn = std::function<PXR_NS::HgiTextureHandle(TileRenderRequest const& request)>;

    /// The depth guide options (see DepthGuideBuilder).
    struct DepthGuideSettings
    {
        /// The guide downsampling scale; a non-positive value chooses the smallest of
        /// {1, 2, 4} that fits the budget and the maximum texture dimension. When none fits —
        /// a very large image with a small budget — the render fails: raise the budget or
        /// set the scale explicitly.
        int scale { 4 };
        /// The guide memory budget used when the scale is chosen automatically.
        size_t budgetBytes { 64 << 20 };
    };

    /// The parameters of one tiled render.
    struct Settings
    {
        /// The full image size, in pixels.
        PXR_NS::GfVec2i imageSize { 0, 0 };
        /// The desired tile render buffer size, in pixels; grown to at least four times the
        /// effect margin, clamped to the maximum tile size. Also the prepass tile size hint,
        /// grown to the prepass margin's needs and clamped the same way.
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

    /// Optional hook called after each prepass tile is reduced and each shaded tile is output
    /// or composited. Return false to cancel the render — mid-prepass included; Render then
    /// clears the guide and returns Status::Cancelled.
    using ProgressFn = std::function<bool(Phase phase, unsigned int index, unsigned int count)>;

    /// The hooks of one tiled render; the render hooks are the only rendering the manager
    /// ever sees.
    struct Hooks
    {
        /// Renders one shaded tile through the client's rendering architecture and returns
        /// the resolved color texture (see RenderTileFn). Required: the manager never drives
        /// a frame pass — fill it from FramePassTileRenderer for a plain frame pass.
        RenderTileFn renderShadedTile;
        /// Renders one depth-only prepass tile through the client's architecture and returns
        /// the resolved depth texture. Required when a guide is built: clients whose
        /// architecture adds depth-writing tasks a preset pass would not run (e.g. Revit's
        /// DirectContext3D) render the prepass through their own draw path, which also sets
        /// what their tasks need (RhDirectContextTask::SetCurrentScene).
        RenderTileFn renderDepthPrepassTile;
        /// Called with each tile's pixels; switches the manager to client-managed composition
        /// (see TileOutputFn).
        TileOutputFn tileOutput;
        /// Called after each prepass or shaded tile (see ProgressFn).
        ProgressFn progress;
    };

    /// Constructor.
    /// \param taskManager The task manager holding the effects, their commit functions and
    /// the guide wiring: the manager's planning handle. It must outlive the manager.
    /// \param hgi The Hgi instance the guide texture and the read-back run on.
    explicit TiledRenderManager(TaskManager& taskManager, PXR_NS::Hgi* hgi);
    ~TiledRenderManager();

    TiledRenderManager(TiledRenderManager const&)            = delete;
    TiledRenderManager& operator=(TiledRenderManager const&) = delete;

    /// Runs the whole workflow. The SSAO guide this render builds is cleared from the task
    /// parameters on every exit path; when a prepass runs, any guide already in the task
    /// parameters is replaced first. Must be called with the GPU context current (on GL, the
    /// context current and the core-profile VAO bound).
    RenderResult Render(Settings const& settings, Hooks const& hooks = {});

private:
    /// The task manager: the planning handle.
    TaskManager* _taskManager { nullptr };
    /// The Hgi instance the guide texture and the read-back run on.
    PXR_NS::Hgi* _hgi { nullptr };
    /// The guide builder, persistent so its GPU reduction resources are created once.
    std::unique_ptr<DepthGuideBuilder> _builder;
};

} // namespace HVT_NS
