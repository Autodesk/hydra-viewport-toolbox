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

// Compares the draw tasks created from a render pipeline schema with the ones Revit creates by
// code (RhTaskCreationHelper::createRevitTasks), which is the baseline. Only the draw tasks are
// compared (case 1 of docs/renderPipelineSchema-workplan.md): the lighting, shadow, background,
// DirectContext and post-process tasks are not described by the schema yet. The sky dome task is
// created first in both task lists, as in Revit, because the first render task clears the AOVs.

#include <RenderingFramework/TestContextCreator.h>

#include <hvt/engine/framePass.h>
#include <hvt/engine/renderPipelineTasks.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/taskUtils.h>
#include <hvt/engine/viewportEngine.h>
#include <hvt/schemas/renderPipelineSchemas.h>

#include <pxr/pxr.h>

#include <pxr/base/arch/demangle.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/retainedDataSource.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdSt/tokens.h>
#include <pxr/imaging/hdx/renderTask.h>
#include <pxr/usd/sdf/path.h>

#include <gtest/gtest.h>

#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <typeinfo>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// Revit's custom material tags (RhMaterials).
struct RevitTags
{
    const TfToken detailBackground { "detailBackground" };
    const TfToken underlay { "underlay" };
    const TfToken lines { "lines" };
    const TfToken retouched { "retouched" };
    const TfToken foreground { "foreground" };
    const TfToken silhouette { "silhouette" };
    const TfToken modelAnnotationSurface { "modelAnnotationSurface" };
    const TfToken modelAnnotation { "modelAnnotation" };
    const TfToken noDepthSurface { "noDepthSurface" };
    const TfToken noDepth { "noDepth" };
    const TfToken detailForeground { "detailForeground" };
};

// -------------------------------------------------------------------------------------------------
// Baseline: a port of the draw tasks of RhTaskCreationHelper::createRevitTasks.

enum class DepthMode
{
    TestAndWrite,
    TestNoWrite,
    NoTest,
};

enum class BlendMode
{
    Opaque,
    Alpha,
};

void _FillCustomTaskParameters(HdxRenderTaskParams& params, DepthMode depthMode)
{
    params.depthFunc       = (depthMode != DepthMode::NoTest) ? HdCmpFuncLEqual : HdCmpFuncAlways;
    params.depthMaskEnable = (depthMode == DepthMode::TestAndWrite);
    params.enableLighting  = true;
}

void _SetAlphaBlendState(HdxRenderTaskParams& params)
{
    params.blendEnable           = true;
    params.blendColorOp          = HdBlendOpAdd;
    params.blendColorSrcFactor   = HdBlendFactorSrcAlpha;
    params.blendColorDstFactor   = HdBlendFactorOneMinusSrcAlpha;
    params.blendAlphaOp          = HdBlendOpAdd;
    params.blendAlphaSrcFactor   = HdBlendFactorOne;
    params.blendAlphaDstFactor   = HdBlendFactorZero;
    params.depthMaskEnable       = false;
    params.enableAlphaToCoverage = false;
}

// createCustomRenderTask, and createModelAnnotationRenderTask when depthReadback is true (Revit
// uses its RhModelAnnotationRenderTask subclass there).
SdfPath _CreateCustomRenderTask(hvt::TaskManagerPtr& taskManager,
    hvt::RenderBufferSettingsProviderWeakPtr const& renderSettings,
    hvt::FnGetLayerSettings const& getLayerSettings, DepthMode depthMode,
    TfToken const& materialTag, BlendMode blendMode, bool depthReadback = false)
{
    auto fnCommit = [=](hvt::TaskManager::GetTaskValueFn const&,
                        hvt::TaskManager::SetTaskValueFn const& fnSetValue)
    {
        if (const auto settings = renderSettings.lock())
        {
            HdxRenderTaskParams params = getLayerSettings()->renderParams;
            hvt::SetBlendStateForMaterialTag(materialTag, params);
            params.viewport = hvt::kDefaultViewport;
            params.camera   = getLayerSettings()->renderParams.camera;

            const hvt::AovParams& aovData = settings->GetAovParamCache();
            params.aovBindings            = aovData.aovBindingsNoClear;
            if (depthReadback)
            {
                params.aovInputBindings = aovData.aovInputBindings;
            }

            _FillCustomTaskParameters(params, depthMode);
            if (blendMode == BlendMode::Alpha)
            {
                _SetAlphaBlendState(params);
            }

            fnSetValue(HdTokens->params, VtValue(params));
            fnSetValue(HdTokens->renderTags, VtValue(getLayerSettings()->renderTags));

            HdRprimCollection collection(HdTokens->geometry,
                HdReprSelector(HdReprTokens->smoothHull), /*forcedRepr*/ false, materialTag);
            collection.SetRootPath(SdfPath::AbsoluteRootPath());
            fnSetValue(HdTokens->collection, VtValue(collection));
        }
    };

    return taskManager->AddRenderTask<HdxRenderTask>(hvt::GetRenderTaskPathLeaf(materialTag),
        getLayerSettings()->renderParams, fnCommit);
}

