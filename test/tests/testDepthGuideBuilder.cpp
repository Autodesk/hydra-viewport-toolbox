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

// Tests of hvt::DepthGuideBuilder, the producer of the SSAO depth guide for tiled renders (see
// include/hvt/engine/depthGuideBuilder.h and docs/README.md, tiled rendering).

// glew.h has to be included first, through TestContextCreator.h.
#include <RenderingFramework/TestContextCreator.h>

#include <RenderingFramework/TestFlags.h>
#include <RenderingFramework/TiledTestSupport.h>

#include <hvt/engine/depthGuideBuilder.h>
#include <hvt/engine/framePass.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/taskManager.h>
#include <hvt/engine/tileIterator.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/tasks/aovInputTask.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>
#include <hvt/tasks/ssaoTask.h>
#include <hvt/tasks/textureObject.h>
#include <hvt/tasks/tileFramingUtils.h>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/presentTask.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hgi/blitCmds.h>
#include <pxr/imaging/hgi/blitCmdsOps.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

using namespace TestHelpers;
using namespace TiledTestSupport;
PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// Divides and rounds up. The divisor must be positive.
int CeilDiv(int value, int divisor)
{
    return (value + divisor - 1) / divisor;
}

// Renders the tile of the given framing (see TileContext::framing), the render buffer being the
// whole tile, and waits for the GPU.
void renderTile(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    hvt::FramePassPtr const& sceneFramePass, GfMatrix4d const& viewMatrix,
    CameraUtilFraming const& framing)
{
    SetRenderParams(sceneFramePass, context, stage, viewMatrix,
        GfVec2i(framing.dataWindow.GetWidth(), framing.dataWindow.GetHeight()), framing);

    sceneFramePass->Render();
    context._backend->waitForGPUIdle();
}

// The prepass callback of the tests: renders the tile through the test context.
hvt::DepthGuideBuilder::RenderTileFn MakeRenderTileFn(TestHelpers::TestContext& context,
    TestHelpers::TestStage& stage, hvt::FramePassPtr const& sceneFramePass,
    GfMatrix4d const& viewMatrix)
{
    return [&context, &stage, &sceneFramePass, &viewMatrix](hvt::TileContext const& tile)
    {
        context.run(
            [&context, &stage, &sceneFramePass, &viewMatrix, &tile]()
            {
                renderTile(context, stage, sceneFramePass, viewMatrix, tile.framing);
                return false; // The tile is rendered, no more frame is needed.
            },
            sceneFramePass.get());
    };
}

// Reads a float texture back, in the row order of the backend's textures.
std::vector<float> readBackFloatTexture(Hgi* hgi, HgiTextureHandle const& texture)
{
    const HgiTextureDesc& desc = texture->GetDescriptor();
    std::vector<float> texels(static_cast<size_t>(desc.dimensions[0]) * desc.dimensions[1]);

    HgiTextureGpuToCpuOp readBackOp {};
    readBackOp.gpuSourceTexture          = texture;
    readBackOp.cpuDestinationBuffer      = texels.data();
    readBackOp.destinationBufferByteSize = texels.size() * sizeof(float);
    HgiBlitCmdsUniquePtr blitCmds        = hgi->CreateBlitCmds();
    blitCmds->CopyTextureGpuToCpu(readBackOp);
    hgi->SubmitCmds(blitCmds.get(), HgiSubmitWaitTypeWaitUntilCompleted);

    return texels;
}

// Min-reduces a full-image depth, in texture row order, into its guide, in texture row order:
// each guide texel keeps the depth of the closest surface of its block of image pixels, the
// pixels beyond the image (a partial last block) being skipped.
std::vector<float> minReduce(
    std::vector<float> const& imageDepth, GfVec2i const& imageSize, int scale)
{
    const int guideW = CeilDiv(imageSize[0], scale);
    const int guideH = CeilDiv(imageSize[1], scale);
    std::vector<float> guide(static_cast<size_t>(guideW) * guideH, 1.0f);
    for (int y = 0; y < imageSize[1]; ++y)
    {
        for (int x = 0; x < imageSize[0]; ++x)
        {
            float& texel = guide[static_cast<size_t>(y / scale) * guideW + x / scale];
            texel        = std::min(texel, imageDepth[static_cast<size_t>(y) * imageSize[0] + x]);
        }
    }
    return guide;
}

} // namespace

