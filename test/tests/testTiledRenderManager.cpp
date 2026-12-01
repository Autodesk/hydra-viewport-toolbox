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

// Tests of hvt::TiledRenderManager and hvt::FramePassTileRenderer: the tiled render as a
// whole, against a single-buffer render of the same image (see
// include/hvt/engine/tiledRenderManager.h and docs/README.md, tiled rendering).

// glew.h has to be included first, through TestContextCreator.h.
#include <RenderingFramework/TestContextCreator.h>

#include <RenderingFramework/FramePassTileRenderer.h>
#include <RenderingFramework/GpuImageCapture.h>
#include <RenderingFramework/ImageUtils.h>
#include <RenderingFramework/TestFlags.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/taskManager.h>
#include <hvt/engine/tiledRenderManager.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/tasks/blurTask.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>
#include <hvt/tasks/ssaoTask.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range1d.h>
#include <pxr/base/gf/range2d.h>
#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <vector>

using namespace TestHelpers;
PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// The test image: odd sizes, so the last row and column of tiles are partial at every margin,
// and small enough to keep the rendering tests fast. It fits a single render buffer, so a
// single-buffer reference render exists.
constexpr int kImageWidth  = 501;
constexpr int kImageHeight = 351;

// The tile size hint; the render tests run through a tile-sized window.
constexpr int kTileSize = 128;

// The SSAO sample radius of the guide tests, in scene units.
constexpr float kSampleRadius = 2.0f;

// The blur amount of the blur test.
constexpr float kBlurAmount = 8.0f;

// A test context, a stage and a Storm frame pass rendering it.
struct TiledRenderFixture
{
    std::shared_ptr<TestHelpers::TestContext> testContext;
    TestHelpers::TestStage stage;
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;

    // Created on first use: a second shaded pass (the stale-camera test) and a depth-only pass
    // (the hand-written prepass test).
    hvt::FramePassPtr secondFramePass;
    hvt::FramePassPtr prepassFramePass;

    explicit TiledRenderFixture(int contextSize = kTileSize) :
        testContext(TestHelpers::CreateTestContext(contextSize, contextSize)),
        stage(testContext->_backend)
    {
        // Creates the render index with the hgi driver of the test context.
        hvt::RendererDescriptor renderDesc;
        renderDesc.hgiDriver    = &testContext->_backend->hgiDriver();
        renderDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndex, renderDesc);
    }

    // Opens the test scene and creates the shaded frame pass rendering it.
    void OpenScene()
    {
        if (!stage.open(testContext->_sceneFilepath))
        {
            return;
        }

        HdSceneIndexBaseRefPtr sceneIndex =
            hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
        renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, SdfPath::AbsoluteRootPath());

        hvt::FramePassDescriptor passDesc;
        passDesc.renderIndex = renderIndex->RenderIndex();
        passDesc.uid         = SdfPath("/sceneFramePass");
        sceneFramePass       = hvt::ViewportEngine::CreateFramePass(passDesc);
    }

    // True once the scene is open and the frame pass created.
    bool IsOpen() const { return static_cast<bool>(sceneFramePass); }

    // A second shaded pass on the same scene, for tests rendering through two passes.
    hvt::FramePassPtr const& SecondFramePass()
    {
        if (!secondFramePass)
        {
            hvt::FramePassDescriptor passDesc;
            passDesc.renderIndex  = renderIndex->RenderIndex();
            passDesc.uid          = SdfPath("/sceneFramePass2");
            secondFramePass       = hvt::ViewportEngine::CreateFramePass(passDesc);
        }
        return secondFramePass;
    }

    // A depth-only pass on the same scene, for tests hand-writing the prepass hook.
    hvt::FramePassPtr const& PrepassFramePass()
    {
        if (!prepassFramePass)
        {
            hvt::FramePassDescriptor passDesc;
            passDesc.renderIndex = renderIndex->RenderIndex();
            passDesc.uid          = SdfPath("/depthPrepassFramePass");
            prepassFramePass        = hvt::ViewportEngine::CreateFramePass(
                passDesc, hvt::FramePass::PresetTaskLists::DepthOnly);
        }
        return prepassFramePass;
    }

    // An asymmetric view: the default framing of the test scene is symmetric, so a mirrored or
    // misplaced tile would not change the image otherwise.
    GfMatrix4d ViewMatrix() const
    {
        const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
        return stage.viewMatrix() * GfMatrix4d().SetTranslate(GfVec3d(-1.5 * shift, shift, 0.0));
    }
};

// An orthographic projection over the stage, like a plan or elevation export: the window
// covers the stage bounds with the image aspect, and the depth range covers the scene on
// either side of the view plane.
GfMatrix4d OrthoProjectionMatrix(TiledRenderFixture& f)
{
    const GfRange3d bounds   = f.stage.computeStageBounds();
    const double halfHeight = bounds.GetSize().GetLength() * 0.5;
    const double halfWidth  = halfHeight * kImageWidth / kImageHeight;

    GfFrustum frustum;
    frustum.SetProjectionType(GfFrustum::Orthographic);
    frustum.SetWindow(
        GfRange2d(GfVec2d(-halfWidth, -halfHeight), GfVec2d(halfWidth, halfHeight)));
    frustum.SetNearFar(GfRange1d(-10.0 * halfHeight, 10.0 * halfHeight));
    return frustum.ComputeProjectionMatrix();
}

