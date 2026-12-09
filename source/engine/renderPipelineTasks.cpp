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

#include <hvt/engine/renderPipelineTasks.h>

#include <hvt/engine/taskUtils.h>
#include <hvt/tasks/wboitRenderTask.h>

#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/repr.h>
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdSt/tokens.h>
#include <pxr/imaging/hdx/boundingBoxTask.h>
#include <pxr/imaging/hdx/oitRenderTask.h>
#include <pxr/imaging/hdx/oitVolumeRenderTask.h>

#include <optional>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

namespace
{

// The draw step values, read once at task creation.
struct DrawStep
{
    TfToken materialTag;
    std::optional<SdfPathVector> rootPaths;
    std::optional<TfToken> repr;
    std::optional<bool> depthTest;
    std::optional<bool> depthWrite;
    std::optional<bool> enableLighting;
    bool depthReadback { false };
    bool alphaOver { false };
};

template <typename T, typename TDataSourceHandle>
std::optional<T> _GetValue(TDataSourceHandle const& ds)
{
    if (ds)
    {
        return ds->GetTypedValue(0.0f);
    }
    return std::nullopt;
}

DrawStep _ReadDrawStep(HdRenderPipelineDrawSchema const& draw)
{
    DrawStep step;
    step.materialTag = _GetValue<TfToken>(draw.GetMaterialTag()).value_or(TfToken());
    if (auto const rootPaths = _GetValue<VtArray<SdfPath>>(draw.GetRootPaths()))
    {
        step.rootPaths = SdfPathVector(rootPaths->begin(), rootPaths->end());
    }
    step.repr           = _GetValue<TfToken>(draw.GetRepr());
    step.depthTest      = _GetValue<bool>(draw.GetDepthTest());
    step.depthWrite     = _GetValue<bool>(draw.GetDepthWrite());
    step.enableLighting = _GetValue<bool>(draw.GetEnableLighting());
    step.depthReadback  = _GetValue<bool>(draw.GetDepthReadback()).value_or(false);
    step.alphaOver      = _GetValue<TfToken>(draw.GetBlend()).value_or(TfToken()) ==
        HdRenderPipelineDrawSchemaTokens->alphaOver;
    return step;
}

// Straight alpha "over": ResultColor = SrcColor * SrcAlpha + DestColor * (1 - SrcAlpha).
void _SetAlphaOverBlendState(HdxRenderTaskParams& params)
{
    params.blendEnable         = true;
    params.blendColorOp        = HdBlendOpAdd;
    params.blendColorSrcFactor = HdBlendFactorSrcAlpha;
    params.blendColorDstFactor = HdBlendFactorOneMinusSrcAlpha;
    params.blendAlphaOp        = HdBlendOpAdd;
    params.blendAlphaSrcFactor = HdBlendFactorOne;
    params.blendAlphaDstFactor = HdBlendFactorZero;

    // Blended prims must not hide each other, and alpha to coverage would blend them twice.
    params.depthMaskEnable       = false;
    params.enableAlphaToCoverage = false;
}

RenderTaskData _UpdateDrawStep(DrawStep const& step,
    RenderBufferSettingsProvider* renderBufferSettings, UpdateRenderTaskFnInput const& inputParams)
{
    RenderTaskData data = DefaultRenderTaskUpdateFn(renderBufferSettings, inputParams);

    HdxRenderTaskParams& params = data.params;
    if (step.depthTest)
    {
        params.depthFunc = *step.depthTest ? HdCmpFuncLEqual : HdCmpFuncAlways;
    }
    if (step.depthWrite)
    {
        params.depthMaskEnable = *step.depthWrite;
    }
    if (step.enableLighting)
    {
        params.enableLighting = *step.enableLighting;
    }
    if (step.alphaOver)
    {
        _SetAlphaOverBlendState(params);
    }
    if (step.depthReadback)
    {
        params.aovInputBindings = renderBufferSettings->GetAovParamCache().aovInputBindings;
        params.depthMaskEnable  = false;
    }

    if (step.rootPaths)
    {
        data.collection.SetRootPaths(*step.rootPaths);
    }
    if (step.repr)
    {
        data.collection.SetReprSelector(HdReprSelector(*step.repr));
    }

    return data;
}

SdfPath _CreateDrawTask(TaskManagerPtr& taskManager,
    RenderBufferSettingsProviderWeakPtr const& renderSettingsProvider,
    FnGetLayerSettings const& getLayerSettings, TfToken const& stepName, DrawStep const& step,
    TaskCreationOptions const& options)
{
    const TfToken taskName = GetRenderTaskPathLeaf(step.materialTag);
    if (!stepName.IsEmpty() && stepName != taskName)
    {
        TF_WARN("Draw step '%s': its task is named '%s'.", stepName.GetText(), taskName.GetText());
    }

    auto updateFn = [step](RenderBufferSettingsProvider* renderBufferSettings,
                        UpdateRenderTaskFnInput const& inputParams)
    { return _UpdateDrawStep(step, renderBufferSettings, inputParams); };

    return CreateRenderTask(
        taskManager, renderSettingsProvider, getLayerSettings, step.materialTag, options, updateFn);
}

// Creates the task of a bounding box step. The boxes are runtime values of the task; the step only
// sets the line style it describes.
SdfPath _CreateBoundingBoxTask(TaskManagerPtr& taskManager,
    RenderBufferSettingsProviderWeakPtr const& renderSettingsProvider, TfToken const& stepName,
    HdRenderPipelineBoundingBoxSchema const& boundingBox)
{
    const auto renderSettings = renderSettingsProvider.lock();
    if (!renderSettings || !renderSettings->IsAovSupported())
    {
        return {};
    }

    const SdfPath taskPath = CreateBoundingBoxTask(taskManager, renderSettingsProvider);
    if (taskPath.IsEmpty())
    {
        return {};
    }
    if (!stepName.IsEmpty() && stepName != taskPath.GetNameToken())
    {
        TF_WARN("Bounding box step '%s': its task is named '%s'.", stepName.GetText(),
            taskPath.GetName().c_str());
    }

    auto params =
        taskManager->GetTaskValue(taskPath, HdTokens->params).Get<HdxBoundingBoxTaskParams>();
    if (auto const color = _GetValue<GfVec4f>(boundingBox.GetColor()))
    {
        params.color = *color;
    }
    if (auto const dashSize = _GetValue<float>(boundingBox.GetDashSize()))
    {
        params.dashSize = *dashSize;
    }
    taskManager->SetTaskValue(taskPath, HdTokens->params, VtValue(params));

    return taskPath;
}

// Returns the index of the last draw step of translucent or volume prims, or the number of steps.
size_t _GetLastTransparencyStep(HdRenderPipelineStepVectorSchema const& steps)
{
    size_t last = steps.GetNumElements();
    for (size_t i = 0; i < steps.GetNumElements(); ++i)
    {
        HdRenderPipelineStepSchema const step = steps.GetElement(i);
        if (_GetValue<TfToken>(step.GetType()).value_or(TfToken()) !=
            HdRenderPipelineStepSchemaTokens->draw)
        {
            continue;
        }
        const TfToken materialTag =
            _GetValue<TfToken>(step.GetDraw().GetMaterialTag()).value_or(TfToken());
        if (materialTag == HdStMaterialTagTokens->translucent ||
            materialTag == HdStMaterialTagTokens->volume)
        {
            last = i;
        }
    }
    return last;
}

// The order-independent transparency draws only fill their own buffers. One resolve task right
// after the last translucent or volume draw composites the buffers into the color AOV, so the
// later draws cover them, and the steps in between (e.g. bounding boxes) stay under them. The
// options choose one technique for the whole pass: WBOIT draws volume without OIT.
SdfPath _CreateResolveTask(TaskManagerPtr& taskManager,
    RenderBufferSettingsProviderWeakPtr const& renderSettingsProvider,
    SdfPathVector const& taskPaths)
{
    const auto renderSettings = renderSettingsProvider.lock();
    if (!renderSettings || !renderSettings->IsAovSupported())
    {
        return {};
    }

    bool hasWbOit = false;
    bool hasOit   = false;
    for (SdfPath const& taskPath : taskPaths)
    {
        HdTask* task = taskManager->GetTask(taskPath).get();
        hasWbOit     = hasWbOit || dynamic_cast<WbOitRenderTask*>(task);
        hasOit       = hasOit || dynamic_cast<HdxOitRenderTask*>(task) ||
            dynamic_cast<HdxOitVolumeRenderTask*>(task);
    }

    if (hasWbOit)
    {
        return CreateWbOitResolveTask(taskManager, renderSettingsProvider);
    }
    if (hasOit)
    {
        return CreateOitResolveTask(taskManager, renderSettingsProvider);
    }
    return {};
}

} // anonymous namespace

