// Copyright 2025 Autodesk, Inc.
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

#include <hvt/tasks/wboitResolveTask.h>

#include <hvt/tasks/resources.h>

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
#include <iostream>

PXR_NAMESPACE_USING_DIRECTIVE

#include "wboitTokens.h"

namespace HVT_NS
{

namespace
{

const TfToken& _GetShaderPath()
{
    static const TfToken shader { GetShaderPath("wboitResolve.glslfx").generic_u8string(), TfToken::Immortal };
    return shader;
}

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#pragma clang diagnostic ignored "-Wc++20-extensions"
#elif defined(_MSC_VER)
#pragma warning(push)
#endif

TF_DEFINE_PRIVATE_TOKENS(_tokens, ((shader, "WBOIT_Resolve::Fragment")));

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on

// Returns the single-sampled color texture of the render pass state in the task context, i.e.,
// the color AOV the transparent geometry is composited into.
HgiTextureHandle _GetColorTexture(HdTaskContext* ctx, HdRenderIndex* renderIndex)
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

    const HdRenderPassAovBindingVector& aovBindings = renderPassState->GetAovBindings();
    const auto binding = std::find_if(aovBindings.begin(), aovBindings.end(),
        [](HdRenderPassAovBinding const& aovBinding)
        { return aovBinding.aovName == HdAovTokens->color; });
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

} // namespace

WbOitResolveTask::WbOitResolveTask(HdSceneDelegate*, SdfPath const& id) : HdxTask(id) {}

void WbOitResolveTask::_Sync(
    HdSceneDelegate* /* delegate */, HdTaskContext* /* ctx */, HdDirtyBits* dirtyBits)
{
    HD_TRACE_FUNCTION();
    HF_MALLOC_TAG_FUNCTION();

    if (!_shader)
    {
        _shader = std::make_unique<HdxFullscreenShader>(_GetHgi(), "WBOIT Resolve Shader");

        HgiShaderFunctionDesc shaderDesc;
        shaderDesc.debugName   = _tokens->shader.GetString();
        shaderDesc.shaderStage = HgiShaderStageFragment;
        HgiShaderFunctionAddStageInput(&shaderDesc, "uvOut", "vec2");
        HgiShaderFunctionAddTexture(&shaderDesc, "buffer0", 0);
        HgiShaderFunctionAddTexture(&shaderDesc, "buffer1", 1);
        HgiShaderFunctionAddStageOutput(&shaderDesc, "hd_FragColor", "vec4", "color");

        _shader->SetProgram(_GetShaderPath(), _tokens->shader, shaderDesc);
    }

    *dirtyBits = HdChangeTracker::Clean;
}

void WbOitResolveTask::Prepare(HdTaskContext*, HdRenderIndex* renderIndex)
{
    _renderIndex = renderIndex;
}

void WbOitResolveTask::Execute(HdTaskContext* ctx)
{
    HD_TRACE_FUNCTION();
    HF_MALLOC_TAG_FUNCTION();

    if (ctx->erase(HdxTokens->oitRequestFlag) == 0)
    {
        // Nothing to do when the WBOIT request flag is not present.
        return;
    }

    const HgiTextureHandle aovTexture = _GetColorTexture(ctx, _renderIndex);

    HgiTextureHandle buffer0, buffer1;
    _GetTaskContextData(ctx, _wboitTokens->hdxWboitBufferOne, &buffer0);
    _GetTaskContextData(ctx, _wboitTokens->hdxWboitBufferTwo, &buffer1);

    if (!aovTexture || !buffer0 || !buffer1)
    {
        TF_CODING_ERROR("Missing textures for WBOIT resolve task");
        return;
    }

    // HgiTexture::SubmitLayoutChange only started returning the previous layout (so it can be
    // restored afterwards) in USD >= 25.08; before that it returns void.
#if PXR_VERSION >= 2508
    const auto oldLayout0 = buffer0->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
    const auto oldLayout1 = buffer1->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
#else
    buffer0->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
    buffer1->SubmitLayoutChange(HgiTextureUsageBitsShaderRead);
#endif

    _shader->BindTextures({ buffer0, buffer1 });
    _shader->SetBlendState(true, HgiBlendFactor::HgiBlendFactorSrcAlpha,
        HgiBlendFactor::HgiBlendFactorOneMinusSrcAlpha, HgiBlendOp::HgiBlendOpAdd,
        HgiBlendFactor::HgiBlendFactorOne, HgiBlendFactor::HgiBlendFactorOneMinusSrcAlpha,
        HgiBlendOp::HgiBlendOpAdd);

    _shader->Draw(aovTexture, {});

#if PXR_VERSION >= 2508
    buffer0->SubmitLayoutChange(oldLayout0);
    buffer1->SubmitLayoutChange(oldLayout1);
#endif
}

const TfToken& WbOitResolveTask::GetToken()
{
    static const TfToken token { "wboitResolveTask", TfToken::Immortal };
    return token;
}

// -------------------------------------------------------------------------- //
// VtValue Requirements
// -------------------------------------------------------------------------- //

std::ostream& operator<<(std::ostream& out, const WbOitResolveTaskParams& /* pv */)
{
    out << "WbOitResolveTask Params: (none)";
    return out;
}

bool operator==(const WbOitResolveTaskParams& /* lhs */, const WbOitResolveTaskParams& /* rhs */)
{
    return true;
}

bool operator!=(const WbOitResolveTaskParams& lhs, const WbOitResolveTaskParams& rhs)
{
    return !(lhs == rhs);
}

} // namespace HVT_NS