// ===========================================================================
// Guide memory and scale selection
// ===========================================================================

TEST(TestDepthGuideBuilder, GetByteSize_IsTheGuideTexelCountTimesFourBytes)
{
    // A quarter of 15000x15000: ceil(15000/4)^2 texels, 4 bytes each (56 MB).
    EXPECT_EQ(hvt::DepthGuideBuilder::GetByteSize(GfVec2i(15000, 15000), 4),
        static_cast<size_t>(3750) * 3750 * 4);
    // The full-resolution guide of 6000x6000 is 144 MB.
    EXPECT_EQ(hvt::DepthGuideBuilder::GetByteSize(GfVec2i(6000, 6000), 1),
        static_cast<size_t>(6000) * 6000 * 4);
    // An odd image size rounds the guide up.
    EXPECT_EQ(hvt::DepthGuideBuilder::GetByteSize(GfVec2i(501, 351), 4),
        static_cast<size_t>(126) * 88 * 4);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetByteSize(GfVec2i(0, 100), 4), 0u);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetByteSize(GfVec2i(100, 100), 0), 0u);
}

TEST(TestDepthGuideBuilder, ChooseScale_PicksTheSmallestScaleThatFits)
{
    // The full-resolution guide of 6000x6000 is 144 MB.
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(
                  GfVec2i(6000, 6000), static_cast<size_t>(144) * 1000 * 1000),
        1);
    // A half-resolution budget (36 MB) picks the half scale.
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(
                  GfVec2i(6000, 6000), static_cast<size_t>(72) * 1000 * 1000),
        2);
    // A quarter-resolution budget (9 MB) picks the quarter scale.
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(
                  GfVec2i(6000, 6000), static_cast<size_t>(9) * 1000 * 1000),
        4);
    // No scale fits a budget smaller than the quarter guide.
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(GfVec2i(6000, 6000), 1u), 0);
    // A guide side above the maximum texture dimension is skipped, whatever the budget.
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(
                  GfVec2i(20000, 100), static_cast<size_t>(400) * 1000 * 1000),
        2);
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(GfVec2i(20000, 100), 1u), 0);
    EXPECT_EQ(hvt::DepthGuideBuilder::ChooseScale(GfVec2i(0, 100), 1000u), 0);
}

TEST(TestDepthGuideBuilder, GetDepthPrepassMargin_CoversTheBlockReachRoundedUpToEven)
{
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(1), 0);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(2), 2);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(3), 2);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(4), 4);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(5), 4);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(0), 0);
    EXPECT_EQ(hvt::DepthGuideBuilder::GetDepthPrepassMargin(-4), 0);
}

// ===========================================================================
// Prepass ownership (no rendering)
// ===========================================================================