void _CreateBaselineTasks(hvt::FramePass& framePass)
{
    const RevitTags tags;
    hvt::TaskManagerPtr& taskManager = framePass.GetTaskManager();
    const auto renderSettings        = framePass.GetRenderBufferAccessor();
    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]() { return &framePass.params(); };

    hvt::CreateLightingTask(taskManager, framePass.GetLightingAccessor(), getLayerSettings);
    hvt::CreateShadowTask(taskManager, getLayerSettings);
    hvt::CreateSkyDomeTask(taskManager, renderSettings, getLayerSettings);

    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.detailBackground, BlendMode::Opaque);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.underlay, BlendMode::Opaque);
    hvt::CreateRenderTask(taskManager, renderSettings, getLayerSettings,
        HdStMaterialTagTokens->defaultMaterialTag);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.lines, BlendMode::Opaque);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.retouched, BlendMode::Opaque);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestNoWrite, tags.foreground, BlendMode::Opaque);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.silhouette, BlendMode::Opaque);
    taskManager->EnableTask(hvt::GetRenderTaskPathLeaf(tags.silhouette), false);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings, DepthMode::TestNoWrite,
        tags.modelAnnotationSurface, BlendMode::Alpha);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings, DepthMode::NoTest,
        tags.modelAnnotation, BlendMode::Alpha, /*depthReadback*/ true);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings, DepthMode::NoTest,
        tags.noDepthSurface, BlendMode::Opaque);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings, DepthMode::NoTest,
        tags.noDepth, BlendMode::Opaque);
    hvt::CreateRenderTask(
        taskManager, renderSettings, getLayerSettings, HdStMaterialTagTokens->additive);
#if defined(DRAW_ORDER)
    hvt::CreateRenderTask(
        taskManager, renderSettings, getLayerSettings, HdStMaterialTagTokens->draworder);
#endif
    hvt::CreateRenderTask(taskManager, renderSettings, getLayerSettings,
        HdStMaterialTagTokens->translucent, hvt::TaskCreationOptions { true });
    hvt::CreateRenderTask(
        taskManager, renderSettings, getLayerSettings, HdStMaterialTagTokens->volume);
    _CreateCustomRenderTask(taskManager, renderSettings, getLayerSettings,
        DepthMode::TestAndWrite, tags.detailForeground, BlendMode::Opaque);
}

// -------------------------------------------------------------------------------------------------
// The same pipeline, described by the schema.

// A draw step drawing a material tag the way HVT does by default.
HdContainerDataSourceHandle _DefaultDrawStep(TfToken const& materialTag)
{
    return HdRenderPipelineStepSchema::Builder()
        .SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
            HdRenderPipelineStepSchemaTokens->draw))
        .SetDraw(HdRenderPipelineDrawSchema::Builder()
                .SetMaterialTag(HdRetainedTypedSampledDataSource<TfToken>::New(materialTag))
                .Build())
        .Build();
}

// A draw step drawing a Revit material tag: all the prims under "/", smooth, lit, with an explicit
// depth and blend state.
HdContainerDataSourceHandle _RevitDrawStep(TfToken const& materialTag, bool depthTest,
    bool depthWrite, bool alphaOver = false, bool depthReadback = false, bool enabled = true)
{
    HdRenderPipelineDrawSchema::Builder draw;
    draw.SetMaterialTag(HdRetainedTypedSampledDataSource<TfToken>::New(materialTag))
        .SetRootPaths(HdRetainedTypedSampledDataSource<VtArray<SdfPath>>::New(
            VtArray<SdfPath> { SdfPath::AbsoluteRootPath() }))
        .SetRepr(HdRetainedTypedSampledDataSource<TfToken>::New(HdReprTokens->smoothHull))
        .SetDepthTest(HdRetainedTypedSampledDataSource<bool>::New(depthTest))
        .SetDepthWrite(HdRetainedTypedSampledDataSource<bool>::New(depthWrite))
        .SetEnableLighting(HdRetainedTypedSampledDataSource<bool>::New(true));
    if (alphaOver)
    {
        draw.SetBlend(HdRenderPipelineDrawSchema::BuildBlendDataSource(
            HdRenderPipelineDrawSchemaTokens->alphaOver));
    }
    if (depthReadback)
    {
        draw.SetDepthReadback(HdRetainedTypedSampledDataSource<bool>::New(true));
    }

    HdRenderPipelineStepSchema::Builder step;
    step.SetType(HdRetainedTypedSampledDataSource<TfToken>::New(
                     HdRenderPipelineStepSchemaTokens->draw))
        .SetDraw(draw.Build());
    if (!enabled)
    {
        step.SetEnabled(HdRetainedTypedSampledDataSource<bool>::New(false));
    }
    return step.Build();
}

