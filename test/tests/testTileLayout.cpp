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

#include <RenderingFramework/TestFlags.h>

#include <hvt/engine/taskManager.h>
#include <hvt/engine/tileIterator.h>
#include <hvt/engine/tileLayout.h>
#include <hvt/engine/viewportEngine.h>

#include <hvt/tasks/depthGuide.h>
#include <hvt/tasks/screenSpaceKernelEffect.h>
#include <hvt/tasks/ssaoTask.h>

#include <pxr/base/gf/frustum.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <limits>
#include <memory>
#include <string>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// A minimal task reporting, through the ScreenSpaceKernelEffect interface, the margin held
// by its parameters i.e., an int value.
class FakeEffectTask : public HdTask, public hvt::ScreenSpaceKernelEffect
{
public:
    FakeEffectTask(HdSceneDelegate* /* delegate */, SdfPath const& uid) : HdTask(uid) {}

    void Sync(
        HdSceneDelegate* /* delegate */, HdTaskContext* /* ctx */, HdDirtyBits* dirtyBits) override
    {
        *dirtyBits = HdChangeTracker::Clean;
    }
    void Prepare(HdTaskContext* /* ctx */, HdRenderIndex* /* renderIndex */) override {}
    void Execute(HdTaskContext* /* ctx */) override {}

    int ComputeRequiredMargin(hvt::ScreenSpaceKernelEffect::MarginContext const& /* context */,
        VtValue const& params) const override
    {
        return params.IsHolding<int>() ? params.UncheckedGet<int>() : 0;
    }
};

// A minimal task that is not a post-processing effect, so it must be ignored.
class FakePlainTask : public HdTask
{
public:
    FakePlainTask(HdSceneDelegate* /* delegate */, SdfPath const& uid) : HdTask(uid) {}

    void Sync(
        HdSceneDelegate* /* delegate */, HdTaskContext* /* ctx */, HdDirtyBits* dirtyBits) override
    {
        *dirtyBits = HdChangeTracker::Clean;
    }
    void Prepare(HdTaskContext* /* ctx */, HdRenderIndex* /* renderIndex */) override {}
    void Execute(HdTaskContext* /* ctx */) override {}
};

// A task manager on a Storm render index, to test ComputeTileLayout.
struct TaskManagerFixture
{
    std::shared_ptr<TestHelpers::TestContext> testContext;
    hvt::RenderIndexProxyPtr renderIndexProxy;
    std::unique_ptr<hvt::TaskManager> taskManager;

    TaskManagerFixture()
    {
        testContext = TestHelpers::CreateTestContext();

        hvt::RendererDescriptor rendererDesc;
        rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
        rendererDesc.rendererName = "HdStormRendererPlugin";
        hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

        taskManager = std::make_unique<hvt::TaskManager>(
            SdfPath("/TestTileLayout"), renderIndexProxy->RenderIndex());
    }

    ~TaskManagerFixture() { taskManager = nullptr; }

    // Adds a fake effect task reporting the given margin.
    SdfPath AddEffect(std::string const& name, int margin)
    {
        return taskManager->AddTask<FakeEffectTask>(TfToken(name), margin, nullptr);
    }
};

// A margin context for an image of the given resolution, with an identity view.
hvt::ScreenSpaceKernelEffect::MarginContext MakeMarginContext(GfVec2i const& imageResolution)
{
    hvt::ScreenSpaceKernelEffect::MarginContext context;
    context.imageResolution = imageResolution;
    return context;
}

// Computes the tile layout for the effects of the task manager, then initializes the iterator
// with it — the composition that replaces the removed task-driven TileIterator::Initialize.
// The iterator must be constructed with the same maximum tile size.
bool InitializeFromLayout(hvt::TileIterator& iterator, hvt::TaskManager& taskManager,
    GfVec2i const& tileSizeHint, int maxTileSize,
    hvt::ScreenSpaceKernelEffect::MarginContext const& context)
{
    const hvt::TileLayout layout =
        hvt::ComputeTileLayout(taskManager, tileSizeHint, maxTileSize, context);
    return iterator.Initialize(context.imageResolution, layout.margin, layout.tileSize);
}

} // namespace