// Sets the frame pass parameters shared by every render of the tests.
void SetRenderParams(hvt::FramePassPtr const& pass, TestHelpers::TestContext& context,
    TestHelpers::TestStage& stage, GfMatrix4d const& viewMatrix, GfVec2i const& bufferSize,
    CameraUtilFraming const& framing, GfMatrix4d const* projectionMatrix = nullptr)
{
    auto& params = pass->params();

    params.renderBufferSize = bufferSize;
    params.visualizeAOV     = HdAovTokens->color;

    params.viewInfo.viewMatrix = viewMatrix;
    // The stage's perspective projection by default, or an explicit one (the orthographic
    // tests). The ortho flag follows the matrix.
    params.viewInfo.projectionMatrix =
        projectionMatrix ? *projectionMatrix : stage.projectionMatrix();
    GfCamera classifier;
    classifier.SetFromViewAndProjectionMatrix(
        params.viewInfo.viewMatrix, params.viewInfo.projectionMatrix);
    params.viewInfo.isOrtho   = classifier.GetProjection() == GfCamera::Orthographic;
    params.viewInfo.lights    = stage.defaultLights();
    params.viewInfo.material  = stage.defaultMaterial();
    params.viewInfo.ambient   = stage.defaultAmbient();
    params.viewInfo.framing   = framing;

    params.colorspace      = HdxColorCorrectionTokens->sRGB;
    params.backgroundColor = TestHelpers::ColorDarkGrey;
    params.selectionColor  = TestHelpers::ColorYellow;

    params.enablePresentation = context.presentationEnabled();
}

// Flips the rows of an 8-bit RGBA image, so the first row is the top of the image.
std::vector<uint8_t> FlipRows(std::vector<uint8_t> const& image, int width, int height)
{
    std::vector<uint8_t> flipped(image.size());
    for (int row = 0; row < height; ++row)
    {
        std::memcpy(flipped.data() + static_cast<size_t>(row) * width * 4,
            image.data() + static_cast<size_t>(height - 1 - row) * width * 4,
            static_cast<size_t>(width) * 4);
    }
    return flipped;
}

// Renders the whole image in a single buffer and reads it back, the first row being the top.
std::vector<uint8_t> RenderUntiled(TiledRenderFixture& f, hvt::FramePassPtr const& pass,
    GfMatrix4d const& viewMatrix, GfMatrix4d const* projectionMatrix = nullptr)
{
    TestHelpers::TestContext& context = *f.testContext;
    SetRenderParams(pass, context, f.stage, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        CameraUtilFraming(GfRange2f(GfVec2f(0.f, 0.f), GfVec2f(kImageWidth, kImageHeight)),
            GfRect2i(GfVec2i(0, 0), kImageWidth, kImageHeight)),
        projectionMatrix);
    context.run(
        [&pass]()
        {
            pass->Render();
            return false; // The image is rendered, no more frame is needed.
        },
        pass.get());
    context._backend->waitForGPUIdle();

    GpuImageCapture gpuCapture;
    gpuCapture.flipVertically(context._backend->imageCapture().flipVertically());
    gpuCapture.capture(pass.get(), context._backend->hgi(), kImageWidth, kImageHeight);
    std::vector<uint8_t> image = gpuCapture.rgba8Data();
    if (gpuCapture.flipVertically())
    {
        image = FlipRows(image, kImageWidth, kImageHeight);
    }
    return image;
}

// Compares a tiled image with its single-buffer reference within the tolerance of the
// depth-guide parity test: the framing-scaled projection rounds differently in a tile buffer
// and a single buffer, so at a few silhouette pixels the depth flips by one quantization step,
// which an effect like SSAO amplifies into a small color difference (measured: a mean
// difference of ~0.05 and ~0.1% of pixels above 8/255). A real
// defect e.g. a seam, a misplaced tile or a wrong guide shows as diff bands along the tile
// borders, orders of magnitude above these bounds.
// \param border The image-border band, in pixels, to exclude from the comparison: a tiled
//        render renders true content up to a margin beyond the image edge, while the
//        single-buffer render clamps its effects there, so the band legitimately differs.
void ExpectClose(
    std::vector<uint8_t> const& tiled, std::vector<uint8_t> const& untiled, int border = 0)
{
    ASSERT_EQ(tiled.size(), untiled.size());

    double diffSum        = 0.0;
    size_t diffPixelCount = 0;
    size_t comparedPixels = 0;
    for (int y = border; y < kImageHeight - border; ++y)
    {
        for (int x = border; x < kImageWidth - border; ++x)
        {
            int maxDiff = 0;
            const size_t i = (static_cast<size_t>(y) * kImageWidth + x) * 4;
            for (int channel = 0; channel < 4; ++channel)
            {
                maxDiff = std::max(maxDiff,
                    std::abs(static_cast<int>(tiled[i + channel]) -
                        static_cast<int>(untiled[i + channel])));
            }
            diffSum += maxDiff;
            ++comparedPixels;
            if (maxDiff > 8)
            {
                ++diffPixelCount;
            }
        }
    }

    EXPECT_GT(comparedPixels, 0u);
    EXPECT_LE(diffSum / static_cast<double>(comparedPixels), 0.25);
    EXPECT_LE(static_cast<double>(diffPixelCount) / static_cast<double>(comparedPixels), 0.005)
        << diffPixelCount << " of " << comparedPixels
        << " pixels differ by more than 8/255";
}

