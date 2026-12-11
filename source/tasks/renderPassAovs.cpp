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
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/renderPassState.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hdx/tokens.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on

#include <algorithm>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

HgiTextureHandle GetRenderPassAovTexture(
    HdRenderPassState const& renderPassState, HdRenderIndex* renderIndex, TfToken const& aovName)
{
    const HdRenderPassAovBindingVector& aovBindings = renderPassState.GetAovBindings();
    const auto binding = std::find_if(aovBindings.begin(), aovBindings.end(),
        [&aovName](HdRenderPassAovBinding const& aovBinding)
        { return aovBinding.aovName == aovName; });
    if (binding == aovBindings.end())
    {
        return {};
    }

    HdRenderBuffer* renderBuffer = binding->renderBuffer;
    if (!renderBuffer && renderIndex)
    {
        renderBuffer = static_cast<HdRenderBuffer*>(
            renderIndex->GetBprim(HdPrimTypeTokens->renderBuffer, binding->renderBufferId));
    }
    if (!renderBuffer)
    {
        return {};
    }

    const VtValue resource = renderBuffer->GetResource(/* multiSampled = */ false);
    return resource.IsHolding<HgiTextureHandle>() ? resource.UncheckedGet<HgiTextureHandle>()
                                                  : HgiTextureHandle();
}

HgiTextureHandle GetRenderPassAovTexture(
    HdTaskContext* ctx, HdRenderIndex* renderIndex, TfToken const& aovName)
{
    const auto it = ctx->find(HdxTokens->renderPassState);
    if (it == ctx->end() || !it->second.IsHolding<HdRenderPassStateSharedPtr>())
    {
        return {};
    }
    const HdRenderPassStateSharedPtr renderPassState =
        it->second.UncheckedGet<HdRenderPassStateSharedPtr>();
    if (!renderPassState)
    {
        return {};
    }
    return GetRenderPassAovTexture(*renderPassState, renderIndex, aovName);
}

} // namespace HVT_NS
