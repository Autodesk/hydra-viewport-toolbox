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

// Renders the test scene with tasks built from a render pipeline schema, and compares the images
// with the baselines of the How-tos that create the same tasks by code. The schema describes the
// lighting, the sky dome, the draws and the bounding box (the builder adds the resolve task); the
// other tasks are created by code after the schema ones, until the schema describes them.

#ifdef __APPLE__
    #include "TargetConditionals.h"
#endif

#include <RenderingFramework/TestContextCreator.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/renderPipelineTasks.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/schemas/renderPipelineSchemas.h>

#include <pxr/pxr.h>

#include <pxr/base/tf/errorMark.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hdSt/tokens.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <RenderingFramework/TestFlags.h>

#include <string>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// Stands for a bounding box step in the material tags of _Pipeline.
const TfToken _kBoundingBoxStep { "<boundingBox>" };

// A pipeline with the given lighting and sky dome, drawing the given material tags the default way.
HdContainerDataSourceHandle _Pipeline(
    bool lighting, bool skydome, TfTokenVector const& materialTags)
{
    std::vector<HdDataSourceBaseHandle> steps;
    for (TfToken const& materialTag : materialTags)
    {
        if (materialTag == _kBoundingBoxStep)
        {
            steps.push_back(HdRenderPipelineStepSchema::Builder()
                    .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
                        HdRenderPipelineStepSchemaTokens->boundingBox))
                    .SetBoundingBox(HdRenderPipelineBoundingBoxSchema::Builder().Build())
                    .Build());
            continue;
        }
        steps.push_back(HdRenderPipelineStepSchema::Builder()
                .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
                    HdRenderPipelineStepSchemaTokens->draw))
                .SetDraw(HdRenderPipelineDrawSchema::Builder()
                        .SetMaterialTag(HdRetainedTypedSampledDataSource<TfToken>::New(materialTag))
                        .Build())
                .Build());
    }

    return HdRenderPipelineSchema::Builder()
        .SetLighting(HdRetainedTypedSampledDataSource<bool>::New(lighting))
        .SetSkydome(HdRetainedTypedSampledDataSource<bool>::New(skydome))
        .SetSteps(HdRetainedSmallVectorDataSource::New(steps.size(), steps.data()))
        .Build();
}

// The material tags CreateDefaultTasks draws on Storm, with its bounding box, in order.
TfTokenVector _DefaultMaterialTags()
{
    return {
        HdStMaterialTagTokens->defaultMaterialTag,
        HdStMaterialTagTokens->masked,
        HdStMaterialTagTokens->additive,
#if defined(DRAW_ORDER)
        HdStMaterialTagTokens->draworder,
#endif
        HdStMaterialTagTokens->translucent,
        _kBoundingBoxStep,
        HdStMaterialTagTokens->volume,
    };
}

// A Storm frame pass drawing the test scene, without tasks.
hvt::FramePassPtr _CreateFramePass(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    hvt::RenderIndexProxyPtr& renderIndex)
{
    hvt::RendererDescriptor renderDesc;
    renderDesc.hgiDriver    = &context._backend->hgiDriver();
    renderDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(renderIndex, renderDesc);

    HdSceneIndexBaseRefPtr sceneIndex = hvt::ViewportEngine::CreateUSDSceneIndex(stage.stage());
    renderIndex->RenderIndex()->InsertSceneIndex(sceneIndex, SdfPath::AbsoluteRootPath());

    hvt::FramePassDescriptor frameDesc;
    frameDesc.renderIndex = renderIndex->RenderIndex();
    frameDesc.uid         = SdfPath("/sceneFramePass");

    auto framePass = std::make_unique<hvt::FramePass>(frameDesc.uid.GetText());
    framePass->Initialize(frameDesc);
    return framePass;
}

void _CreatePipelineTasks(hvt::FramePass& framePass, HdContainerDataSourceHandle const& pipeline,
    hvt::TaskCreationOptions const& options = {})
{
    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]() { return &framePass.params(); };
    hvt::CreateRenderPipelineTasks(framePass.GetTaskManager(), framePass.GetRenderBufferAccessor(),
        framePass.GetLightingAccessor(), getLayerSettings, HdRenderPipelineSchema(pipeline),
        options);
}

// The tasks of CreateDefaultTasks that the schema doesn't describe yet, after the schema ones.
void _CreateDefaultPostProcessTasks(hvt::FramePass& framePass)
{
    hvt::TaskManagerPtr& taskManager               = framePass.GetTaskManager();
    const auto renderSettings                      = framePass.GetRenderBufferAccessor();
    const auto selectionSettings                   = framePass.GetSelectionSettingsAccessor();
    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]() { return &framePass.params(); };

    hvt::CreateAovInputTask(taskManager, renderSettings);
    hvt::CreateSelectionTask(taskManager, selectionSettings);
    hvt::CreateColorizeSelectionTask(taskManager, selectionSettings);
    hvt::CreateColorCorrectionTask(taskManager, renderSettings, getLayerSettings);
    hvt::CreateVisualizeAovTask(taskManager, renderSettings);
    hvt::CreatePresentTask(taskManager, renderSettings, getLayerSettings);
    hvt::CreatePickTask(taskManager, getLayerSettings);
}

