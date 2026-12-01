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

// Test support shared by the tiled rendering unit tests (testTiledRenderManager.cpp,
// testDepthGuideBuilder.cpp, testTaskHelpers.cpp): a scene fixture, the frame pass parameters of
// a render, a texture without GPU resource, and the single-buffer reference render.
//
// glew.h has to be included first, through TestContextCreator.h, before this header.

#include <RenderingFramework/FakeTexture.h>
#include <RenderingFramework/TestContextCreator.h>
#include <RenderingFramework/TestHelpers.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/viewportEngine.h>

#include <pxr/base/gf/camera.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <memory>

namespace TiledTestSupport
{

using TestSupport::FakeTexture;

// The test image: odd sizes, so the last row and column of tiles (and of pixel blocks) are partial
// at every margin and scale, and small enough to keep the rendering tests fast. It fits a single
// render buffer, so a single-buffer reference render exists.
constexpr int kImageWidth  = 501;
constexpr int kImageHeight = 351;

// The tile size hint; the render tests run through a tile-sized window.
constexpr int kTileSize = 128;

// A test context, a stage and a Storm frame pass rendering it.
struct SceneFixture
{
    std::shared_ptr<TestHelpers::TestContext> testContext;
    TestHelpers::TestStage stage;
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;

    // Created on first use: a second shaded pass, and a depth-only pass.
    hvt::FramePassPtr secondFramePass;
    hvt::FramePassPtr prepassFramePass;

    explicit SceneFixture(int contextSize = kTileSize) :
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

        PXR_NS::HdSceneIndexBaseRefPtr sceneIndex =
            hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
        renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, PXR_NS::SdfPath::AbsoluteRootPath());

        hvt::FramePassDescriptor passDesc;
        passDesc.renderIndex = renderIndex->RenderIndex();
        passDesc.uid         = PXR_NS::SdfPath("/sceneFramePass");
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
            passDesc.renderIndex = renderIndex->RenderIndex();
            passDesc.uid         = PXR_NS::SdfPath("/sceneFramePass2");
            secondFramePass      = hvt::ViewportEngine::CreateFramePass(passDesc);
        }
        return secondFramePass;
    }

    // A depth-only pass on the same scene, for the depth prepass.
    hvt::FramePassPtr const& PrepassFramePass()
    {
        if (!prepassFramePass)
        {
            hvt::FramePassDescriptor passDesc;
            passDesc.renderIndex = renderIndex->RenderIndex();
            passDesc.uid         = PXR_NS::SdfPath("/depthPrepassFramePass");
            prepassFramePass     = hvt::ViewportEngine::CreateFramePass(
                passDesc, hvt::FramePass::PresetTaskLists::DepthOnly);
        }
        return prepassFramePass;
    }

    // An asymmetric view: the default framing of the test scene is symmetric, so a mirrored or
    // misplaced tile would not change the image otherwise.
    PXR_NS::GfMatrix4d ViewMatrix() const
    {
        const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
        return stage.viewMatrix() *
            PXR_NS::GfMatrix4d().SetTranslate(PXR_NS::GfVec3d(-1.5 * shift, shift, 0.0));
    }
};

// Sets the frame pass parameters shared by every render of the tests.
// \param projectionMatrix The projection, or null for the stage's perspective one.
inline void SetRenderParams(hvt::FramePassPtr const& pass, TestHelpers::TestContext& context,
    TestHelpers::TestStage& stage, PXR_NS::GfMatrix4d const& viewMatrix,
    PXR_NS::GfVec2i const& bufferSize, PXR_NS::CameraUtilFraming const& framing,
    PXR_NS::GfMatrix4d const* projectionMatrix = nullptr)
{
    auto& params = pass->params();

    params.renderBufferSize = bufferSize;
    params.visualizeAOV     = PXR_NS::HdAovTokens->color;

    params.viewInfo.viewMatrix = viewMatrix;
    params.viewInfo.projectionMatrix =
        projectionMatrix ? *projectionMatrix : stage.projectionMatrix();
    // The ortho flag follows the projection matrix.
    PXR_NS::GfCamera classifier;
    classifier.SetFromViewAndProjectionMatrix(
        params.viewInfo.viewMatrix, params.viewInfo.projectionMatrix);
    params.viewInfo.isOrtho  = classifier.GetProjection() == PXR_NS::GfCamera::Orthographic;
    params.viewInfo.lights   = stage.defaultLights();
    params.viewInfo.material = stage.defaultMaterial();
    params.viewInfo.ambient  = stage.defaultAmbient();
    params.viewInfo.framing  = framing;

    params.colorspace      = PXR_NS::HdxColorCorrectionTokens->sRGB;
    params.backgroundColor = TestHelpers::ColorDarkGrey;
    params.selectionColor  = TestHelpers::ColorYellow;

    params.enablePresentation = context.presentationEnabled();
}

// Renders the whole test image in a single buffer with the given pass and waits for the GPU: the
// reference of the tiled renders. The caller reads back the AOV it needs.
inline void RenderWholeImage(SceneFixture& f, hvt::FramePassPtr const& pass,
    PXR_NS::GfMatrix4d const& viewMatrix, PXR_NS::GfMatrix4d const* projectionMatrix = nullptr)
{
    TestHelpers::TestContext& context = *f.testContext;
    SetRenderParams(pass, context, f.stage, viewMatrix,
        PXR_NS::GfVec2i(kImageWidth, kImageHeight),
        PXR_NS::CameraUtilFraming(
            PXR_NS::GfRange2f(PXR_NS::GfVec2f(0.f, 0.f), PXR_NS::GfVec2f(kImageWidth, kImageHeight)),
            PXR_NS::GfRect2i(PXR_NS::GfVec2i(0, 0), kImageWidth, kImageHeight)),
        projectionMatrix);
    context.run(
        [&pass]()
        {
            pass->Render();
            return false; // The image is rendered, no more frame is needed.
        },
        pass.get());
    context._backend->waitForGPUIdle();
}

} // namespace TiledTestSupport
