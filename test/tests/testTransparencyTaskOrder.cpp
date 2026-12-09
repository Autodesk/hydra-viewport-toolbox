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

// Renders an opaque and a translucent rectangle, with a VDB volume or a bounding box in between,
// with the default tasks or the tasks of a render pipeline schema, to validate the order of the
// volume, transparency resolve, AOV input and bounding box tasks.

#ifdef __APPLE__
    #include "TargetConditionals.h"
#endif

#include <RenderingFramework/TestContextCreator.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/renderPipelineTasks.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/taskManager.h>
#include <hvt/engine/taskUtils.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/schemas/renderPipelineSchemas.h>
#include <hvt/tasks/boundingBoxTask.h>
#include <hvt/tasks/oitVolumeRenderTask.h>

#include <pxr/pxr.h>

#include <pxr/base/gf/bbox3d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/tf/error.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hdSt/tokens.h>
#include <pxr/imaging/hdx/boundingBoxTask.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include <RenderingFramework/TestFlags.h>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// Storm reads VDB fields through the hioOpenVDB plugin, only built with OpenVDB support.
bool _HasOpenVDB()
{
    return PlugRegistry::GetInstance().GetPluginWithName("hioOpenVDB") != nullptr;
}

// OpenUSD's HdStStagingBuffer::Flush() records its copies with no barrier before them, so on Vulkan
// two flushes in the same blit commands race, and the validation layer reports a WRITE_AFTER_WRITE
// hazard. It is a Storm bug, unrelated to the task order these tests validate.
bool _IsStagingBufferHazard(TfError const& error)
{
    std::string const& text = error.GetCommentary();
    return text.find("WRITE_AFTER_WRITE") != std::string::npos &&
        text.find("HdStStagingBuffer::Flush") != std::string::npos;
}

// Succeeds when no error but the staging buffer hazard was posted since the mark, else lists the
// errors.
::testing::AssertionResult _HasNoErrors(TfErrorMark const& mark)
{
    ::testing::AssertionResult result = ::testing::AssertionFailure();
    result << "Errors were posted:";
    bool hasErrors = false;
    for (TfError const& error : mark)
    {
        if (_IsStagingBufferHazard(error))
        {
            continue;
        }
        hasErrors = true;
        result << "\n  " << error.GetSourceFileName() << ":" << error.GetSourceLineNumber() << " ("
               << error.GetSourceFunction() << "): " << error.GetCommentary();
    }
    return hasErrors ? result : ::testing::AssertionSuccess();
}

// The yellow solid lines of the bounding box tests.
const GfVec4f kBBoxColor { 1.0f, 1.0f, 0.0f, 1.0f };
constexpr float kBBoxDashSize = 0.0f;

// The lit draws of the test scenes, with a bounding box step after the translucent draw.
HdContainerDataSourceHandle _BoundingBoxPipeline()
{
    auto drawStep = [](TfToken const& materialTag)
    {
        return HdRenderPipelineStepSchema::Builder()
            .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
                HdRenderPipelineStepSchemaTokens->draw))
            .SetDraw(HdRenderPipelineDrawSchema::Builder()
                    .SetMaterialTag(HdRetainedTypedSampledDataSource<TfToken>::New(materialTag))
                    .Build())
            .Build();
    };

    const std::vector<HdDataSourceBaseHandle> steps {
        drawStep(HdStMaterialTagTokens->defaultMaterialTag),
        drawStep(HdStMaterialTagTokens->translucent),
        HdRenderPipelineStepSchema::Builder()
            .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
                HdRenderPipelineStepSchemaTokens->boundingBox))
            .SetBoundingBox(HdRenderPipelineBoundingBoxSchema::Builder()
                    .SetColor(HdRetainedTypedSampledDataSource<GfVec4f>::New(kBBoxColor))
                    .SetDashSize(HdRetainedTypedSampledDataSource<float>::New(kBBoxDashSize))
                    .Build())
            .Build(),
        drawStep(HdStMaterialTagTokens->volume),
    };

    return HdRenderPipelineSchema::Builder()
        .SetLighting(HdRetainedTypedSampledDataSource<bool>::New(true))
        .SetSteps(HdRetainedSmallVectorDataSource::New(steps.size(), steps.data()))
        .Build();
}

