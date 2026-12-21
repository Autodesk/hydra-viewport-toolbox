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

#include <hvt/api.h>
#include <hvt/engine/lightingSettingsProvider.h>
#include <hvt/engine/renderBufferSettingsProvider.h>
#include <hvt/engine/taskCreationHelpers.h>
#include <hvt/engine/taskManager.h>
#include <hvt/schemas/renderPipelineSchemas.h>

#include <pxr/usd/sdf/path.h>

namespace HVT_NS
{

/// Creates the tasks of a render pipeline (see source/schemas/renderPipelineSchemas.py), at the end
/// of the task list. Only draw and bounding box steps are supported for now; other step types are
/// skipped with a warning.
///
/// On Storm, the lighting and shadow tasks come first when the pipeline has lighting, then the sky
/// dome task when it has a sky dome (with the lighting task, which provides the dome light
/// cubemap). Then each draw step creates, in step order, the task CreateRenderTask() creates for
/// its material tag (e.g. OIT or WBOIT for translucent, depending on options), named after the
/// material tag. Its values are recomputed at each commit by DefaultRenderTaskUpdateFn(), then
/// overridden by the step.
///
/// A bounding box step creates the task CreateBoundingBoxTask() creates, with the line style of the
/// step; the boxes stay runtime values of the task. It draws into the AOVs of the render pass
/// state, so it needs no AOV input task.
///
/// When AOVs are supported and the pipeline has order-independent transparency draws, one resolve
/// task comes right after the last translucent or volume draw step: the later steps cover the
/// transparency, and the steps in between (e.g. bounding boxes) stay under it. It is the WBOIT
/// resolve task when there is a WBOIT render task, or else the OIT resolve task. The options choose
/// the technique for the whole pass, as in CreateRenderTask(): with WBOIT, volume uses a plain
/// render task.
///
/// \param taskManager The task manager to update.
/// \param renderSettingsProvider An accessor instance for render buffer and AOV settings.
/// \param lightingSettingsProvider An accessor instance for lighting settings.
/// \param getLayerSettings Callback for accessing the layer settings.
/// \param pipeline The render pipeline.
/// \param options Controls the techniques used for the material tags with their own rules.
/// \return The unique identifiers of the created tasks, in order.
HVT_API extern PXR_NS::SdfPathVector CreateRenderPipelineTasks(TaskManagerPtr& taskManager,
    RenderBufferSettingsProviderWeakPtr const& renderSettingsProvider,
    LightingSettingsProviderWeakPtr const& lightingSettingsProvider,
    FnGetLayerSettings const& getLayerSettings, PXR_NS::HdRenderPipelineSchema const& pipeline,
    TaskCreationOptions const& options = {});

} // namespace HVT_NS