// Expects two top-down RGBA images of the test size to be identical, reporting the count and
// the first location of the differing pixels: a plain EXPECT_EQ on the vectors would only
// print the first 32 bytes.
// \param border The image-border band, in pixels, to exclude from the comparison (see
//        ExpectClose for why a tiled render legitimately differs there).
void ExpectIdentical(
    std::vector<uint8_t> const& lhs, std::vector<uint8_t> const& rhs, int border = 0)
{
    ASSERT_EQ(lhs.size(), rhs.size());

    size_t diffCount = 0;
    int firstX       = -1;
    int firstY       = -1;
    for (int y = border; y < kImageHeight - border; ++y)
    {
        for (int x = border; x < kImageWidth - border; ++x)
        {
            const size_t i = (static_cast<size_t>(y) * kImageWidth + x) * 4;
            if (std::memcmp(lhs.data() + i, rhs.data() + i, 4) != 0)
            {
                ++diffCount;
                if (firstX < 0)
                {
                    firstX = x;
                    firstY = y;
                }
            }
        }
    }

    EXPECT_EQ(diffCount, 0u) << "first differing pixel at (" << firstX << ", " << firstY << ")";
}

// Adds an SSAO task before the color correction one, like the depth-guide tests: the commit
// function only syncs the view, so the effect parameters come from the initial ones.
SdfPath AddSSAOTask(hvt::FramePassPtr const& pass, float sampleRadius, bool isEnabled = true)
{
    // The commit function outlives this call, so it holds the pass by pointer.
    hvt::FramePass* const passPtr = pass.get();
    auto fnCommit = [passPtr](hvt::TaskManager::GetTaskValueFn const& fnGetValue,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    {
        const VtValue value        = fnGetValue(HdTokens->params);
        hvt::SSAOTaskParams params = value.Get<hvt::SSAOTaskParams>();

        auto renderParams                = passPtr->params().renderParams;
        params.view.cameraID             = renderParams.camera;
        params.view.framing              = renderParams.framing;
        params.view.overrideWindowPolicy = renderParams.overrideWindowPolicy;

        fnSetValue(HdTokens->params, VtValue(params));
    };

    hvt::SSAOTaskParams initialParams;
    initialParams.ao.isEnabled        = isEnabled;
    initialParams.ao.isDenoiseEnabled = true;
    initialParams.ao.amount           = 2.0f;
    initialParams.ao.sampleRadius     = sampleRadius;

    const SdfPath colorCorrectionTask =
        pass->GetTaskManager()->GetTaskPath(HdxPrimitiveTokens->colorCorrectionTask);
    return pass->GetTaskManager()->AddTask<hvt::SSAOTask>(hvt::SSAOTask::GetToken(),
        initialParams, fnCommit, colorCorrectionTask,
        hvt::TaskManager::InsertionOrder::insertBefore);
}

// Adds a blur task before the present one, like the how-to.
void AddBlurTask(hvt::FramePassPtr const& pass, float blurAmount)
{
    auto fnCommit = [blurAmount](hvt::TaskManager::GetTaskValueFn const& fnGetValue,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    {
        const VtValue value        = fnGetValue(HdTokens->params);
        hvt::BlurTaskParams params = value.Get<hvt::BlurTaskParams>();
        params.blurAmount          = blurAmount;
        fnSetValue(HdTokens->params, VtValue(params));
    };

    hvt::BlurTaskParams initialParams;
    initialParams.blurAmount = blurAmount;

    const SdfPath presentTask =
        pass->GetTaskManager()->GetTaskPath(HdxPrimitiveTokens->presentTask);
    pass->GetTaskManager()->AddTask<hvt::BlurTask>(hvt::BlurTask::GetToken(), initialParams,
        fnCommit, presentTask, hvt::TaskManager::InsertionOrder::insertBefore);
}

// True when the SSAO task's stored parameters hold no depth guide.
bool SSAOParamsHoldNoGuide(hvt::FramePassPtr const& pass, SdfPath const& ssaoTask)
{
    const VtValue value = pass->GetTaskManager()->GetTaskValue(ssaoTask, HdTokens->params);
    return value.IsHolding<hvt::SSAOTaskParams>() &&
        value.UncheckedGet<hvt::SSAOTaskParams>().depthGuide == nullptr;
}

// The standard tiled-render flow over a shaded pass: HVT's own frame-pass hooks, the manager,
// and one frame callback. Tests customize settings and hooks before Run. The flow owns the
// image, like any client: it composites the tiles the manager hands to tileOutput into
// flow.image — unless the test provides its own tileOutput hook.
struct TiledRenderFlow
{
    hvt::FramePassTileRenderer tiles;
    hvt::TiledRenderManager manager;
    hvt::TiledRenderManager::Settings settings;
    hvt::TiledRenderManager::Hooks hooks;
    std::vector<uint8_t> image; // The composited image of the last completed render.

    TiledRenderFlow(TiledRenderFixture& f, hvt::FramePassPtr const& pass,
        GfMatrix4d const& viewMatrix, GfVec2i const& imageSize,
        std::optional<hvt::TiledRenderManager::DepthGuideSettings> const& depthGuide =
            std::nullopt,
        GfMatrix4d const* projectionMatrix = nullptr) :
        tiles(*pass),
        manager(*pass->GetTaskManager(), f.testContext->_backend->hgi())
    {
        // Configure the pass once, as for any frame: the hooks render the tiles from these
        // params, and MakeMarginContext plans from them.
        SetRenderParams(pass, *f.testContext, f.stage, viewMatrix, GfVec2i(kTileSize, kTileSize),
            hvt::ViewParams::GetDefaultFraming(kTileSize, kTileSize), projectionMatrix);

        settings.imageSize    = imageSize;
        settings.tileSizeHint = GfVec2i(kTileSize, kTileSize);
        settings.view         = tiles.MakeMarginContext(imageSize);
        settings.depthGuide   = depthGuide;

        hooks.renderShadedTile = tiles.MakeShadedTileHook();
        hooks.renderDepthPrepassTile  = tiles.MakeDepthPrepassTileHook();
    }

    // Runs the whole tiled render inside one frame callback, so the GPU context is current.
    hvt::TiledRenderManager::RenderResult Run(TiledRenderFixture& f, hvt::FramePassPtr const& pass)
    {
        // The client owns the image: the flow composites the tiles the manager hands over,
        // unless the test set its own tileOutput hook.
        image.clear();
        hvt::TiledRenderManager::Hooks renderHooks = hooks;
        if (!renderHooks.tileOutput)
        {
            image.assign(static_cast<size_t>(settings.imageSize[0]) * settings.imageSize[1] * 4, 0);
            renderHooks.tileOutput =
                [this](hvt::TileContext const& tile, uint8_t const* tilePixels,
                    bool isTopDownRowOrder)
            {
                EXPECT_TRUE(RenderingUtils::compositeTile(
                    image, settings.imageSize, tile, tilePixels, isTopDownRowOrder));
            };
        }

        hvt::TiledRenderManager::RenderResult result;
        f.testContext->run(
            [&]() {
                result = manager.Render(settings, renderHooks);
                return false; // The whole tiled render happened inside this one frame callback.
            },
            pass.get());

        // On cancel or failure the client discards what it received.
        if (!result)
        {
            image.clear();
        }
        return result;
    }
};

} // namespace

// ===========================================================================
// Parity with a single-buffer render
// ===========================================================================

HVT_TEST(TestTiledRenderManager, Render_MatchesTheUntiledRender)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // The reference: the whole image in a single buffer.
    const std::vector<uint8_t> untiledImage = RenderUntiled(f, f.sceneFramePass, viewMatrix);

    // The tiled render. The image size is not a multiple of the valid tile size, so the last
    // row and column of tiles are partial.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    ASSERT_EQ(flow.image.size(), static_cast<size_t>(kImageWidth) * kImageHeight * 4);

    // Without effects, the tiled render is bit-identical to the single-buffer one: the tiles
    // land where their framing says and the composite skips exactly their margins.
    ExpectIdentical(flow.image, untiledImage);
}

