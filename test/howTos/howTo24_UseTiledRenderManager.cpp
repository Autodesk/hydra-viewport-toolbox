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

// glew.h has to be included first, through TestContextCreator.h.
#include <RenderingFramework/TestContextCreator.h>

#include <RenderingFramework/ImageUtils.h>
#include <RenderingFramework/TestFlags.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/tiledRenderManager.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/tasks/blurTask.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>
#include <hvt/tasks/ssaoTask.h>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace TestHelpers;
PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// The final image size of the how-tos: not a multiple of the valid tile size, so the last row
// and column of tiles are partial.
constexpr int kImageWidth  = 1200;
constexpr int kImageHeight = 800;

// The tile size hint; the render runs through a tile-sized window.
constexpr int kTileSize = 256;

//
// Creates the stage's frame pass.
//
void createFramePass(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    hvt::RenderIndexProxyPtr& renderIndex, hvt::FramePassPtr& sceneFramePass)
{
    // Creates the render index by providing the hgi driver and the requested renderer name.
    hvt::RendererDescriptor renderDesc;
    renderDesc.hgiDriver    = &context._backend->hgiDriver();
    renderDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(renderIndex, renderDesc);

    // Creates the scene index containing the model.
    HdSceneIndexBaseRefPtr sceneIndex = hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
    renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, SdfPath::AbsoluteRootPath());

    // Creates the frame pass instance.
    hvt::FramePassDescriptor passDesc;
    passDesc.renderIndex = renderIndex->RenderIndex();
    passDesc.uid         = SdfPath("/sceneFramePass");
    sceneFramePass       = hvt::ViewportEngine::CreateFramePass(passDesc);
}

//
// Configures the frame pass once, as for any frame: the hooks render the tiles from these
// params, and makeMarginContext plans from them.
//
void configureFramePass(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    hvt::FramePassPtr const& sceneFramePass, GfMatrix4d const& viewMatrix)
{
    auto& params = sceneFramePass->params();

    params.renderBufferSize = GfVec2i(kTileSize, kTileSize);
    params.visualizeAOV     = HdAovTokens->color;

    params.viewInfo.viewMatrix       = viewMatrix;
    params.viewInfo.projectionMatrix = stage.projectionMatrix();
    params.viewInfo.lights           = stage.defaultLights();
    params.viewInfo.material         = stage.defaultMaterial();
    params.viewInfo.ambient          = stage.defaultAmbient();

    params.colorspace      = HdxColorCorrectionTokens->sRGB;
    params.backgroundColor = TestHelpers::ColorDarkGrey;
    params.selectionColor  = TestHelpers::ColorYellow;

    params.enablePresentation = context.presentationEnabled();
}

//
// The planning view for the manager's settings, from the pass params: the free camera's
// matrices, the window policy override, the world extent of the pass, and the full image
// size. A client rendering from a scene camera builds the same context from its own view.
//
hvt::ScreenSpaceKernelEffect::MarginContext makeMarginContext(
    hvt::FramePassPtr const& pass, GfVec2i const& imageSize)
{
    hvt::ScreenSpaceKernelEffect::MarginContext view;
    view.imageResolution  = imageSize;
    view.viewMatrix       = pass->params().viewInfo.viewMatrix;
    view.projectionMatrix = pass->params().viewInfo.projectionMatrix;
    view.windowPolicy = pass->params().renderParams.overrideWindowPolicy.value_or(CameraUtilFit);
    view.worldExtent  = pass->params().modelInfo.worldExtent;
    return view;
}

//
// The shaded-tile hook: applies the tile to the pass, renders, and returns the resolved color
// texture. The pass's framing and render buffer size on hook entry are restored after every
// tile, so the pass is never left in its tile state.
//
hvt::TiledRenderManager::RenderTileFn makeShadedTileHook(hvt::FramePassPtr const& pass)
{
    return [&pass](hvt::TiledRenderManager::TileRenderRequest const& request) -> HgiTextureHandle
    {
        const hvt::TileContext& tile = request.tile;

        hvt::FramePassParams& params        = pass->params();
        const GfVec2i clientBufferSize      = params.renderBufferSize;
        const CameraUtilFraming clientFraming = params.viewInfo.framing;

        params.renderBufferSize =
            GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight());
        params.viewInfo.framing = tile.framing;
        pass->Render();

        params.renderBufferSize = clientBufferSize;
        params.viewInfo.framing = clientFraming;
        return pass->GetRenderTexture(HdAovTokens->color);
    };
}

