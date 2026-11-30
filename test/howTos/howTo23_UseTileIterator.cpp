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

#include <RenderingFramework/GpuImageCapture.h>
#include <RenderingFramework/ImageUtils.h>
#include <RenderingFramework/TestFlags.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/tileCompositor.h>
#include <hvt/engine/tileIterator.h>
#include <hvt/engine/viewportEngine.h>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

using namespace TestHelpers;
PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

//
// Creates a Storm frame pass rendering the stage.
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

} // namespace

//
// How to use the TileIterator class for tiled rendering.
//
// The iterator splits an image that is too large for a single render buffer into tiles. Each
// tile is rendered on its own, then the valid region of the tile (the tile minus its margin) is
// composited into a single full-resolution image — by the TileCompositor, which owns the
// margin skip and the row order of the backend's textures.
//
// This is the raw path: the client drives the frame pass and the tile loop itself. The
// TiledRenderManager how-to (howTo24_UseTiledRenderManager.cpp) wraps the same workflow behind
// one call.
//
HVT_TEST(howTo, useTileIterator)
{
    // The final image size. It is not a multiple of the valid tile size, so the last row and
    // column of tiles are partial.
    constexpr int kImageWidth  = 1200;
    constexpr int kImageHeight = 800;

    // The tile render buffer size and the margin on every side of a tile. No post-processing
    // effect runs here, but a margin is kept to show how the composite skips it.
    constexpr int kTileSize   = 256;
    constexpr int kTileMargin = 16;

    // Only one tile is rendered at a time, so the backend only needs a tile-sized window.
    auto context = TestHelpers::CreateTestContext(kTileSize, kTileSize);

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    // Shifts the model up and to the left. The default framing of the test scene is symmetric,
    // so a mirrored or misplaced tile would not change the image otherwise.
    const double shift = stage.computeStageBounds().GetSize().GetLength() * 0.1;
    const GfMatrix4d viewMatrix =
        stage.viewMatrix() * GfMatrix4d().SetTranslate(GfVec3d(-1.5 * shift, shift, 0.0));

    // Defines the frame pass.
    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr sceneFramePass;
    createFramePass(*context, stage, renderIndex, sceneFramePass);

    // Initializes the TileIterator.
    hvt::TileIterator tileIterator;
    ASSERT_TRUE(tileIterator.Initialize(
        GfVec2i(kImageWidth, kImageHeight), kTileMargin, GfVec2i(kTileSize, kTileSize)));

    // Configures the pass once, as for any frame: everything but the framing and the render
    // buffer size is tile-invariant.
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

    params.enablePresentation = context->presentationEnabled();

    // The composite of the valid tile regions: the TileCompositor skips each tile's margin
    // band, places the valid region at the tile's full-image position, and handles the row
    // order of the backend's textures.
    hvt::TileCompositor compositor(GfVec2i(kImageWidth, kImageHeight));

    // Reads the tiles back in the row order of the backend.
    GpuImageCapture gpuCapture;
    gpuCapture.flipVertically(context->_backend->imageCapture().flipVertically());
    const bool isTopDownRowOrder = !gpuCapture.flipVertically();

    hvt::TileContext tile;

    // Renders the current tile and composites it into the full image.
    auto render = [&]()
    {
        // The raw path: the client applies the tile to the pass itself.
        params.viewInfo.framing = tile.framing;

        sceneFramePass->Render();

        // Captures the tile and composites its valid region.
        gpuCapture.capture(sceneFramePass.get(), context->_backend->hgi(), kTileSize, kTileSize);
        EXPECT_TRUE(
            compositor.CompositeTile(tile, gpuCapture.rgba8Data().data(), isTopDownRowOrder));

        return false; // The tile is composited, no more frame is needed.
    };

    while (!tileIterator.IsDone())
    {
        tile = tileIterator.Next();
        context->run(render, sceneFramePass.get());
    }

    // Writes the composited image as a single PNG file.
    const hvt::TiledImage image = compositor.TakeImage();
    ASSERT_EQ(image.size, GfVec2i(kImageWidth, kImageHeight));

    static const std::filesystem::path filePath = getOutputDataFolder();
    const std::filesystem::path screenShotPath =
        context->_backend->getFilename(filePath, computedImageName + "_computed");

    ASSERT_TRUE(RenderingUtils::writeImage(
        screenShotPath, kImageWidth, kImageHeight, image.pixels, /*flipVertically=*/false));

    // Validates the composited image against the baseline one.
    ASSERT_TRUE(context->_backend->compareImage(computedImageName, imageFile));
}