HVT_TEST(TestTiledRenderManager, Render_WithBlurMatchesTheUntiledRender)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    AddBlurTask(f.sceneFramePass, kBlurAmount);

    const std::vector<uint8_t> untiledImage = RenderUntiled(f, f.sceneFramePass, viewMatrix);

    // The blur reach gives the tiles a margin: the composite must skip it, or the image shows
    // seams at the tile borders.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    ASSERT_GT(result.layout.margin, 0);
    // The image-border band legitimately differs: the tiles render true content up to their
    // margin beyond the image edge, while the single-buffer blur clamps at the edge. The
    // interior must be identical: the blur only reaches inside the margin band, where the
    // tile holds the same pixels the single buffer does — a seam along a tile border shows
    // here as a diff band, not as a small mean drift.
    ExpectIdentical(flow.image, untiledImage, /*border=*/result.layout.margin);
}

HVT_TEST(TestTiledRenderManager, Render_WithSSAOAndGuideMatchesTheUntiledRender)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    // The reference: the whole image in a single buffer, SSAO reading its own depth.
    const std::vector<uint8_t> untiledImage = RenderUntiled(f, f.sceneFramePass, viewMatrix);

    // The tiled render builds the depth guide with a prepass, wires it into the SSAO parameters,
    // and clears it at exit.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    ExpectClose(flow.image, untiledImage);
}

HVT_TEST(TestTiledRenderManager, Render_OrthographicMatchesTheUntiledRender)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();
    const GfMatrix4d projection = OrthoProjectionMatrix(f);

    // The reference: the whole image in a single buffer, orthographic like a plan or an
    // elevation export.
    const std::vector<uint8_t> untiledImage =
        RenderUntiled(f, f.sceneFramePass, viewMatrix, &projection);

    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        std::nullopt, &projection);
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    // Without effects, the orthographic tiled render is bit-identical to the single-buffer
    // one: the off-centre tile framing lands in the projection's [3][x] terms instead of
    // [2][x], and the composite must still place every valid region exactly.
    ASSERT_TRUE(result);
    ExpectIdentical(flow.image, untiledImage);
}

HVT_TEST(TestTiledRenderManager, Render_OrthographicWithSSAOAndGuideMatchesTheUntiledRender)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();
    const GfMatrix4d projection = OrthoProjectionMatrix(f);

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    // The reference: SSAO reading its own depth, orthographic.
    const std::vector<uint8_t> untiledImage =
        RenderUntiled(f, f.sceneFramePass, viewMatrix, &projection);

    // The tiled render builds the depth guide through an orthographic prepass — the shader
    // reconstructs positions differently and the margin uses the orthographic scale — and
    // wires it into the SSAO parameters.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 }, &projection);
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    ExpectClose(flow.image, untiledImage);
}

HVT_TEST(TestTiledRenderManager, Render_NonPositiveSettingsFallBackToTheirDefaults)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    // A non-positive maximum tile size and hint fall back to their defaults on every path:
    // the prepass sizing clamps to the maximum tile size too, so a guide render with a zero
    // maximum must not fail where a guide-less one succeeds.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });
    flow.settings.maxTileSize  = 0;
    flow.settings.tileSizeHint = GfVec2i(0, 0);
    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    EXPECT_EQ(result.layout.tileSize, GfVec2i(256, 256)); // The Settings default hint.
}

// ===========================================================================
// Planning
// ===========================================================================