HdContainerDataSourceHandle _RevitPipeline()
{
    const RevitTags tags;

    // clang-format off
    const std::vector<HdDataSourceBaseHandle> steps {
        //             material tag                 depth test, write, alpha, readback, enabled
        _RevitDrawStep(tags.detailBackground,       true,  true),
        _RevitDrawStep(tags.underlay,               true,  true),
        _DefaultDrawStep(HdStMaterialTagTokens->defaultMaterialTag),
        _RevitDrawStep(tags.lines,                  true,  true),
        _RevitDrawStep(tags.retouched,              true,  true),
        _RevitDrawStep(tags.foreground,             true,  false),
        _RevitDrawStep(tags.silhouette,             true,  true,  false, false, false),
        _RevitDrawStep(tags.modelAnnotationSurface, true,  false, true),
        _RevitDrawStep(tags.modelAnnotation,        false, false, true,  true),
        _RevitDrawStep(tags.noDepthSurface,         false, false),
        _RevitDrawStep(tags.noDepth,                false, false),
        _DefaultDrawStep(HdStMaterialTagTokens->additive),
#if defined(DRAW_ORDER)
        _DefaultDrawStep(HdStMaterialTagTokens->draworder),
#endif
        _DefaultDrawStep(HdStMaterialTagTokens->translucent),
        _DefaultDrawStep(HdStMaterialTagTokens->volume),
        _RevitDrawStep(tags.detailForeground,       true,  true),
    };
    // clang-format on

    return HdRenderPipelineSchema::Builder()
        .SetRole(HdRenderPipelineSchema::BuildRoleDataSource(HdRenderPipelineSchemaTokens->main))
        .SetLighting(HdRetainedTypedSampledDataSource<bool>::New(true))
        .SetSkydome(HdRetainedTypedSampledDataSource<bool>::New(true))
        .SetSteps(HdRetainedSmallVectorDataSource::New(steps.size(), steps.data()))
        .Build();
}

void _CreateSchemaTasks(hvt::FramePass& framePass, HdContainerDataSourceHandle const& pipeline)
{
    hvt::TaskManagerPtr& taskManager = framePass.GetTaskManager();
    const auto renderSettings        = framePass.GetRenderBufferAccessor();
    const hvt::FnGetLayerSettings getLayerSettings = [&framePass]() { return &framePass.params(); };

    hvt::CreateRenderPipelineTasks(taskManager, renderSettings, framePass.GetLightingAccessor(),
        getLayerSettings, HdRenderPipelineSchema(pipeline), hvt::TaskCreationOptions { true });
}

// -------------------------------------------------------------------------------------------------
// Comparison and printing.

// What a task is after CommitTaskValues(), in a form that can be compared and printed.
struct TaskState
{
    std::string name;
    std::string type;
    bool enabled { false };
    bool hasParams { false };
    HdxRenderTaskParams params;
    VtValue otherParams; // The params of the tasks that aren't render tasks, e.g. lighting.
    HdRprimCollection collection;
    TfTokenVector renderTags;
};