//
// The prepass-tile hook: drives a depth-only pass and returns its resolved depth texture.
// The pass is created on first use, on the shaded pass's render index, and reconfigured at
// every tile from the planning view of the request and the shaded pass's depth inputs — so
// the prepass resolves the same depth the shaded pass renders. The camera guard keeps the
// shaded pass's free camera out: after any render it holds that pass's own view, and copying
// it would silently prepass through the stale camera instead of the planning view.
//
hvt::TiledRenderManager::RenderTileFn makeDepthPrepassTileHook(hvt::FramePassPtr const& pass)
{
    // The shaded pass as a raw pointer — it outlives the hooks — and the prepass pass held
    // through a shared pointer, because a std::function must be copyable.
    hvt::FramePass* const shaded = pass.get();
    auto prepass = std::make_shared<hvt::FramePassPtr>();
    return [shaded, prepass](hvt::TiledRenderManager::TileRenderRequest const& request)
        -> HgiTextureHandle
    {
        const hvt::TileContext& tile = request.tile;
        const hvt::ScreenSpaceKernelEffect::MarginContext& view = *request.view;

        if (!*prepass)
        {
            hvt::FramePassDescriptor passDesc;
            passDesc.renderIndex = shaded->GetRenderIndex();
            passDesc.uid         = SdfPath("/depthPrepassFramePass");
            *prepass = hvt::ViewportEngine::CreateFramePass(
                passDesc, hvt::FramePass::PresetTaskLists::DepthOnly);
        }

        hvt::FramePassParams& params             = (*prepass)->params();
        hvt::FramePassParams const& shadedParams = shaded->params();
        params.viewInfo.viewMatrix               = view.viewMatrix;
        params.viewInfo.projectionMatrix         = view.projectionMatrix;
        params.viewInfo.isOrtho                  = shadedParams.viewInfo.isOrtho;
        params.viewInfo.sectionPlanes            = shadedParams.viewInfo.sectionPlanes;
        params.renderParams                      = shadedParams.renderParams;
        if (shadedParams.renderParams.camera.IsEmpty() ||
            shadedParams.renderParams.camera.HasPrefix(shaded->GetPath()))
        {
            params.renderParams.camera = SdfPath();
        }
        params.renderParams.overrideWindowPolicy = view.windowPolicy;
        params.renderTags                        = shadedParams.renderTags;
        params.collection                        = shadedParams.collection;
        params.depthCompare                      = shadedParams.depthCompare;
        params.enableMultisampling               = shadedParams.enableMultisampling;
        params.msaaSampleCount                    = shadedParams.msaaSampleCount;
        params.renderOutputs                     = { HdAovTokens->depth };

        params.renderBufferSize =
            GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight());
        params.viewInfo.framing = tile.framing;
        (*prepass)->Render();
        return (*prepass)->GetRenderTexture(HdAovTokens->depth);
    };
}

//
// Runs a tiled render through the manager and validates the composited image against the
// baseline. The client owns the image: the manager hands each tile's read-back pixels to the
// tileOutput hook, and compositeTile places the valid regions into the full image.
//
// The whole Render call runs inside one frame callback: the GPU context must be current (on
// GL, the context current and the core-profile VAO bound — the test harness's context.run does
// exactly this).
//
void runTiledRenderAndValidate(TestHelpers::TestContext& context,
    hvt::FramePassPtr const& sceneFramePass, hvt::TiledRenderManager& tiled,
    hvt::TiledRenderManager::Settings const& settings, hvt::TiledRenderManager::Hooks const& hooks,
    std::string const& computedImageName, std::string const& imageFile)
{
    std::vector<uint8_t> image(static_cast<size_t>(kImageWidth) * kImageHeight * 4, 0);
    hvt::TiledRenderManager::Hooks renderHooks = hooks;
    renderHooks.tileOutput =
        [&image](hvt::TileContext const& tile, uint8_t const* tilePixels, bool isTopDown)
    {
        RenderingUtils::compositeTile(
            image, GfVec2i(kImageWidth, kImageHeight), tile, tilePixels, isTopDown);
    };

    hvt::TiledRenderManager::RenderResult result;
    context.run(
        [&]() {
            result = tiled.Render(settings, renderHooks);
            return false; // The whole tiled render happened inside this one frame callback.
        },
        sceneFramePass.get());

    // The composited image: 8-bit RGBA, the first row being the top of the image.
    ASSERT_TRUE(result);

    static const std::filesystem::path filePath = getOutputDataFolder();
    const std::filesystem::path screenShotPath =
        context._backend->getFilename(filePath, computedImageName + "_computed");

    ASSERT_TRUE(RenderingUtils::writeImage(
        screenShotPath, kImageWidth, kImageHeight, image, /*flipVertically=*/false));

    ASSERT_TRUE(context._backend->compareImage(computedImageName, imageFile));
}

} // namespace