// Creates the tasks of _BoundingBoxPipeline(), then the screen space tasks of the default tasks.
void _CreateSchemaTasks(hvt::FramePass& framePass, hvt::TaskCreationOptions const& options)
{
    hvt::TaskManagerPtr& taskManager               = framePass.GetTaskManager();
    const auto renderSettings                      = framePass.GetRenderBufferAccessor();
    const auto selectionSettings                   = framePass.GetSelectionSettingsAccessor();
    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]() { return &framePass.params(); };

    hvt::CreateRenderPipelineTasks(taskManager, renderSettings, framePass.GetLightingAccessor(),
        getLayerSettings, HdRenderPipelineSchema(_BoundingBoxPipeline()), options);

    hvt::CreateAovInputTask(taskManager, renderSettings);
    hvt::CreateSelectionTask(taskManager, selectionSettings);
    hvt::CreateColorizeSelectionTask(taskManager, selectionSettings);
    hvt::CreateColorCorrectionTask(taskManager, renderSettings, getLayerSettings);
    hvt::CreateVisualizeAovTask(taskManager, renderSettings);
    hvt::CreatePresentTask(taskManager, renderSettings, getLayerSettings);
}

// Creates a Storm render index for the stage, and a frame pass with the default tasks or the
// tasks of _BoundingBoxPipeline().
hvt::FramePassPtr _CreateFramePass(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    bool useWbOit, hvt::RenderIndexProxyPtr& renderIndex, bool useSchema = false)
{
    hvt::RendererDescriptor renderDesc;
    renderDesc.hgiDriver    = &context._backend->hgiDriver();
    renderDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(renderIndex, renderDesc);

    HdSceneIndexBaseRefPtr sceneIndex = hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
    renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, SdfPath::AbsoluteRootPath());

    hvt::FramePassDescriptor passDesc;
    passDesc.renderIndex                  = renderIndex->RenderIndex();
    passDesc.uid                          = SdfPath("/FramePass");
    passDesc.taskCreationOptions.useWbOit = useWbOit;

    if (!useSchema)
    {
        return hvt::ViewportEngine::CreateFramePass(passDesc);
    }

    auto framePass = std::make_unique<hvt::FramePass>(passDesc.uid.GetText());
    framePass->Initialize(passDesc);
    _CreateSchemaTasks(*framePass, passDesc.taskCreationOptions);
    return framePass;
}

// Renders the scene with the default tasks or the tasks of _BoundingBoxPipeline(), optionally
// drawing a bounding box between the rectangles.
void _Render(TestHelpers::TestContext& context, std::string const& sceneName, bool useWbOit,
    bool drawBBox, int frameCount = 10, bool useSchema = false)
{
    TestHelpers::TestStage stage(context._backend);
    ASSERT_TRUE(stage.open(TestHelpers::ResolveAssetPath(sceneName).string()));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass =
        _CreateFramePass(context, stage, useWbOit, renderIndex, useSchema);

    if (drawBBox)
    {
        hvt::TaskManagerPtr& taskManager = framePass->GetTaskManager();
        const SdfPath bboxTask           = taskManager->GetTaskPath(TfToken("boundingBoxTask"));
        ASSERT_FALSE(bboxTask.IsEmpty());

        // The extent of the volume in translucent_volume.usda.
        HdxBoundingBoxTaskParams params =
            taskManager->GetTaskValue(bboxTask, HdTokens->params).Get<HdxBoundingBoxTaskParams>();
        params.bboxes = { GfBBox3d(GfRange3d(GfVec3d(-4, -4, -3), GfVec3d(4, 4, 3))) };
        if (useSchema)
        {
            EXPECT_EQ(params.color, kBBoxColor);
            EXPECT_EQ(params.dashSize, kBBoxDashSize);
        }
        else
        {
            params.color    = kBBoxColor;
            params.dashSize = kBBoxDashSize;
        }
        taskManager->SetTaskValue(bboxTask, HdTokens->params, VtValue(params));
    }

    auto render = [&]()
    {
        auto& params = framePass->params();

        params.renderBufferSize = GfVec2i(context.width(), context.height());
        params.viewInfo.framing =
            hvt::ViewParams::GetDefaultFraming(context.width(), context.height());

        params.viewInfo.viewMatrix       = stage.viewMatrix();
        params.viewInfo.projectionMatrix = stage.projectionMatrix();
        params.viewInfo.lights           = stage.defaultLights();
        params.viewInfo.material         = stage.defaultMaterial();
        params.viewInfo.ambient          = stage.defaultAmbient();

        params.colorspace      = HdxColorCorrectionTokens->disabled;
        params.backgroundColor = TestHelpers::ColorDarkGrey;
        params.selectionColor  = TestHelpers::ColorYellow;

        params.enablePresentation = context.presentationEnabled();

        framePass->Render();

        context._backend->waitForGPUIdle();

        return --frameCount > 0;
    };

    TfErrorMark errorMark;
    context.run(render, framePass.get());
    EXPECT_TRUE(_HasNoErrors(errorMark));

    // The errors are listed by the check above, or are the ignored hazard.
    errorMark.Clear();
}

} // anonymous namespace