std::vector<TaskState> _GetTaskStates(hvt::TaskManager& taskManager)
{
    SdfPathVector allPaths, enabledPaths;
    taskManager.GetTaskPaths(hvt::TaskFlagsBits::kExecutableBit, false, allPaths);
    taskManager.GetTaskPaths(hvt::TaskFlagsBits::kExecutableBit, true, enabledPaths);
    taskManager.CommitTaskValues(hvt::TaskFlagsBits::kExecutableBit);

    std::vector<TaskState> states;
    for (SdfPath const& path : allPaths)
    {
        TaskState state;
        state.name    = path.GetName();
        state.enabled = std::find(enabledPaths.begin(), enabledPaths.end(), path) !=
            enabledPaths.end();

        const HdTaskSharedPtr task = taskManager.GetTask(path);
        if (HdTask const* pTask = task.get())
        {
            state.type = ArchGetDemangled(typeid(*pTask));
        }
        else
        {
            state.type = "<none>";
        }

        const VtValue params = taskManager.GetTaskValue(path, HdTokens->params);
        if (params.IsHolding<HdxRenderTaskParams>())
        {
            state.hasParams = true;
            state.params    = params.UncheckedGet<HdxRenderTaskParams>();
        }
        else
        {
            state.otherParams = params;
        }
        const VtValue collection = taskManager.GetTaskValue(path, HdTokens->collection);
        if (collection.IsHolding<HdRprimCollection>())
        {
            state.collection = collection.UncheckedGet<HdRprimCollection>();
        }
        const VtValue renderTags = taskManager.GetTaskValue(path, HdTokens->renderTags);
        if (renderTags.IsHolding<TfTokenVector>())
        {
            state.renderTags = renderTags.UncheckedGet<TfTokenVector>();
        }
        states.push_back(state);
    }
    return states;
}

const char* _DepthFunc(HdCompareFunction func)
{
    switch (func)
    {
    case HdCmpFuncLEqual:
        return "lequal";
    case HdCmpFuncLess:
        return "less";
    case HdCmpFuncAlways:
        return "always";
    default:
        return "other";
    }
}

std::string _Blend(HdxRenderTaskParams const& params)
{
    if (!params.blendEnable)
    {
        return "off";
    }
    if (params.blendColorSrcFactor == HdBlendFactorSrcAlpha &&
        params.blendColorDstFactor == HdBlendFactorOneMinusSrcAlpha)
    {
        return "alphaOver";
    }
    if (params.blendColorSrcFactor == HdBlendFactorOne &&
        params.blendColorDstFactor == HdBlendFactorOne)
    {
        return "additive";
    }
    return "other";
}

std::string _Paths(SdfPathVector const& paths)
{
    std::string text;
    for (SdfPath const& path : paths)
    {
        text += (text.empty() ? "" : ",") + path.GetString();
    }
    return text;
}

void _Print(std::string const& title, std::vector<TaskState> const& states)
{
    std::ostringstream out;
    out << "\n" << title << "\n";
    out << std::left << std::setw(3) << "#" << std::setw(34) << "task" << std::setw(24) << "type"
        << std::setw(4) << "on" << std::setw(24) << "material tag" << std::setw(26) << "roots"
        << std::setw(11) << "repr" << std::setw(8) << "depth" << std::setw(6) << "write"
        << std::setw(10) << "blend" << std::setw(4) << "lit" << "inputs\n";

    for (size_t i = 0; i < states.size(); ++i)
    {
        TaskState const& s = states[i];
        std::string type   = s.type;
        if (const size_t pos = type.rfind("::"); pos != std::string::npos)
        {
            type = type.substr(pos + 2);
        }
        out << std::left << std::setw(3) << i << std::setw(34) << s.name << std::setw(24) << type
            << std::setw(4) << (s.enabled ? "y" : "-") << std::setw(24)
            << s.collection.GetMaterialTag().GetString() << std::setw(26)
            << _Paths(s.collection.GetRootPaths()) << std::setw(11)
            << s.collection.GetReprSelector()[0].GetString();
        if (s.hasParams)
        {
            out << std::setw(8) << _DepthFunc(s.params.depthFunc) << std::setw(6)
                << (s.params.depthMaskEnable ? "y" : "-") << std::setw(10) << _Blend(s.params)
                << std::setw(4) << (s.params.enableLighting ? "y" : "-")
                << s.params.aovInputBindings.size();
        }
        out << "\n";
    }
    std::cout << out.str() << std::flush;
}

void _ExpectSame(std::vector<TaskState> const& baseline, std::vector<TaskState> const& schema)
{
    ASSERT_EQ(baseline.size(), schema.size());
    for (size_t i = 0; i < baseline.size(); ++i)
    {
        SCOPED_TRACE("task #" + std::to_string(i) + " " + baseline[i].name);
        EXPECT_EQ(baseline[i].name, schema[i].name);
        EXPECT_EQ(baseline[i].type, schema[i].type);
        EXPECT_EQ(baseline[i].enabled, schema[i].enabled);
        EXPECT_EQ(baseline[i].hasParams, schema[i].hasParams);
        EXPECT_TRUE(baseline[i].params == schema[i].params);
        EXPECT_EQ(baseline[i].otherParams.GetTypeName(), schema[i].otherParams.GetTypeName());
        EXPECT_TRUE(baseline[i].otherParams == schema[i].otherParams);
        EXPECT_TRUE(baseline[i].collection == schema[i].collection)
            << baseline[i].collection << "\nvs\n"
            << schema[i].collection;
        EXPECT_EQ(baseline[i].renderTags, schema[i].renderTags);
    }
}