HVT_TEST(TestTiledRenderManager, Planning_WorldExtentShrinksTheSSAOMargin)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    // The shifted view, so the scene lies well in front of the camera: the SSAO reach is
    // computed at the nearest point of the world extent, which is farther away than the near
    // plane, giving a smaller margin than the near-plane worst case.
    TiledRenderFlow flow(f, f.sceneFramePass, f.ViewMatrix(), GfVec2i(kImageWidth, kImageHeight));

    // Without the world extent, the margin covers the SSAO reach at the near plane.
    hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    const int nearPlaneMargin = result.layout.margin;
    EXPECT_GT(nearPlaneMargin, 0);

    // With the world extent, the reach is computed at the nearest point of the bounds: the
    // margin shrinks.
    flow.settings.view.worldExtent = f.stage.computeStageBounds();
    result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    EXPECT_LT(result.layout.margin, nearPlaneMargin);
}

HVT_TEST(TestTiledRenderManager, MakeMarginContext_PlansFromThePassParams)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    // Configure the pass as a client would, with a window policy override and a world extent,
    // then read the planning view back through the renderer.
    auto& params                              = f.sceneFramePass->params();
    params.viewInfo.viewMatrix                = f.ViewMatrix();
    params.viewInfo.projectionMatrix          = f.stage.projectionMatrix();
    params.renderParams.overrideWindowPolicy = CameraUtilCrop;
    params.modelInfo.worldExtent              = f.stage.computeStageBounds();

    hvt::FramePassTileRenderer tiles(*f.sceneFramePass);
    const GfVec2i imageSize(kImageWidth, kImageHeight);
    const auto view = tiles.MakeMarginContext(imageSize);

    EXPECT_EQ(view.imageResolution, imageSize);
    EXPECT_EQ(view.viewMatrix, params.viewInfo.viewMatrix);
    EXPECT_EQ(view.projectionMatrix, params.viewInfo.projectionMatrix);
    EXPECT_EQ(view.windowPolicy, CameraUtilCrop);
    EXPECT_EQ(view.worldExtent, params.modelInfo.worldExtent);
}

// ===========================================================================
// The prepass decision and the guide lifetime
// ===========================================================================

HVT_TEST(TestTiledRenderManager, PrepassDecision_SkipsThePrepassWithoutALiveSSAOTask)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // An SSAO task with the effect disabled: a guide without a consumer is a wasted prepass.
    const SdfPath ssaoTask = AddSSAOTask(f.sceneFramePass, kSampleRadius, /*isEnabled=*/false);

    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });

    // The prepass hook, wrapped to count its invocations: the count says whether a prepass ran.
    unsigned int prepassTileCount = 0;
    hvt::TiledRenderManager::RenderTileFn const prepassHook = flow.hooks.renderDepthPrepassTile;
    flow.hooks.renderDepthPrepassTile =
        [&prepassTileCount, &prepassHook](hvt::TiledRenderManager::TileRenderRequest const& request)
    {
        ++prepassTileCount;
        return prepassHook(request);
    };

    TfErrorMark mark;
    hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    EXPECT_EQ(prepassTileCount, 0u); // No prepass ran.
    EXPECT_TRUE(mark.IsClean()); // Skipping the prepass is not an error.

    // A disabled task is no consumer either, whatever its parameters say.
    hvt::SSAOTaskParams enabledParams;
    enabledParams.ao.isEnabled = true;
    ASSERT_TRUE(f.sceneFramePass->GetTaskManager()->SetTaskValue(
        ssaoTask, HdTokens->params, VtValue(enabledParams)));
    f.sceneFramePass->GetTaskManager()->EnableTask(ssaoTask, false);
    result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    EXPECT_EQ(prepassTileCount, 0u);
    EXPECT_TRUE(mark.IsClean());
}

HVT_TEST(TestTiledRenderManager, PrepassDecision_SeesTheCommittedEffectParameters)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // An SSAO task whose stored parameters hold the effect disabled, enabled only by its
    // commit function: Render flushes the commit functions before deciding the prepass, so
    // the decision must see the enabled effect and build the guide. Without the flush, it
    // would read the stored parameters and silently skip the prepass — the layout would be
    // computed either way, so only the prepass count tells the two apart.
    hvt::FramePass* const passPtr = f.sceneFramePass.get();
    auto fnCommit = [passPtr](hvt::TaskManager::GetTaskValueFn const& fnGetValue,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    {
        const VtValue value        = fnGetValue(HdTokens->params);
        hvt::SSAOTaskParams params = value.Get<hvt::SSAOTaskParams>();
        params.ao.isEnabled        = true;

        auto renderParams                = passPtr->params().renderParams;
        params.view.cameraID             = renderParams.camera;
        params.view.framing              = renderParams.framing;
        params.view.overrideWindowPolicy = renderParams.overrideWindowPolicy;

        fnSetValue(HdTokens->params, VtValue(params));
    };

    hvt::SSAOTaskParams initialParams;
    initialParams.ao.isEnabled        = false;
    initialParams.ao.isDenoiseEnabled = true;
    initialParams.ao.amount           = 2.0f;
    initialParams.ao.sampleRadius     = kSampleRadius;

    const SdfPath colorCorrectionTask = f.sceneFramePass->GetTaskManager()->GetTaskPath(
        HdxPrimitiveTokens->colorCorrectionTask);
    f.sceneFramePass->GetTaskManager()->AddTask<hvt::SSAOTask>(hvt::SSAOTask::GetToken(),
        initialParams, fnCommit, colorCorrectionTask,
        hvt::TaskManager::InsertionOrder::insertBefore);

    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });

    // The prepass hook, wrapped to count its invocations: the count says the decision saw
    // the committed, enabled parameters.
    unsigned int prepassTileCount = 0;
    hvt::TiledRenderManager::RenderTileFn const prepassHook = flow.hooks.renderDepthPrepassTile;
    flow.hooks.renderDepthPrepassTile =
        [&prepassTileCount, &prepassHook](hvt::TiledRenderManager::TileRenderRequest const& request)
    {
        ++prepassTileCount;
        return prepassHook(request);
    };

    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    EXPECT_GT(prepassTileCount, 0u);
}