// ===========================================================================
// ComputeTileLayout
// ===========================================================================

HVT_TEST(TestTileLayout, SumsTheEffectMargins)
{
    TaskManagerFixture f;
    f.taskManager->AddTask<FakePlainTask>(TfToken("plain"), 0, nullptr);
    f.AddEffect("effect1", 3);
    f.AddEffect("effect2", 10);

    hvt::TileIterator iterator;
    const auto context = MakeMarginContext(GfVec2i(100, 100));
    ASSERT_TRUE(InitializeFromLayout(
        iterator, *f.taskManager, GfVec2i(64, 64), hvt::TileIterator::kMaxTileSize, context));

    // An effect reads the output of the previous ones, so the margins add up: 3 + 10 = 13,
    // rounded up to 14. Tasks that are not effects are ignored.
    EXPECT_EQ(iterator.GetTileMargin(), 14);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(64, 64));

    // 64 - 2 * 14 = 36 valid pixels per tile: ceil(100 / 36) = 3 tiles per axis.
    EXPECT_EQ(iterator.GetNumberOfRows(), 3u);
    EXPECT_EQ(iterator.GetNumberOfColumns(), 3u);
}

HVT_TEST(TestTileLayout, WithoutEffectTasksKeepsAZeroMargin)
{
    TaskManagerFixture f;

    hvt::TileIterator iterator;
    const auto context = MakeMarginContext(GfVec2i(100, 100));
    ASSERT_TRUE(InitializeFromLayout(
        iterator, *f.taskManager, GfVec2i(64, 64), hvt::TileIterator::kMaxTileSize, context));
    EXPECT_EQ(iterator.GetTileMargin(), 0);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(64, 64));
    EXPECT_EQ(iterator.GetNumberOfTiles(), 4u);

    // A negative effect margin counts as zero instead of rejecting the tiling, or reducing the
    // margin of the other effects.
    f.AddEffect("negative", -5);
    f.AddEffect("positive", 6);
    ASSERT_TRUE(InitializeFromLayout(
        iterator, *f.taskManager, GfVec2i(64, 64), hvt::TileIterator::kMaxTileSize, context));
    EXPECT_EQ(iterator.GetTileMargin(), 6);
}

HVT_TEST(TestTileLayout, CapsTheMarginAndGrowsTheTileSize)
{
    TaskManagerFixture f;
    const SdfPath effect = f.AddEffect("effect", 100000);

    // The margin cap is a quarter of the maximum tile size, rounded down to an even value.
    hvt::TileIterator iterator(256);
    const auto context = MakeMarginContext(GfVec2i(1000, 1000));

    // The margin is capped at (256 / 4) & ~1 = 64, and the tile size grows to 4 * 64 = 256.
    // The uncapped requirement is reported, so a client sees a seam-prone capped margin per
    // render, not only in the first warning of the process.
    const hvt::TileLayout capped =
        hvt::ComputeTileLayout(*f.taskManager, GfVec2i(100, 100), 256, context);
    EXPECT_EQ(capped.requiredMargin, 100000);
    EXPECT_EQ(capped.margin, 64);
    EXPECT_EQ(capped.tileSize, GfVec2i(256, 256));
    ASSERT_TRUE(iterator.Initialize(context.imageResolution, capped.margin, capped.tileSize));
    EXPECT_EQ(iterator.GetTileMargin(), 64);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(256, 256));

    // A smaller margin still grows the tile size to four times the margin; below the cap,
    // the requirement and the margin are the same.
    ASSERT_TRUE(f.taskManager->SetTaskValue(effect, HdTokens->params, VtValue(30)));
    const hvt::TileLayout uncapped =
        hvt::ComputeTileLayout(*f.taskManager, GfVec2i(100, 100), 256, context);
    EXPECT_EQ(uncapped.requiredMargin, uncapped.margin);
    EXPECT_EQ(uncapped.margin, 30);
    EXPECT_EQ(uncapped.tileSize, GfVec2i(120, 120));
    ASSERT_TRUE(iterator.Initialize(context.imageResolution, uncapped.margin, uncapped.tileSize));
    EXPECT_EQ(iterator.GetTileMargin(), 30);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(120, 120));

    // A hint larger than the maximum tile size is clamped instead of being rejected.
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(1000, 1000), 256, context));
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(256, 256));

    // An odd hint is rounded down to an even tile size, which keeps the 2x2 pixel quads of an
    // effect aligned between tiles, like the even margin does.
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(255, 255), 256, context));
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(254, 254));
}

