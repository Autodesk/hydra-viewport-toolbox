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

#include <hvt/engine/tiledRenderManager.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>

#include <memory>

namespace HVT_NS
{

class FramePass;

/// The frame-pass implementation of the tiled render hooks, for clients that render with the
/// frame passes themselves — the plain-HVT counterpart to a client like Revit/ARG, which
/// renders through its own layers. Everything HVT-specific about driving a frame pass for a
/// tiled render lives here, once: the manager itself only ever calls the hooks.
///
/// The shaded-tile hook sets the tile framing and render buffer size on the shaded pass,
/// renders, and returns the pass's resolved color texture; the pass's framing and render
/// buffer size on hook entry are restored after every tile, so the pass is never left in its
/// tile state. The prepass-tile hook drives a DepthOnly-preset pass created on the shaded
/// pass's render index, configured from the planning view and the shaded pass's depth inputs
/// at every tile, and returns its resolved depth texture.
///
/// Each hook renders one frame per tile — the Storm model; progressive delegates would need
/// a convergence loop. The prepass keeps its tile-sized depth buffers until the renderer
/// is destroyed: destroy the renderer after an export to release them.
///
/// \code
/// hvt::TiledRenderManager tiled(*sceneFramePass->GetTaskManager(), hgi);
/// hvt::FramePassTileRenderer tiles(*sceneFramePass);
///
/// hvt::TiledRenderManager::Settings settings;
/// settings.imageSize   = imageSize;
/// settings.view        = tiles.MakeMarginContext(imageSize);
/// settings.depthGuide = { /*scale=*/4 };
///
/// hvt::TiledRenderManager::Hooks hooks;
/// hooks.renderShadedTile      = tiles.MakeShadedTileHook();
/// hooks.renderDepthPrepassTile = tiles.MakeDepthPrepassTileHook();
///
/// const hvt::TiledRenderManager::RenderResult result = tiled.Render(settings, hooks);
/// \endcode
class HVT_API FramePassTileRenderer
{
public:
    /// Constructor.
    /// \param shadedPass The frame pass rendering the shaded tiles: its params feed the
    /// planning view and the prepass, and its render index hosts the prepass frame pass. The pass
    /// and its render index must outlive the renderer — and the renderer must outlive the
    /// hooks it makes, which render through it.
    explicit FramePassTileRenderer(FramePass& shadedPass);
    ~FramePassTileRenderer();

    FramePassTileRenderer(FramePassTileRenderer const&)            = delete;
    FramePassTileRenderer& operator=(FramePassTileRenderer const&) = delete;

    /// The planning view for TiledRenderManager::Settings, from the shaded pass params the
    /// client has configured: the view and projection matrices, the window policy override,
    /// the world extent, and the given image size.
    /// \note Assumes the free camera: a client rendering from a scene camera
    /// (renderParams.camera set) must build the MarginContext itself.
    ScreenSpaceKernelEffect::MarginContext MakeMarginContext(
        PXR_NS::GfVec2i const& imageSize) const;

    /// The shaded-tile hook (see TiledRenderManager::Hooks::renderShadedTile): drives the
    /// shaded pass and returns its resolved color texture.
    TiledRenderManager::RenderTileFn MakeShadedTileHook();

    /// The prepass-tile hook (see TiledRenderManager::Hooks::renderDepthPrepassTile): drives a
    /// DepthOnly-preset pass and returns its resolved depth texture. The pass is created on
    /// the shaded pass's render index on first use, and reconfigured from the planning view of
    /// each request and the shaded pass's depth inputs at every tile.
    TiledRenderManager::RenderTileFn MakeDepthPrepassTileHook();

private:
    /// The shaded frame pass.
    FramePass* _shadedPass { nullptr };
    /// The depth-prepass frame pass, created on first use.
    std::unique_ptr<FramePass> _depthPrepassPass;
};

} // namespace HVT_NS