HVT_TEST(TestTiledRenderManager, GuideLifetime_ClearedFromTheSSAOParamsOnEveryExit)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    const SdfPath ssaoTask = AddSSAOTask(f.sceneFramePass, kSampleRadius);

    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });

    // The prepass hook, wrapped to count its invocations: the count says the prepass ran, so the
    // guide was built and wired.
    unsigned int prepassTileCount = 0;
    hvt::TiledRenderManager::RenderTileFn const prepassHook = flow.hooks.renderDepthPrepassTile;
    flow.hooks.renderDepthPrepassTile =
        [&prepassTileCount, &prepassHook](hvt::TiledRenderManager::TileRenderRequest const& request)
    {
        ++prepassTileCount;
        return prepassHook(request);
    };

    // Success: the prepass ran and the guide was wired, and no guide remains in the SSAO
    // parameters.
    hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);
    EXPECT_GT(prepassTileCount, 0u);
    EXPECT_TRUE(SSAOParamsHoldNoGuide(f.sceneFramePass, ssaoTask));

    // Cancelled at the first shaded tile — after the guide was wired: the exit guard must
    // clear it from the parameters. The shaded hook counts, so the progress hook cancels
    // right after the first shaded tile.
    unsigned int shadedTileCount = 0;
    hvt::TiledRenderManager::RenderTileFn const shadedHook = flow.hooks.renderShadedTile;
    flow.hooks.renderShadedTile =
        [&shadedTileCount, &shadedHook](hvt::TiledRenderManager::TileRenderRequest const& request)
    {
        ++shadedTileCount;
        return shadedHook(request);
    };
    flow.hooks.progress = [&shadedTileCount](unsigned int, unsigned int)
    { return shadedTileCount == 0; };
    result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Cancelled);
    EXPECT_TRUE(SSAOParamsHoldNoGuide(f.sceneFramePass, ssaoTask));

    // Failed in the shaded loop — also after the guide was wired.
    flow.hooks.progress = nullptr;
    flow.hooks.renderShadedTile =
        [](hvt::TiledRenderManager::TileRenderRequest const&) -> HgiTextureHandle
    { return {}; };
    TfErrorMark mark;
    result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("no texture"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();
    EXPECT_TRUE(SSAOParamsHoldNoGuide(f.sceneFramePass, ssaoTask));

    // Failed in the prepass, before the guide was wired: the partial guide is released, and
    // the parameters hold no guide either.
    flow.hooks.renderShadedTile = flow.tiles.MakeShadedTileHook();
    flow.hooks.renderDepthPrepassTile =
        [](hvt::TiledRenderManager::TileRenderRequest const&) -> HgiTextureHandle
    { return {}; };
    result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("no texture"), std::string::npos);
    EXPECT_TRUE(SSAOParamsHoldNoGuide(f.sceneFramePass, ssaoTask));
}

// ===========================================================================
// Cancellation and status
// ===========================================================================

HVT_TEST(TestTiledRenderManager, Cancellation_StopsMidPrepassAndMidTiles)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    // Cancelled at the first prepass tile: no shaded tile is rendered.
    {
        TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
            hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });

        // The test context's frame callback captures the pass's color texture at the end of
        // every run: render once first, so a Render that stops before the first shaded tile
        // has a texture to capture.
        f.testContext->run(
            [&f]()
            {
                f.sceneFramePass->Render();
                return false;
            },
            f.sceneFramePass.get());

        unsigned int shadedTileCount = 0;
        hvt::TiledRenderManager::RenderTileFn const shadedHook = flow.hooks.renderShadedTile;
        flow.hooks.renderShadedTile =
            [&shadedTileCount, &shadedHook](hvt::TiledRenderManager::TileRenderRequest const& request)
        {
            ++shadedTileCount;
            return shadedHook(request);
        };
        flow.hooks.progress = [](unsigned int, unsigned int)
        { return false; };

        const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
        EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Cancelled);
        EXPECT_FALSE(result);
        EXPECT_EQ(shadedTileCount, 0u);
    }

    // Cancelled at the first shaded tile: exactly one tile was rendered, and the client of a
    // tileOutput hook received it — and must discard it on Cancelled.
    {
        TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));

        unsigned int receivedTileCount = 0;
        flow.hooks.tileOutput = [&receivedTileCount](hvt::TileContext const&, uint8_t const*, bool)
        { ++receivedTileCount; };
        flow.hooks.progress = [&receivedTileCount](unsigned int, unsigned int)
        { return receivedTileCount == 0; };

        const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
        EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Cancelled);
        EXPECT_TRUE(flow.image.empty());
        EXPECT_EQ(receivedTileCount, 1u);
    }
}