HVT_TEST(TestTileLayout, FallsBackToTheClassDefaultForANonPositiveMaxTileSize)
{
    TaskManagerFixture f;
    f.AddEffect("effect", 100000);

    // A non-positive maximum falls back to the TileIterator class default (4096), like its
    // constructor does: the margin caps at (4096 / 4) & ~1 = 1024 and the tile size grows to
    // 4 * 1024 = 4096.
    const auto context = MakeMarginContext(GfVec2i(1000, 1000));
    const hvt::TileLayout layout =
        hvt::ComputeTileLayout(*f.taskManager, GfVec2i(64, 64), /*maxTileSize=*/0, context);
    EXPECT_EQ(layout.margin, 1024);
    EXPECT_EQ(layout.tileSize, GfVec2i(4096, 4096));
}

HVT_TEST(TestTileLayout, SaturatesTheSumOfHugeMargins)
{
    TaskManagerFixture f;
    f.AddEffect("effect1", std::numeric_limits<int>::max());
    f.AddEffect("effect2", std::numeric_limits<int>::max());

    // The sum must not overflow into a negative, or small, margin.
    hvt::TileIterator iterator(256);
    const auto context = MakeMarginContext(GfVec2i(1000, 1000));
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(100, 100), 256, context));
    EXPECT_EQ(iterator.GetTileMargin(), 64);
}

HVT_TEST(TestTileLayout, InitializeFailsForInvalidArguments)
{
    TaskManagerFixture f;
    const SdfPath effect = f.AddEffect("effect", 8);

    hvt::TileIterator iterator;
    const auto context = MakeMarginContext(GfVec2i(100, 100));

    // An invalid image resolution fails the TileIterator::Initialize, like the task-driven
    // overload did.
    TfErrorMark mark;
    EXPECT_FALSE(InitializeFromLayout(iterator, *f.taskManager, GfVec2i(64, 64),
        hvt::TileIterator::kMaxTileSize, MakeMarginContext(GfVec2i(0, 100))));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A non-positive hint grows to four times the effect margin, so it only stays invalid when
    // no effect asks for a margin.
    ASSERT_TRUE(InitializeFromLayout(
        iterator, *f.taskManager, GfVec2i(0, 64), hvt::TileIterator::kMaxTileSize, context));
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(32, 64));

    // A disabled effect is ignored, so the non-positive hint stays invalid.
    f.taskManager->EnableTask(effect, false);
    EXPECT_FALSE(InitializeFromLayout(
        iterator, *f.taskManager, GfVec2i(0, 64), hvt::TileIterator::kMaxTileSize, context));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    EXPECT_EQ(iterator.GetNumberOfTiles(), 0u);
    EXPECT_TRUE(iterator.IsDone());
}

