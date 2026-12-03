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

#include <RenderingFramework/FramePassTileRenderer.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/viewportEngine.h>

#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/token.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <atomic>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

namespace
{

// Sets the tile framing and render buffer size on the pass params.
void ApplyTileToPass(FramePass& pass, TileContext const& tile)
{
    FramePassParams& params = pass.params();
    params.renderBufferSize =
        GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight());
    params.viewInfo.framing = tile.framing;
}

// Restores the pass's framing and render buffer size on scope exit — even when rendering
// throws — so the pass is never left in its tile state.
struct PassStateGuard
{
    FramePassParams& params;
    GfVec2i clientBufferSize;
    CameraUtilFraming clientFraming;

    ~PassStateGuard()
    {
        params.renderBufferSize = clientBufferSize;
        params.viewInfo.framing = clientFraming;
    }
};

} // namespace

FramePassTileRenderer::FramePassTileRenderer(FramePass& shadedPass) : _shadedPass(&shadedPass) {}

FramePassTileRenderer::~FramePassTileRenderer() = default;

ScreenSpaceKernelEffect::MarginContext FramePassTileRenderer::MakeMarginContext(
    GfVec2i const& imageSize) const
{
    FramePassParams const& params = _shadedPass->params();

    ScreenSpaceKernelEffect::MarginContext context;
    context.imageResolution  = imageSize;
    context.viewMatrix       = params.viewInfo.viewMatrix;
    context.projectionMatrix = params.viewInfo.projectionMatrix;
    context.windowPolicy     = params.renderParams.overrideWindowPolicy.value_or(CameraUtilFit);
    context.worldExtent      = params.modelInfo.worldExtent;
    return context;
}

TiledRenderManager::RenderTileFn FramePassTileRenderer::MakeShadedTileHook()
{
    return [this](TiledRenderManager::TileRenderRequest const& request) -> HgiTextureHandle
    {
        const TileContext& tile = request.tile;

        // The pass's current framing and buffer size are the client's: the guard restores
        // them on every exit — even when rendering throws — so the pass is never left in
        // its tile state.
        FramePassParams& params = _shadedPass->params();
        PassStateGuard restore { params, params.renderBufferSize, params.viewInfo.framing };

        ApplyTileToPass(*_shadedPass, tile);
        _shadedPass->Render();

        return _shadedPass->GetRenderTexture(HdAovTokens->color);
    };
}

TiledRenderManager::RenderTileFn FramePassTileRenderer::MakeDepthPrepassTileHook()
{
    return [this](TiledRenderManager::TileRenderRequest const& request) -> HgiTextureHandle
    {
        const TileContext& tile = request.tile;
        const ScreenSpaceKernelEffect::MarginContext& view = *request.view;

        if (!_depthPrepassPass)
        {
            // A unique uid: two renderers can share a render index. A sibling of the shaded
            // pass path, so the pass's prim dump stays clean of the prepass's prims.
            static std::atomic<int> counter { 0 };
            FramePassDescriptor passDesc;
            passDesc.renderIndex = _shadedPass->GetRenderIndex();
            passDesc.uid         = _shadedPass->GetPath().GetParentPath().AppendChild(
                TfToken("tiledDepthPrepass" + std::to_string(counter++)));
            _depthPrepassPass =
                ViewportEngine::CreateFramePass(passDesc, FramePass::PresetTaskLists::DepthOnly);
            if (!_depthPrepassPass)
            {
                TF_CODING_ERROR("FramePassTileRenderer: failed to create the prepass frame pass.");
                return {};
            }
        }

        // The prepass must resolve the same depth the shaded pass renders: the view from the
        // request, everything depth-related from the shaded pass — refreshed at every tile,
        // so a render with another camera or other depth inputs builds the guide correctly.
        FramePassParams& params       = _depthPrepassPass->params();
        FramePassParams const& shaded = _shadedPass->params();
        params.viewInfo.viewMatrix               = view.viewMatrix;
        params.viewInfo.projectionMatrix         = view.projectionMatrix;
        params.viewInfo.isOrtho                  = shaded.viewInfo.isOrtho;
        params.viewInfo.sectionPlanes            = shaded.viewInfo.sectionPlanes;
        params.renderParams                      = shaded.renderParams;
        // The shaded pass's renderParams.camera holds its own free camera after any render
        // (GetRenderTasks writes the resolved camera back), and the free camera sits under
        // the pass path on both backends. Copying it would make the prepass render
        // through the shaded pass's camera instead of its own, silently; keep genuine scene
        // cameras only.
        if (shaded.renderParams.camera.IsEmpty() ||
            shaded.renderParams.camera.HasPrefix(_shadedPass->GetPath()))
        {
            params.renderParams.camera = SdfPath();
        }
        params.renderParams.overrideWindowPolicy = view.windowPolicy;
        params.renderTags                        = shaded.renderTags;
        params.collection                        = shaded.collection;
        params.depthCompare                      = shaded.depthCompare;
        params.enableMultisampling               = shaded.enableMultisampling;
        params.msaaSampleCount                   = shaded.msaaSampleCount;
        params.renderOutputs                     = { HdAovTokens->depth };

        ApplyTileToPass(*_depthPrepassPass, tile);
        _depthPrepassPass->Render();
        return _depthPrepassPass->GetRenderTexture(HdAovTokens->depth);
    };
}

} // namespace HVT_NS