SdfPathVector CreateRenderPipelineTasks(TaskManagerPtr& taskManager,
    RenderBufferSettingsProviderWeakPtr const& renderSettingsProvider,
    LightingSettingsProviderWeakPtr const& lightingSettingsProvider,
    FnGetLayerSettings const& getLayerSettings, HdRenderPipelineSchema const& pipeline,
    TaskCreationOptions const& options)
{
    SdfPathVector taskPaths;

    // The lighting and the sky dome come once for the whole pass, before the steps. Only Storm uses
    // these tasks.
    if (IsStormRenderDelegate(taskManager->GetRenderIndex()))
    {
        const bool lighting = _GetValue<bool>(pipeline.GetLighting()).value_or(false);
        const bool skydome  = _GetValue<bool>(pipeline.GetSkydome()).value_or(false);

        // Every render task reads the same lighting shader from the task context. The sky dome
        // needs it too, for the dome light cubemap, but not the shadows.
        if (lighting || skydome)
        {
            taskPaths.push_back(
                CreateLightingTask(taskManager, lightingSettingsProvider, getLayerSettings));
        }
        if (lighting)
        {
            taskPaths.push_back(CreateShadowTask(taskManager, getLayerSettings));
        }

        // The sky dome fills the background without depth test, so it must come before the draws.
        if (skydome)
        {
            taskPaths.push_back(
                CreateSkyDomeTask(taskManager, renderSettingsProvider, getLayerSettings));
        }
    }

    HdRenderPipelineStepVectorSchema const steps = pipeline.GetSteps();
    const size_t lastTransparencyStep            = _GetLastTransparencyStep(steps);
    for (size_t i = 0; i < steps.GetNumElements(); ++i)
    {
        HdRenderPipelineStepSchema const step = steps.GetElement(i);
        const TfToken name = _GetValue<TfToken>(step.GetName()).value_or(TfToken());
        const TfToken type = _GetValue<TfToken>(step.GetType()).value_or(TfToken());

        SdfPath taskPath;
        if (type == HdRenderPipelineStepSchemaTokens->draw)
        {
            taskPath = _CreateDrawTask(taskManager, renderSettingsProvider, getLayerSettings, name,
                _ReadDrawStep(step.GetDraw()), options);
        }
        else if (type == HdRenderPipelineStepSchemaTokens->boundingBox)
        {
            taskPath = _CreateBoundingBoxTask(
                taskManager, renderSettingsProvider, name, step.GetBoundingBox());
        }
        else
        {
            TF_WARN("Render pipeline step '%s' has the unsupported type '%s'.", name.GetText(),
                type.GetText());
        }

        if (!taskPath.IsEmpty())
        {
            if (!_GetValue<bool>(step.GetEnabled()).value_or(true))
            {
                taskManager->EnableTask(taskPath, false);
            }
            taskPaths.push_back(taskPath);
        }

        if (i == lastTransparencyStep)
        {
            const SdfPath resolvePath =
                _CreateResolveTask(taskManager, renderSettingsProvider, taskPaths);
            if (!resolvePath.IsEmpty())
            {
                taskPaths.push_back(resolvePath);
            }
        }
    }

    return taskPaths;
}

} // namespace HVT_NS