HVT_TEST(TestTileLayout, RunsTheCommitFunctionsBeforeComputingTheMargin)
{
    TaskManagerFixture f;

    // The stored parameters hold a margin of 3; the commit function sets it to 10, whatever
    // the stored value i.e., idempotently, like the documented contract requires.
    int commitRunCount = 0;
    auto fnCommit = [&commitRunCount](hvt::TaskManager::GetTaskValueFn const& /* fnGetValue */,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    {
        ++commitRunCount;
        fnSetValue(HdTokens->params, VtValue(10));
    };
    f.taskManager->AddTask<FakeEffectTask>(TfToken("effect"), 3, fnCommit);

    const auto context = MakeMarginContext(GfVec2i(100, 100));
    const hvt::TileLayout layout = hvt::ComputeTileLayout(
        *f.taskManager, GfVec2i(64, 64), hvt::TileIterator::kMaxTileSize, context);

    // The margin comes from the committed parameters (10), not the stored ones (3), and the
    // commit function ran exactly once, during the planning.
    EXPECT_EQ(layout.margin, 10);
    EXPECT_EQ(layout.tileSize, GfVec2i(64, 64));
    EXPECT_EQ(commitRunCount, 1);
}

HVT_TEST(TestTileLayout, SeesTheDepthGuideSetFromTheCommitFunction)
{
    TaskManagerFixture f;
    Hgi* hgi = f.testContext->_backend->hgi();

    // A small depth guide; the tile layout does not depend on its content or size.
    HgiTextureDesc guideDesc;
    guideDesc.debugName  = "Test Depth Guide";
    guideDesc.dimensions = GfVec3i(4, 4, 1);
    guideDesc.format     = HgiFormatFloat32;
    guideDesc.usage      = HgiTextureUsageBitsShaderRead | HgiTextureUsageBitsColorTarget;
    HgiTextureHandle const guideTexture = hgi->CreateTexture(guideDesc);
    ASSERT_TRUE(guideTexture);
    // The guide owns the texture, and destroys it with the last parameters holding it.
    auto const guide =
        std::make_shared<hvt::DepthGuide>(hgi, guideTexture, GfVec2i(1000, 1000), /*scale=*/4);

    // An SSAO effect whose reach, at the near plane of a 90 degree frustum, exceeds the margin
    // cap: 2.001 units * 500 pixels per unit = 1001 pixels, plus 8 pixels of blur.
    hvt::SSAOTaskParams params;
    params.ao.isEnabled        = true;
    params.ao.sampleRadius     = 2.001f;
    params.ao.isDenoiseEnabled = true;

    // The guide is only set from the commit function, not stored in the task parameters.
    hvt::SSAOTaskParams committedParams = params;
    committedParams.depthGuide          = guide;
    auto fnCommit = [&committedParams](hvt::TaskManager::GetTaskValueFn const&,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    { fnSetValue(HdTokens->params, VtValue(committedParams)); };
    const SdfPath ssaoTask =
        f.taskManager->AddTask<hvt::SSAOTask>(hvt::SSAOTask::GetToken(), params, fnCommit);

    GfFrustum frustum;
    frustum.SetPerspective(90.0, 1.0, 1.0, 100.0);
    hvt::ScreenSpaceKernelEffect::MarginContext context;
    context.imageResolution  = GfVec2i(1000, 1000);
    context.projectionMatrix = frustum.ComputeProjectionMatrix();
    context.viewMatrix       = frustum.ComputeViewMatrix();

    hvt::TileIterator iterator(512);

    // Without the guide — an empty commit function, and none in the stored parameters — the
    // margin covers the SSAO reach, capped at (512 / 4) & ~1 = 128 pixels, and the tile size
    // grows to 4 * 128 = 512.
    f.taskManager->SetTaskCommitFn(ssaoTask, nullptr);
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(256, 256), 512, context));
    EXPECT_EQ(iterator.GetTileMargin(), 128);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(512, 512));

    // With the guide set only from the commit function, the margin only covers the blur reach:
    // ComputeTileLayout runs the commit functions first, so the guide is seen. This is the
    // regression test for the commit functions not running at planning time.
    f.taskManager->SetTaskCommitFn(ssaoTask, fnCommit);
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(256, 256), 512, context));
    EXPECT_EQ(iterator.GetTileMargin(), 8);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(256, 256));

    // With the guide stored in the task parameters and no commit function, the layout is the
    // same: the guide is seen because it is stored, not because a commit function ran.
    f.taskManager->SetTaskCommitFn(ssaoTask, nullptr);
    params.depthGuide = guide;
    ASSERT_TRUE(f.taskManager->SetTaskValue(ssaoTask, HdTokens->params, VtValue(params)));
    ASSERT_TRUE(
        InitializeFromLayout(iterator, *f.taskManager, GfVec2i(256, 256), 512, context));
    EXPECT_EQ(iterator.GetTileMargin(), 8);
    EXPECT_EQ(iterator.GetTileSize(), GfVec2i(256, 256));

    f.taskManager = nullptr;
}