TEST(TestDepthGuideBuilder, PrepassOwnership_EveryGuideTexelIsOwnedExactlyOnce)
{
    struct Case
    {
        GfVec2i imageSize;
        int tileSize;
        int scale;
    };
    const Case cases[] = {
        { GfVec2i(501, 351), 128, 1 },
        { GfVec2i(501, 351), 128, 2 },
        { GfVec2i(501, 351), 128, 4 },
        { GfVec2i(4097, 803), 256, 4 },
        { GfVec2i(64, 64), 64, 4 }, // One tile per axis, with a margin.
        { GfVec2i(1000, 1000), 1000, 2 },
    };

    for (Case const& testCase : cases)
    {
        const int margin = hvt::DepthGuideBuilder::GetDepthPrepassMargin(testCase.scale);
        const int guideW = CeilDiv(testCase.imageSize[0], testCase.scale);
        const int guideH = CeilDiv(testCase.imageSize[1], testCase.scale);

        // The ownership is verified in both row orders of the backends.
        for (const bool isTopDown : { false, true })
        {
            hvt::TileIterator prepass;
            ASSERT_TRUE(prepass.Initialize(
                testCase.imageSize, margin, GfVec2i(testCase.tileSize, testCase.tileSize)));

            std::vector<int> ownerCount(static_cast<size_t>(guideW) * guideH, 0);

            for (unsigned int row = 0; row < prepass.GetNumberOfRows(); ++row)
            {
                for (unsigned int col = 0; col < prepass.GetNumberOfColumns(); ++col)
                {
                    const hvt::TileContext tile = prepass.GetTile(row, col);

                    // The valid region of the tile, in texture row order: the y-down convention
                    // of the tile coordinates flips on a bottom-up backend.
                    const int validMinY = isTopDown ? tile.minCoordinate[1]
                                                    : testCase.imageSize[1] - tile.maxCoordinate[1];
                    const int validMaxY = isTopDown ? tile.maxCoordinate[1]
                                                    : testCase.imageSize[1] - tile.minCoordinate[1];

                    // The guide texels the tile owns: those whose block of image pixels starts
                    // in the valid region, i.e. [ceil(v0/s), ceil(v1/s)) per axis.
                    const GfVec2i guideOrigin(CeilDiv(tile.minCoordinate[0], testCase.scale),
                        CeilDiv(validMinY, testCase.scale));
                    const GfVec2i guideEnd(CeilDiv(tile.maxCoordinate[0], testCase.scale),
                        CeilDiv(validMaxY, testCase.scale));

                    // The buffer origin, in texture row order, from the framing of the tile.
                    GfVec2i pixelOffset, imageSize;
                    hvt::ComputeImagePixelOffset(tile.framing,
                        GfVec2i(testCase.tileSize, testCase.tileSize), isTopDown, &pixelOffset,
                        &imageSize);
                    ASSERT_EQ(imageSize, testCase.imageSize);

                    for (int gy = guideOrigin[1]; gy < guideEnd[1]; ++gy)
                    {
                        for (int gx = guideOrigin[0]; gx < guideEnd[0]; ++gx)
                        {
                            ++ownerCount[static_cast<size_t>(gy) * guideW + gx];

                            // Every pixel of the block lies inside the tile buffer: the prepass
                            // margin covers the reach of the block past the valid region.
                            for (int j = 0; j < testCase.scale; ++j)
                            {
                                for (int i = 0; i < testCase.scale; ++i)
                                {
                                    const GfVec2i imagePixel(
                                        gx * testCase.scale + i, gy * testCase.scale + j);
                                    if (imagePixel[0] >= imageSize[0] ||
                                        imagePixel[1] >= imageSize[1])
                                    {
                                        continue; // A partial last block.
                                    }

                                    const GfVec2i bufferPixel = imagePixel - pixelOffset;
                                    ASSERT_GE(bufferPixel[0], 0);
                                    ASSERT_LT(bufferPixel[0], testCase.tileSize);
                                    ASSERT_GE(bufferPixel[1], 0);
                                    ASSERT_LT(bufferPixel[1], testCase.tileSize);
                                }
                            }
                        }
                    }
                }
            }

            // Every guide texel is owned exactly once.
            for (size_t i = 0; i < ownerCount.size(); ++i)
            {
                ASSERT_EQ(ownerCount[i], 1) << "guide texel " << i << " of " << ownerCount.size();
            }
        }
    }
}

// ===========================================================================
// Argument validation
// ===========================================================================

HVT_TEST(TestDepthGuideBuilder, IncompleteGuide_IsNeverHandedOut)
{
    auto context = TestHelpers::CreateTestContext(64, 64);

    hvt::DepthGuideBuilder builder(
        context->_backend->hgi(), hvt::DepthGuideBuilder::Reduction::Cpu);
    ASSERT_TRUE(builder.Begin(GfVec2i(200, 100), /*scale=*/4));

    // Begun, but no tile accumulated: an incomplete guide is never handed out.
    EXPECT_FALSE(builder.IsComplete());
    EXPECT_FALSE(builder.GetGuide());

    // A tile whose framing implies a margin of 1, smaller than the 3 a scale of 4 needs: a
    // pixel block would read outside the tile buffer.
    hvt::TileContext tile;
    tile.minCoordinate = GfVec2i(0, 0);
    tile.maxCoordinate = GfVec2i(62, 62);
    const GfRange2f displayWindow(GfVec2f(1.f, 1.f), GfVec2f(201.f, 101.f));
    tile.framing = CameraUtilFraming(displayWindow, GfRect2i(GfVec2i(0, 0), 64, 64));

    // The texture is never read, as the tile is rejected.
    HgiTextureDesc desc;
    desc.dimensions = GfVec3i(64, 64, 1);
    desc.format     = HgiFormatFloat32;
    FakeTexture depthTexture(desc);

    TfErrorMark mark;
    builder.AccumulateTile(tile, HgiTextureHandle(&depthTexture, 1));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // The tile was rejected, so the guide stays incomplete.
    EXPECT_FALSE(builder.IsComplete());
    EXPECT_FALSE(builder.GetGuide());
}