//
// How to render an image tile by tile with the TiledRenderManager.
//
// The manager owns the sequence — planning, the optional depth-guide prepass and the tile
// loop — but never the rendering and never the image: every tile is rendered through the
// client's renderShadedTile hook, which returns the texture it rendered, and handed to the
// client's tileOutput hook as read-back pixels. The client implements the hooks over its own
// architecture — here, over a frame pass.
//
HVT_TEST(howTo, useTiledRenderManager)
{
    // Only one tile is rendered at a time, so the backend only needs a tile-sized window.
    auto context = TestHelpers::CreateTestContext(kTileSize, kTileSize);

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    // Shifts the model up and to the left. The default framing of the test scene is symmetric,
    // so a mirrored or misplaced tile would not change the image otherwise.
    const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
    const GfMatrix4d viewMatrix =
        stage.viewMatrix() * GfMatrix4d().SetTranslate(GfVec3d(-1.5 * shift, shift, 0.0));

    // Defines and configures the frame pass.
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;
    createFramePass(*context, stage, renderIndex, sceneFramePass);
    configureFramePass(*context, stage, sceneFramePass, viewMatrix);

    // The tiled render: the manager orchestrates, the client renders and composites.
    hvt::TiledRenderManager tiled(*sceneFramePass->GetTaskManager(), context->_backend->hgi());

    hvt::TiledRenderManager::Settings settings;
    settings.imageSize    = GfVec2i(kImageWidth, kImageHeight);
    settings.tileSizeHint = GfVec2i(kTileSize, kTileSize);
    settings.view         = makeMarginContext(sceneFramePass, settings.imageSize);

    hvt::TiledRenderManager::Hooks hooks;
    hooks.renderShadedTile       = makeShadedTileHook(sceneFramePass);
    hooks.renderDepthPrepassTile = makeDepthPrepassTileHook(sceneFramePass);

    runTiledRenderAndValidate(
        *context, sceneFramePass, tiled, settings, hooks, computedImageName, imageFile);
}

//
// How to render a tiled image with a post-processing task like the SSAO one?
//
// The SSAO task is added to the frame pass as in the useSSAORenderTask example. The SSAO
// samples can reach far outside a tile, so the render is given a depth guide: a downsampled
// depth of the full image, which the manager builds with a depth-only prepass before the first
// tile, wires into the SSAO task parameters, and clears when the render ends. The tile
// margin, computed from the committed task parameters, then only covers the SSAO denoising
// blur, and the composited image shows no tile seam.
//
HVT_TEST(howTo, useTiledRenderManagerWithSSAO)
{
    // The SSAO sample radius, in scene units, and the downsampling scale of the depth guide:
    // a quarter of the image resolution in each direction, i.e. 1/16 of the full-resolution
    // guide memory.
    static constexpr float kSampleRadius = 10.f;
    constexpr int kGuideScale            = 4;

    // Only one tile is rendered at a time, so the backend only needs a tile-sized window.
    auto context = TestHelpers::CreateTestContext(kTileSize, kTileSize);

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    // Shifts the model up and to the left. The default framing of the test scene is symmetric,
    // so a mirrored or misplaced tile would not change the image otherwise.
    const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
    const GfMatrix4d viewMatrix =
        stage.viewMatrix() * GfMatrix4d().SetTranslate(GfVec3d(-1.5 * shift, shift, 0.0));

    // Defines and configures the frame pass.
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;
    createFramePass(*context, stage, renderIndex, sceneFramePass);
    configureFramePass(*context, stage, sceneFramePass, viewMatrix);

    // Adds the SSAO task before the color correction one. The commit function is the single
    // source of the effect parameters — nothing is duplicated into the initial parameters —
    // because the tile layout computation runs the commit functions first, so their values
    // are seen at planning time. The function reads the stored parameters and only replaces
    // the effect and view fields, so the depth guide the manager wires between the stored
    // parameters is preserved.
    hvt::TaskManagerPtr const& taskManager = sceneFramePass->GetTaskManager();
    {
        auto fnCommit = [&sceneFramePass](hvt::TaskManager::GetTaskValueFn const& fnGetValue,
                            hvt::TaskManager::SetTaskValueFn const& fnSetValue)
        {
            const VtValue value        = fnGetValue(HdTokens->params);
            hvt::SSAOTaskParams params = value.Get<hvt::SSAOTaskParams>();

            params.ao.isEnabled         = true;
            params.ao.isShowOnlyEnabled = true;
            params.ao.amount            = 2.0f;
            params.ao.sampleRadius      = kSampleRadius;

            auto renderParams                = sceneFramePass->params().renderParams;
            params.view.cameraID             = renderParams.camera;
            params.view.framing              = renderParams.framing;
            params.view.overrideWindowPolicy = renderParams.overrideWindowPolicy;

            fnSetValue(HdTokens->params, VtValue(params));
        };

        const SdfPath colorCorrectionTask =
            taskManager->GetTaskPath(HdxPrimitiveTokens->colorCorrectionTask);

        taskManager->AddTask<hvt::SSAOTask>(hvt::SSAOTask::GetToken(),
            hvt::SSAOTaskParams {}, fnCommit, colorCorrectionTask,
            hvt::TaskManager::InsertionOrder::insertBefore);
    }

    // The tiled render with a depth guide: the manager runs the depth-only prepass through the
    // renderDepthPrepassTile hook, reduces it into the guide, wires the guide into the SSAO task
    // parameters, and clears it when the render ends.
    hvt::TiledRenderManager tiled(*sceneFramePass->GetTaskManager(), context->_backend->hgi());

    hvt::TiledRenderManager::Settings settings;
    settings.imageSize    = GfVec2i(kImageWidth, kImageHeight);
    settings.tileSizeHint = GfVec2i(kTileSize, kTileSize);
    settings.view         = makeMarginContext(sceneFramePass, settings.imageSize);
    settings.depthGuide   = { /*scale=*/kGuideScale };

    hvt::TiledRenderManager::Hooks hooks;
    hooks.renderShadedTile       = makeShadedTileHook(sceneFramePass);
    hooks.renderDepthPrepassTile = makeDepthPrepassTileHook(sceneFramePass);

    runTiledRenderAndValidate(
        *context, sceneFramePass, tiled, settings, hooks, computedImageName, imageFile);
}