// With OIT, the volume shares the OIT buffers with the translucent draw: one resolve composites
// both, sorted.
HVT_TEST(TestTransparencyTaskOrder, oitVolume)
{
    if (!_HasOpenVDB())
    {
        GTEST_SKIP() << "OpenUSD is built without OpenVDB support.";
    }

    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_volume.usda", false, false);
    ASSERT_TRUE(context->validateImages(computedImageName, TestHelpers::gTestNames.fixtureName));
}

// With WBOIT, the volume is a plain render task drawn after the WBOIT resolve.
HVT_TEST(TestTransparencyTaskOrder, wbOitVolume)
{
    if (!_HasOpenVDB())
    {
        GTEST_SKIP() << "OpenUSD is built without OpenVDB support.";
    }

    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_volume.usda", true, false);
    ASSERT_TRUE(context->validateImages(computedImageName, TestHelpers::gTestNames.fixtureName));
}

// The bounding box and volume tasks run before the AOV input task: they use the AOVs of the render
// pass state, not the AOV textures of the task context.
HVT_TEST(TestTransparencyTaskOrder, oitTaskClasses)
{
    auto context = TestHelpers::CreateTestContext();
    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(TestHelpers::ResolveAssetPath("usd/translucent_quads.usda").string()));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass = _CreateFramePass(*context, stage, false, renderIndex);

    hvt::TaskManagerPtr& taskManager = framePass->GetTaskManager();
    const HdTaskSharedPtr bboxTask =
        taskManager->GetTask(taskManager->GetTaskPath(TfToken("boundingBoxTask")));
    const HdTaskSharedPtr volumeTask = taskManager->GetTask(
        taskManager->GetTaskPath(hvt::GetRenderTaskPathLeaf(HdStMaterialTagTokens->volume)));
    EXPECT_TRUE(std::dynamic_pointer_cast<hvt::BoundingBoxTask>(bboxTask));
    EXPECT_TRUE(std::dynamic_pointer_cast<hvt::OitVolumeRenderTask>(volumeTask));
}

// The bounding box of the volume draws before the volume resolve: the smoke covers its back edges,
// but not its front ones. Not with WBOIT, which draws the volume without transparency.
HVT_TEST(TestTransparencyTaskOrder, oitVolumeBoundingBox)
{
    if (!_HasOpenVDB())
    {
        GTEST_SKIP() << "OpenUSD is built without OpenVDB support.";
    }

    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_volume.usda", false, true);
    ASSERT_TRUE(context->validateImages(computedImageName, TestHelpers::gTestNames.fixtureName));
}

// The bounding box draws before the transparency resolve, as in OpenUSD: under the translucent
// rectangle, tested against the depth of the opaque geometry only.
HVT_TEST(TestTransparencyTaskOrder, oitBoundingBox)
{
    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_quads.usda", false, true);
    ASSERT_TRUE(context->validateImages(computedImageName, TestHelpers::gTestNames.fixtureName));
}

HVT_TEST(TestTransparencyTaskOrder, wbOitBoundingBox)
{
    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_quads.usda", true, true);
    ASSERT_TRUE(context->validateImages(computedImageName, TestHelpers::gTestNames.fixtureName));
}

// The first frame has no AOV textures in the task context, from an earlier AOV input task: the
// bounding box task draws into the AOVs of the render pass state.
HVT_TEST(TestTransparencyTaskOrder, oitBoundingBoxFirstFrame)
{
    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_quads.usda", false, true, 1);
    ASSERT_TRUE(context->validateImages(computedImageName, "oitBoundingBox"));
}

// The same pipeline from the schema: the bounding box step comes before the volume, and the
// builder adds the resolve task after the last step.
HVT_TEST(TestTransparencyTaskOrder, oitBoundingBoxSchema)
{
    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_quads.usda", false, true, 1, true);
    ASSERT_TRUE(context->validateImages(computedImageName, "oitBoundingBox"));
}

HVT_TEST(TestTransparencyTaskOrder, wbOitBoundingBoxSchema)
{
    auto context = TestHelpers::CreateTestContext();
    _Render(*context, "usd/translucent_quads.usda", true, true, 1, true);
    ASSERT_TRUE(context->validateImages(computedImageName, "wbOitBoundingBox"));
}