// The frame pass values Revit sets at each frame (RhViewportPipeline, buildRenderCollection).
void _SetRevitLayerParams(hvt::FramePass& framePass, TfToken const& repr)
{
    HdRprimCollection collection(HdTokens->geometry, HdReprSelector(repr));
    collection.SetRootPaths({ SdfPath("/mat"), SdfPath("/scene"), SdfPath("/link_0") });
    framePass.params().collection                  = collection;
    framePass.params().renderTags                  = { HdTokens->geometry };
    framePass.params().renderParams.enableLighting = true;
}

} // anonymous namespace

HVT_TEST(TestRenderPipelineTasks, revitDrawTasks)
{
    auto testContext = TestHelpers::CreateTestContext();

    hvt::RenderIndexProxyPtr renderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

    auto createFramePass = [&](SdfPath const& uid)
    {
        hvt::FramePassDescriptor desc { renderIndexProxy->RenderIndex(), uid, {}, {} };
        auto framePass = std::make_unique<hvt::FramePass>(uid.GetText());
        framePass->Initialize(desc);
        _SetRevitLayerParams(*framePass, HdReprTokens->hull);
        return framePass;
    };

    hvt::FramePassPtr baselinePass = createFramePass(SdfPath("/baseline"));
    hvt::FramePassPtr schemaPass   = createFramePass(SdfPath("/schema"));

    _CreateBaselineTasks(*baselinePass);
    _CreateSchemaTasks(*schemaPass, _RevitPipeline());

    // Initial values.
    {
        const auto baseline = _GetTaskStates(*baselinePass->GetTaskManager());
        const auto schema   = _GetTaskStates(*schemaPass->GetTaskManager());
        _Print("Baseline (createRevitTasks port), draw tasks:", baseline);
        _Print("From the renderPipeline schema:", schema);
        _ExpectSame(baseline, schema);
    }

    // Runtime changes: Revit switches the draw mode (repr) and the roots, and shows the
    // silhouettes during interaction.
    for (hvt::FramePass* framePass : { baselinePass.get(), schemaPass.get() })
    {
        _SetRevitLayerParams(*framePass, HdReprTokens->wire);
        framePass->params().collection.SetRootPaths({ SdfPath("/scene") });
        framePass->GetTaskManager()->EnableTask(
            hvt::GetRenderTaskPathLeaf(TfToken("silhouette")), true);
    }
    {
        const auto baseline = _GetTaskStates(*baselinePass->GetTaskManager());
        const auto schema   = _GetTaskStates(*schemaPass->GetTaskManager());
        _Print("From the renderPipeline schema, after the runtime changes:", schema);
        _ExpectSame(baseline, schema);
    }
}

// A sky dome without lighting still needs the lighting task, which provides the dome light cubemap,
// but not the shadow task.
HVT_TEST(TestRenderPipelineTasks, skydomeWithoutLighting)
{
    auto testContext = TestHelpers::CreateTestContext();

    hvt::RenderIndexProxyPtr renderIndexProxy;
    hvt::RendererDescriptor rendererDesc;
    rendererDesc.hgiDriver    = &testContext->_backend->hgiDriver();
    rendererDesc.rendererName = "HdStormRendererPlugin";
    hvt::ViewportEngine::CreateRenderer(renderIndexProxy, rendererDesc);

    const SdfPath uid("/schema");
    hvt::FramePassDescriptor desc { renderIndexProxy->RenderIndex(), uid, {}, {} };
    auto framePass = std::make_unique<hvt::FramePass>(uid.GetText());
    framePass->Initialize(desc);

    const std::vector<HdDataSourceBaseHandle> steps { _DefaultDrawStep(
        HdStMaterialTagTokens->defaultMaterialTag) };
    const HdContainerDataSourceHandle pipeline =
        HdRenderPipelineSchema::Builder()
            .SetSkydome(HdRetainedTypedSampledDataSource<bool>::New(true))
            .SetSteps(HdRetainedSmallVectorDataSource::New(steps.size(), steps.data()))
            .Build();
    _CreateSchemaTasks(*framePass, pipeline);

    std::vector<std::string> names;
    for (TaskState const& state : _GetTaskStates(*framePass->GetTaskManager()))
    {
        names.push_back(state.name);
    }
    EXPECT_EQ(names,
        (std::vector<std::string> {
            "simpleLightTask", "skydomeTask", "renderTask_defaultMaterialTag" }));
}