// ===========================================================================
// The reduction, against the CPU reference and the untiled depth
// ===========================================================================

HVT_TEST(TestDepthGuideBuilder, Build_MatchesAMinReduceOfTheUntiledDepthOnTheGpuAndCpu)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    auto& context               = *f.testContext;
    const GfMatrix4d viewMatrix = f.ViewMatrix();

    // Renders the full image in a single buffer and reads its depth AOV back, in the row order
    // of the backend's textures.
    RenderWholeImage(f, f.sceneFramePass, viewMatrix);
    const std::vector<float> untiledDepth = readBackFloatTexture(
        context._backend->hgi(), f.sceneFramePass->GetRenderTexture(HdAovTokens->depth));

    const auto renderTileFn = MakeRenderTileFn(context, f.stage, f.PrepassFramePass(), viewMatrix);
    const GfVec2i imageSize(kImageWidth, kImageHeight);

    for (const int scale : { 1, 2, 4 })
    {
        hvt::DepthGuideBuilder gpuBuilder(context._backend->hgi());
        hvt::TextureObjectPtr const gpuDepthGuide = gpuBuilder.Build(
            *f.PrepassFramePass(), imageSize, scale, GfVec2i(kTileSize, kTileSize), renderTileFn);
        ASSERT_TRUE(gpuDepthGuide);
        EXPECT_EQ(gpuDepthGuide->GetScale(), scale);
        EXPECT_EQ(gpuDepthGuide->GetImageSize(), imageSize);

        const std::vector<float> guide =
            readBackFloatTexture(context._backend->hgi(), gpuDepthGuide->GetTexture());
        const std::vector<float> expected = minReduce(untiledDepth, imageSize, scale);
        ASSERT_EQ(guide.size(), expected.size());

        // The prepass-built guide equals a min-reduce of the untiled depth, up to one
        // quantization step of the depth buffer: the prepass tiles and the untiled render
        // rasterize through different projection matrices (the framing scales the projection
        // to the buffer), so the interpolated depth of a handful of pixels falls on the other
        // side of a 24-bit quantization boundary. A min is exact, so any larger difference
        // would be a real defect e.g. a misplaced tile or a wrong block.
        float maxDiff    = 0.0f;
        size_t diffCount = 0;
        for (size_t i = 0; i < guide.size(); ++i)
        {
            const float diff = std::fabs(guide[i] - expected[i]);
            if (diff > 0.0f)
            {
                ++diffCount;
                maxDiff = std::max(maxDiff, diff);
            }
        }
        // One step of a [0, 1] depth quantized to 24 bits.
        constexpr float kDepthQuantum = 1.0f / (1 << 24);
        EXPECT_LE(maxDiff, kDepthQuantum)
            << "scale " << scale << ": " << diffCount << " of " << guide.size()
            << " guide texels differ from the untiled min-reduce";

        // The CPU reference reduction produces the same guide as the GPU one, bit for bit: a min
        // over the same depth values is exact. The reductions share no code, so the scales
        // without (1) and with (4) partial blocks are enough to tell them apart.
        if (scale != 2)
        {
            hvt::DepthGuideBuilder cpuBuilder(
                context._backend->hgi(), hvt::DepthGuideBuilder::Reduction::Cpu);
            hvt::TextureObjectPtr const cpuDepthGuide = cpuBuilder.Build(*f.PrepassFramePass(),
                imageSize, scale, GfVec2i(kTileSize, kTileSize), renderTileFn);
            ASSERT_TRUE(cpuDepthGuide);
            EXPECT_EQ(
                guide, readBackFloatTexture(context._backend->hgi(), cpuDepthGuide->GetTexture()))
                << "scale " << scale;
        }
    }
}