HVT_TEST(TestTiledRenderManager, FailurePaths_PostCodingErrorsAndFail)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // A zero image size.
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(0, 0));

    // The test context's frame callback captures the pass's color texture at the end of
    // every run: render once first, so a Render that fails before any render has a texture to
    // capture.
    f.testContext->run(
        [&f]()
        {
            f.sceneFramePass->Render();
            return false;
        },
        f.sceneFramePass.get());

    TfErrorMark mark;
    hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("image size"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A missing shaded hook: the manager never drives a frame pass.
    flow.settings.imageSize     = GfVec2i(kImageWidth, kImageHeight);
    flow.settings.view.imageResolution = GfVec2i(kImageWidth, kImageHeight);
    flow.hooks.renderShadedTile = nullptr;
    result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("renderShadedTile"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A missing prepass hook while a guide is built: an enabled SSAO task consumes it.
    flow.hooks.renderShadedTile = flow.tiles.MakeShadedTileHook();
    AddSSAOTask(f.sceneFramePass, kSampleRadius);
    flow.settings.depthGuide = hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 };
    flow.hooks.renderDepthPrepassTile = nullptr;
    result = flow.Run(f, f.sceneFramePass);
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("renderDepthPrepassTile"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A missing tileOutput hook: the manager cannot function without it — the client owns
    // the image. The flow wires one, so call the manager directly.
    hvt::TiledRenderManager::Hooks noTileOutput = flow.hooks;
    noTileOutput.tileOutput                     = nullptr;
    f.testContext->run(
        [&]() {
            result = flow.manager.Render(flow.settings, noTileOutput);
            return false;
        },
        f.sceneFramePass.get());
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("tileOutput"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A null Hgi instance.
    hvt::TiledRenderManager nullHgi(*f.sceneFramePass->GetTaskManager(), nullptr);
    flow.hooks.renderDepthPrepassTile = flow.tiles.MakeDepthPrepassTileHook();
    f.testContext->run(
        [&]() {
            result = nullHgi.Render(flow.settings, flow.hooks);
            return false;
        },
        f.sceneFramePass.get());
    EXPECT_EQ(result.status, hvt::TiledRenderManager::Status::Failed);
    EXPECT_NE(result.message.find("Hgi"), std::string::npos);
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();
}

// ===========================================================================
// The hooks
// ===========================================================================

HVT_TEST(TestTiledRenderManager, HookEquivalence_HandWrittenHooksMatchTheRenderer)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    TiledRenderFlow handWritten(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });

    // Hand-written hooks, the full contract a client that renders through its own passes
    // implements. The shaded hook applies the tile to the pass, renders, and returns the
    // texture.
    auto handWrittenShaded =
        [&f](hvt::TiledRenderManager::TileRenderRequest const& request) -> HgiTextureHandle
    {
        const hvt::TileContext& tile = request.tile;
        auto& params                 = f.sceneFramePass->params();
        params.renderBufferSize =
            GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight());
        params.viewInfo.framing = tile.framing;
        f.sceneFramePass->Render();
        return f.sceneFramePass->GetRenderTexture(HdAovTokens->color);
    };

    // The prepass hook drives a depth-only pass — the full contract of
    // FramePassTileRenderer::MakeDepthPrepassTileHook, which a client with depth-writing
    // tasks implements — including the free-camera guard, without which the prepass can
    // render through the shaded pass's stale camera. The planning view comes from the
    // request, per call.
    auto handWrittenPrepass = [&f](hvt::TiledRenderManager::TileRenderRequest const& request)
        -> HgiTextureHandle
    {
        const hvt::TileContext& tile = request.tile;
        const auto& view              = *request.view;

        auto& params       = f.PrepassFramePass()->params();
        auto const& shaded = f.sceneFramePass->params();
        params.viewInfo.viewMatrix       = view.viewMatrix;
        params.viewInfo.projectionMatrix = view.projectionMatrix;
        params.viewInfo.isOrtho          = shaded.viewInfo.isOrtho;
        params.viewInfo.sectionPlanes    = shaded.viewInfo.sectionPlanes;
        params.renderParams              = shaded.renderParams;
        if (shaded.renderParams.camera.IsEmpty() ||
            shaded.renderParams.camera.HasPrefix(f.sceneFramePass->GetPath()))
        {
            params.renderParams.camera = SdfPath();
        }
        params.renderParams.overrideWindowPolicy = view.windowPolicy;
        params.renderTags                = shaded.renderTags;
        params.collection                = shaded.collection;
        params.depthCompare              = shaded.depthCompare;
        params.enableMultisampling       = shaded.enableMultisampling;
        params.msaaSampleCount           = shaded.msaaSampleCount;
        params.renderOutputs             = { HdAovTokens->depth };
        params.renderBufferSize =
            GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight());
        params.viewInfo.framing = tile.framing;
        f.PrepassFramePass()->Render();
        return f.PrepassFramePass()->GetRenderTexture(HdAovTokens->depth);
    };

    handWritten.hooks.renderShadedTile       = handWrittenShaded;
    handWritten.hooks.renderDepthPrepassTile = handWrittenPrepass;
    const hvt::TiledRenderManager::RenderResult handWrittenResult =
        handWritten.Run(f, f.sceneFramePass);
    ASSERT_TRUE(handWrittenResult);

    TiledRenderFlow renderer(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });
    const hvt::TiledRenderManager::RenderResult rendererResult = renderer.Run(f, f.sceneFramePass);
    ASSERT_TRUE(rendererResult);

    // The manager treats every client the same way: hand-written hooks over the passes
    // produce the same pixels as HVT's own frame-pass hooks — the same guide, so the same
    // image.
    ExpectIdentical(handWritten.image, renderer.image);
}