//
// How to render a tiled image with a post-processing task like the blur one?
//
// The blur task is added to the frame pass as in the createACustomRenderTask example. The
// tile margin, computed from the committed task parameters, covers the reach of the blur
// effect, so it stays stable at the tile borders and the composited image does not show any
// tile seam.
//
HVT_TEST(howTo, useTiledRenderManagerWithBlur)
{
    // The amount of blur to apply. The commit function is its single source.
    static constexpr float kBlurAmount = 8.0f;

    // Only one tile is rendered at a time, so the backend only needs a tile-sized window.
    auto context = TestHelpers::CreateTestContext(kTileSize, kTileSize);

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    // Shifts the model up and to the left. The default framing of the test scene is symmetric,
    // so a mirrored or misplaced tile would not change the image otherwise.
    const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
    const GfMatrix4d viewMatrix =
        stage.viewMatrix() * GfMatrix4d().SetTranslate(GfVec3d(-1.5 * shift, shift, 0.0));

    // Defines and configures the frame pass.
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;
    createFramePass(*context, stage, renderIndex, sceneFramePass);
    configureFramePass(*context, stage, sceneFramePass, viewMatrix);

    // Adds the blur task before the present one. The commit function is the single source of
    // the blur amount — nothing is duplicated into the initial parameters, because the tile
    // layout computation runs the commit functions first.
    {
        auto fnCommit = [](hvt::TaskManager::GetTaskValueFn const& fnGetValue,
                            hvt::TaskManager::SetTaskValueFn const& fnSetValue)
        {
            const VtValue value        = fnGetValue(HdTokens->params);
            hvt::BlurTaskParams params = value.Get<hvt::BlurTaskParams>();
            params.blurAmount          = kBlurAmount;
            fnSetValue(HdTokens->params, VtValue(params));
        };

        const SdfPath presentTask =
            sceneFramePass->GetTaskManager()->GetTaskPath(HdxPrimitiveTokens->presentTask);

        sceneFramePass->GetTaskManager()->AddTask<hvt::BlurTask>(hvt::BlurTask::GetToken(),
            hvt::BlurTaskParams {}, fnCommit, presentTask,
            hvt::TaskManager::InsertionOrder::insertBefore);
    }

    // The tiled render: the manager orchestrates, the client renders and composites.
    hvt::TiledRenderManager tiled(*sceneFramePass->GetTaskManager(), context->_backend->hgi());

    hvt::TiledRenderManager::Settings settings;
    settings.imageSize    = GfVec2i(kImageWidth, kImageHeight);
    settings.tileSizeHint = GfVec2i(kTileSize, kTileSize);
    settings.view         = makeMarginContext(sceneFramePass, settings.imageSize);

    hvt::TiledRenderManager::Hooks hooks;
    hooks.renderShadedTile       = makeShadedTileHook(sceneFramePass);
    hooks.renderDepthPrepassTile = makeDepthPrepassTileHook(sceneFramePass);

    runTiledRenderAndValidate(
        *context, sceneFramePass, tiled, settings, hooks, computedImageName, imageFile);
}