// Renders 10 times (i.e., arbitrary number to guarantee best result), as the How-tos do.
void _Render(TestHelpers::TestContext& context, TestHelpers::TestStage& stage,
    hvt::FramePass& framePass, GlfSimpleLightVector const& lights,
    TfToken const& colorspace = HdxColorCorrectionTokens->sRGB)
{
    int frameCount = 10;

    auto render = [&]()
    {
        auto& params = framePass.params();

        params.renderBufferSize = GfVec2i(context.width(), context.height());
        params.viewInfo.framing =
            hvt::ViewParams::GetDefaultFraming(context.width(), context.height());

        params.viewInfo.viewMatrix       = stage.viewMatrix();
        params.viewInfo.projectionMatrix = stage.projectionMatrix();
        params.viewInfo.lights           = lights;
        params.viewInfo.material         = stage.defaultMaterial();
        params.viewInfo.ambient          = stage.defaultAmbient();

        params.colorspace      = colorspace;
        params.backgroundColor = TestHelpers::ColorDarkGrey;
        params.selectionColor  = TestHelpers::ColorYellow;

        params.enablePresentation = context.presentationEnabled();

        framePass.Render();

        return --frameCount > 0;
    };

    context.run(render, &framePass);
}

} // anonymous namespace

// The tasks of CreateMinimalTasks. The schema's lighting also creates the shadow task, which
// CreateMinimalTasks doesn't.
HVT_TEST(TestRenderPipelineRendering, renderMinimalTasks)
{
    auto context = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass = _CreateFramePass(*context, stage, renderIndex);

    _CreatePipelineTasks(*framePass,
        _Pipeline(true, false,
            { HdStMaterialTagTokens->defaultMaterialTag, HdStMaterialTagTokens->additive }));

    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]()
    { return &framePass->params(); };
    hvt::CreateAovInputTask(framePass->GetTaskManager(), framePass->GetRenderBufferAccessor());
    hvt::CreatePresentTask(
        framePass->GetTaskManager(), framePass->GetRenderBufferAccessor(), getLayerSettings);

    _Render(*context, stage, *framePass, stage.defaultLights());

    ASSERT_TRUE(context->validateImages(computedImageName, "howTo/createMinimalListOfTasks"));
}

// The tasks of CreateDefaultTasks.
HVT_TEST(TestRenderPipelineRendering, renderDefaultTasks)
{
    auto context = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass = _CreateFramePass(*context, stage, renderIndex);

    _CreatePipelineTasks(*framePass, _Pipeline(true, false, _DefaultMaterialTags()));
    _CreateDefaultPostProcessTasks(*framePass);

    _Render(*context, stage, *framePass, stage.defaultLights());

    ASSERT_TRUE(context->validateImages(computedImageName, "howTo/createOneFramePass"));
}

// The tasks of CreateDefaultTasks with the sky dome task before the draws, as howTo11 creates them.
#if defined(__ANDROID__) || (TARGET_OS_IPHONE == 1)
HVT_TEST(TestRenderPipelineRendering, DISABLED_renderSkydome)
#else
HVT_TEST(TestRenderPipelineRendering, renderSkydome)
#endif
{
    auto context = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(context->_sceneFilepath));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass = _CreateFramePass(*context, stage, renderIndex);

    _CreatePipelineTasks(*framePass, _Pipeline(true, true, _DefaultMaterialTags()));
    _CreateDefaultPostProcessTasks(*framePass);

    // The sky dome shows the scene's dome light.
    GlfSimpleLightVector lights = stage.defaultLights();
    GlfSimpleLight domeLight;
    domeLight.SetID(SdfPath("DomeLight"));
    domeLight.SetIsDomeLight(true);
    lights.push_back(domeLight);

    _Render(*context, stage, *framePass, lights);

    std::string baseline = "howTo/useSkyDomeTask";
#if PXR_VERSION >= 2511 && !defined(ENABLE_ADSK_OPENUSD_PENDING)
    baseline = "origin_dev/02511/" + baseline;
#endif
    ASSERT_TRUE(context->validateImages(computedImageName, baseline));
}

// The tasks of CreateDefaultTasks with WBOIT, drawing a translucent cube. The WBOIT resolve task
// runs right after the translucent draw, before the AOV input task.
HVT_TEST(TestRenderPipelineRendering, renderWbOitTranslucent)
{
    auto context = TestHelpers::CreateTestContext();

    TestHelpers::TestStage stage(context->_backend);
    ASSERT_TRUE(stage.open(TestHelpers::ResolveAssetPath("usd/translucent_cube.usda").string()));

    hvt::RenderIndexProxyPtr renderIndex;
    hvt::FramePassPtr framePass = _CreateFramePass(*context, stage, renderIndex);

    hvt::TaskCreationOptions options;
    options.useWbOit = true;
    _CreatePipelineTasks(*framePass, _Pipeline(true, false, _DefaultMaterialTags()), options);
    _CreateDefaultPostProcessTasks(*framePass);

    TfErrorMark errorMark;
    _Render(*context, stage, *framePass, stage.defaultLights(), HdxColorCorrectionTokens->disabled);
    EXPECT_TRUE(errorMark.IsClean());

    ASSERT_TRUE(context->validateImages(computedImageName, "wboit_recreatedAovs"));
}