HVT_TEST(TestTiledRenderManager, FreeCameraPrepass_UsesThePlanningViewNotTheStaleCamera)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    // Two passes on the same scene: the first renders an interactive frame with view A, then
    // exports with view B; the second exports with view B directly. After any render, the
    // pass's renderParams.camera holds its own free camera — the prepass must not copy it, or
    // the first export would prepass depth from the stale view A.
    const GfMatrix4d viewA = f.stage.viewMatrix();
    const GfMatrix4d viewB = f.ViewMatrix();

    auto renderOneFrame = [&f](GfMatrix4d const& viewMatrix)
    {
        SetRenderParams(f.sceneFramePass, *f.testContext, f.stage, viewMatrix,
            GfVec2i(kTileSize, kTileSize),
            hvt::ViewParams::GetDefaultFraming(kTileSize, kTileSize));
        f.testContext->run(
            [&f]()
            {
                f.sceneFramePass->Render();
                return false;
            },
            f.sceneFramePass.get());
    };

    // Both passes render one interactive frame first, so they start the export in the same
    // state: the SSAO commit function reads renderParams.camera, which GetRenderTasks only
    // writes during a render, so a pass's first render would otherwise see an empty camera.
    // The first pass renders the frame with view A: its free camera then holds view A, the
    // stale view its prepass must not use. The second pass renders it with view B, the
    // export view: its own camera is not stale, so only the first pass's prepass can go
    // wrong.
    renderOneFrame(viewA);
    AddSSAOTask(f.sceneFramePass, kSampleRadius);

    SetRenderParams(f.SecondFramePass(), *f.testContext, f.stage, viewB,
        GfVec2i(kTileSize, kTileSize), hvt::ViewParams::GetDefaultFraming(kTileSize, kTileSize));
    f.testContext->run(
        [&f]()
        {
            f.SecondFramePass()->Render();
            return false;
        },
        f.SecondFramePass().get());
    AddSSAOTask(f.SecondFramePass(), kSampleRadius);

    TiledRenderFlow flowA(f, f.sceneFramePass, viewB, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });
    const hvt::TiledRenderManager::RenderResult resultA = flowA.Run(f, f.sceneFramePass);
    ASSERT_TRUE(resultA);

    TiledRenderFlow flowB(f, f.SecondFramePass(), viewB, GfVec2i(kImageWidth, kImageHeight),
        hvt::TiledRenderManager::DepthGuideSettings { /*scale=*/4 });
    const hvt::TiledRenderManager::RenderResult resultB = flowB.Run(f, f.SecondFramePass());
    ASSERT_TRUE(resultB);

    // Both exports planned with view B. The first pass's prepass must use the planning view,
    // not its stale free camera (which holds view A): with the guard, both prepasses use view B
    // and the images are identical. Without it, the first prepass would render depth through
    // the first pass's camera — view A — while the second pass's own camera holds view B:
    // different guides, a large image difference.
    ExpectIdentical(flowA.image, flowB.image);
}

// ===========================================================================
// The pass and the output
// ===========================================================================

HVT_TEST(TestTiledRenderManager, PassHygiene_RestoresThePassAfterEveryTile)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));

    // A client buffer size no tile would produce, so a hook that stops restoring it shows.
    const GfVec2i clientBufferSize(96, 64);
    f.sceneFramePass->params().renderBufferSize = clientBufferSize;
    const CameraUtilFraming clientFraming = f.sceneFramePass->params().viewInfo.framing;

    unsigned int tilesProgressCount = 0;
    flow.hooks.progress = [&](unsigned int, unsigned int)
    {
        // Mid-render, between two tiles: the pass already holds the client's values again.
        // This flow builds no guide, so every progress call follows a shaded tile.
        ++tilesProgressCount;
        EXPECT_EQ(f.sceneFramePass->params().renderBufferSize, clientBufferSize);
        EXPECT_EQ(f.sceneFramePass->params().viewInfo.framing, clientFraming);
        return true;
    };

    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);
    ASSERT_TRUE(result);

    // The mid-render checks above actually ran, and the pass was left in the client's state.
    EXPECT_GT(tilesProgressCount, 0u);
    EXPECT_EQ(f.sceneFramePass->params().renderBufferSize, clientBufferSize);
    EXPECT_EQ(f.sceneFramePass->params().viewInfo.framing, clientFraming);
}

HVT_TEST(TestTiledRenderManager, TileOutput_HandsEveryTileToTheClient)
{
    TiledRenderFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // The flow's composite, as the reference.
    TiledRenderFlow reference(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));
    const hvt::TiledRenderManager::RenderResult referenceResult = reference.Run(f, f.sceneFramePass);
    ASSERT_TRUE(referenceResult);

    // The client's own composite: every tile is handed over, and compositing into a client
    // buffer reproduces the flow's image byte for byte.
    std::vector<uint8_t> clientImage(static_cast<size_t>(kImageWidth) * kImageHeight * 4, 0);
    unsigned int receivedTileCount = 0;
    TiledRenderFlow flow(f, f.sceneFramePass, viewMatrix, GfVec2i(kImageWidth, kImageHeight));
    flow.hooks.tileOutput = [&clientImage, &receivedTileCount](hvt::TileContext const& tile,
                                uint8_t const* tilePixels, bool isTopDown)
    {
        ++receivedTileCount;
        EXPECT_TRUE(RenderingUtils::compositeTile(
            clientImage, GfVec2i(kImageWidth, kImageHeight), tile, tilePixels, isTopDown));
    };

    const hvt::TiledRenderManager::RenderResult result = flow.Run(f, f.sceneFramePass);

    ASSERT_TRUE(result);
    EXPECT_GT(receivedTileCount, 0u);
    ExpectIdentical(clientImage, reference.image);
}