// ===========================================================================
// Task handling
// ===========================================================================

HVT_TEST(TestDepthGuideBuilder, Build_RejectsAPassThatIsNotDepthOnly)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    // Build overwrites the render outputs of its pass: a shaded pass would stop rendering color.
    const TfTokenVector shadedRenderOutputs = f.sceneFramePass->params().renderOutputs;
    bool rendered                           = false;

    hvt::DepthGuideBuilder builder(f.testContext->_backend->hgi());
    TfErrorMark mark;
    EXPECT_FALSE(builder.Build(*f.sceneFramePass, GfVec2i(kImageWidth, kImageHeight),
        /*scale=*/4, GfVec2i(kTileSize, kTileSize),
        [&rendered](hvt::TileContext const&) { rendered = true; }));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    EXPECT_FALSE(rendered);
    EXPECT_EQ(f.sceneFramePass->params().renderOutputs, shadedRenderOutputs);
    EXPECT_FALSE(builder.GetGuide());
}

HVT_TEST(TestDepthGuideBuilder, Build_RejectsACallbackThatChangesTheTileFraming)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    // The callback renders every tile with the framing of the whole image, instead of the tile
    // framing the builder set.
    const GfMatrix4d viewMatrix = f.ViewMatrix();
    const CameraUtilFraming wrongFraming(
        GfRange2f(GfVec2f(0.f, 0.f), GfVec2f(kImageWidth, kImageHeight)),
        GfRect2i(GfVec2i(0, 0), kTileSize, kTileSize));
    int renderedTiles = 0;
    const hvt::DepthGuideBuilder::RenderTileFn wrongFramingFn =
        [&f, &viewMatrix, &wrongFraming, &renderedTiles](hvt::TileContext const&)
    {
        ++renderedTiles;
        f.testContext->run(
            [&f, &viewMatrix, &wrongFraming]()
            {
                renderTile(*f.testContext, f.stage, f.PrepassFramePass(), viewMatrix, wrongFraming);
                return false; // The tile is rendered, no more frame is needed.
            },
            f.PrepassFramePass().get());
    };

    hvt::DepthGuideBuilder builder(f.testContext->_backend->hgi());
    TfErrorMark mark;
    EXPECT_FALSE(builder.Build(*f.PrepassFramePass(), GfVec2i(kImageWidth, kImageHeight),
        /*scale=*/4, GfVec2i(kTileSize, kTileSize), wrongFramingFn));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // The prepass stopped at the first tile and left no guide.
    EXPECT_EQ(renderedTiles, 1);
    EXPECT_FALSE(builder.GetGuide());
}

HVT_TEST(TestDepthGuideBuilder, Build_SetsTheTileFramingBeforeTheCallback)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    // The callback only renders: the builder placed the tile on the frame pass.
    const GfMatrix4d viewMatrix                               = f.ViewMatrix();
    int renderedTiles                                         = 0;
    const hvt::DepthGuideBuilder::RenderTileFn checkFramingFn = [&f, &viewMatrix, &renderedTiles](
                                                                    hvt::TileContext const& tile)
    {
        ++renderedTiles;
        auto const& params = f.PrepassFramePass()->params();
        EXPECT_EQ(params.viewInfo.framing, tile.framing);
        EXPECT_EQ(params.renderBufferSize,
            GfVec2i(tile.framing.dataWindow.GetWidth(), tile.framing.dataWindow.GetHeight()));
        f.testContext->run(
            [&f, &viewMatrix, &tile]()
            {
                renderTile(*f.testContext, f.stage, f.PrepassFramePass(), viewMatrix, tile.framing);
                return false; // The tile is rendered, no more frame is needed.
            },
            f.PrepassFramePass().get());
    };

    hvt::DepthGuideBuilder builder(f.testContext->_backend->hgi());
    EXPECT_TRUE(builder.Build(*f.PrepassFramePass(), GfVec2i(kImageWidth, kImageHeight),
        /*scale=*/4, GfVec2i(kTileSize, kTileSize), checkFramingFn));
    EXPECT_GT(renderedTiles, 1);
}

