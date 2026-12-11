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

#include <hvt/tasks/oitVolumeRenderTask.h>

#include "renderPassAovs.h"

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#pragma clang diagnostic ignored "-Wc++20-extensions"
#elif defined(_MSC_VER)
#pragma warning(push)
#endif
// clang-format on

#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hgi/texture.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

OitVolumeRenderTask::OitVolumeRenderTask(HdSceneDelegate* delegate, SdfPath const& id) :
    HdxOitVolumeRenderTask(delegate, id)
{
}

void OitVolumeRenderTask::Prepare(HdTaskContext* ctx, HdRenderIndex* renderIndex)
{
    _renderIndex = renderIndex;
    HdxOitVolumeRenderTask::Prepare(ctx, renderIndex);
}

void OitVolumeRenderTask::Execute(HdTaskContext* ctx)
{
    const HdRenderPassStateSharedPtr renderPassState = _GetRenderPassState(ctx);
    const HgiTextureHandle depth                     = renderPassState
        ? GetRenderPassAovTexture(*renderPassState, _renderIndex, HdAovTokens->depth)
        : HgiTextureHandle();
    if (!depth)
    {
        HdxOitVolumeRenderTask::Execute(ctx);
        return;
    }

    // HdxOitVolumeRenderTask changes the layout of the depth texture of the task context.
    const ScopedTaskContextValue scopedDepth(ctx, HdAovTokens->depth, VtValue(depth));
    HdxOitVolumeRenderTask::Execute(ctx);
}

} // namespace HVT_NS