HVT_TEST(TestDepthGuideBuilder, SetSSAODepthGuide_WiresTheGuideIntoEverySSAOTaskAndNullClearsIt)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    hvt::TaskManagerPtr const& taskManager = f.sceneFramePass->GetTaskManager();

    // Two SSAO tasks with different effect parameters.
    hvt::SSAOTaskParams paramsA;
    paramsA.ao.isEnabled = true;
    paramsA.ao.amount    = 1.5f;
    const SdfPath ssaoTaskA =
        taskManager->AddTask<hvt::SSAOTask>(hvt::SSAOTask::GetToken(), paramsA, nullptr);

    hvt::SSAOTaskParams paramsB;
    paramsB.ao.isEnabled = true;
    paramsB.ao.amount    = 2.5f;
    const SdfPath ssaoTaskB =
        taskManager->AddTask<hvt::SSAOTask>(TfToken("ssaoTaskB"), paramsB, nullptr);

    // The guide texture is never read: the guide only has to be a valid object.
    FakeTexture texture;
    hvt::TextureObjectPtr const depthGuide = std::make_shared<hvt::TextureObject>(
        nullptr, HgiTextureHandle(&texture, 1), GfVec2i(200, 150), /*scale=*/4);

    // The guide is wired into the tasks, never into their parameters.
    EXPECT_EQ(hvt::SetSSAODepthGuide(*taskManager, depthGuide), 2u);
    for (SdfPath const& taskPath : { ssaoTaskA, ssaoTaskB })
    {
        auto const task = dynamic_cast<hvt::SSAOTask const*>(taskManager->GetTask(taskPath).get());
        ASSERT_TRUE(task);
        EXPECT_EQ(task->GetDepthGuide(), depthGuide);
    }
    EXPECT_EQ(
        taskManager->GetTaskValue(ssaoTaskA, HdTokens->params).Get<hvt::SSAOTaskParams>().ao.amount,
        1.5f);
    EXPECT_EQ(
        taskManager->GetTaskValue(ssaoTaskB, HdTokens->params).Get<hvt::SSAOTaskParams>().ao.amount,
        2.5f);

    EXPECT_EQ(hvt::SetSSAODepthGuide(*taskManager, nullptr), 2u);
    for (SdfPath const& taskPath : { ssaoTaskA, ssaoTaskB })
    {
        auto const task = dynamic_cast<hvt::SSAOTask const*>(taskManager->GetTask(taskPath).get());
        ASSERT_TRUE(task);
        EXPECT_FALSE(task->GetDepthGuide());
    }
}

HVT_TEST(TestDepthGuideBuilder, BuiltGuide_OutlivesARebuildAndTheBuilder)
{
    SceneFixture f;
    f.OpenScene();
    ASSERT_TRUE(f.IsOpen());

    Hgi* hgi                    = f.testContext->_backend->hgi();
    const GfMatrix4d viewMatrix = f.ViewMatrix();
    const auto renderTileFn =
        MakeRenderTileFn(*f.testContext, f.stage, f.PrepassFramePass(), viewMatrix);

    hvt::TextureObjectPtr firstGuide;
    std::vector<float> firstTexels;
    {
        hvt::DepthGuideBuilder builder(hgi);
        firstGuide = builder.Build(*f.PrepassFramePass(), GfVec2i(kImageWidth, kImageHeight),
            /*scale=*/4, GfVec2i(kTileSize, kTileSize), renderTileFn);
        ASSERT_TRUE(firstGuide);
        firstTexels = readBackFloatTexture(hgi, firstGuide->GetTexture());

        // A rebuild hands out a new guide, and leaves the first one untouched.
        hvt::TextureObjectPtr const secondGuide =
            builder.Build(*f.PrepassFramePass(), GfVec2i(kImageWidth, kImageHeight), /*scale=*/2,
                GfVec2i(kTileSize, kTileSize), renderTileFn);
        ASSERT_TRUE(secondGuide);
        EXPECT_NE(secondGuide, firstGuide);
        EXPECT_NE(secondGuide->GetTexture(), firstGuide->GetTexture());
    }

    // The builder is gone, the first guide is still alive and holds the same depth.
    ASSERT_TRUE(firstGuide->GetTexture());
    EXPECT_EQ(firstGuide->GetScale(), 4);
    EXPECT_EQ(readBackFloatTexture(hgi, firstGuide->GetTexture()), firstTexels);
}
