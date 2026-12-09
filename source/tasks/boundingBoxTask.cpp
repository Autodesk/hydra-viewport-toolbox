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

#include <hvt/tasks/boundingBoxTask.h>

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
#include <pxr/imaging/hgi/texture.h>

// clang-format off
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
// clang-format on

#include <optional>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

namespace
{

// Sets a task context value for the lifetime of the instance, then restores the previous one.
class _ScopedTaskContextValue
{
public:
    _ScopedTaskContextValue(HdTaskContext* ctx, TfToken const& key, VtValue const& value) :
        _ctx(ctx), _key(key)
    {
        const auto it = _ctx->find(_key);
        if (it != _ctx->end())
        {
            _previous = it->second;
        }
        (*_ctx)[_key] = value;
    }

    ~_ScopedTaskContextValue()
    {
        if (_previous)
        {
            (*_ctx)[_key] = *_previous;
        }
        else
        {
            _ctx->erase(_key);
        }
    }

    _ScopedTaskContextValue(const _ScopedTaskContextValue&)            = delete;
    _ScopedTaskContextValue& operator=(const _ScopedTaskContextValue&) = delete;

private:
    HdTaskContext* _ctx;
    TfToken _key;
    std::optional<VtValue> _previous;
};

} // namespace

BoundingBoxTask::BoundingBoxTask(HdSceneDelegate* delegate, SdfPath const& id) :
    HdxBoundingBoxTask(delegate, id)
{
}

void BoundingBoxTask::Prepare(HdTaskContext* ctx, HdRenderIndex* renderIndex)
{
    _renderIndex = renderIndex;
    HdxBoundingBoxTask::Prepare(ctx, renderIndex);
}

void BoundingBoxTask::Execute(HdTaskContext* ctx)
{
    const HgiTextureHandle color = GetRenderPassAovTexture(ctx, _renderIndex, HdAovTokens->color);
    const HgiTextureHandle depth = GetRenderPassAovTexture(ctx, _renderIndex, HdAovTokens->depth);
    if (!color || !depth)
    {
        HdxBoundingBoxTask::Execute(ctx);
        return;
    }

    // HdxBoundingBoxTask draws into the AOV textures of the task context.
    const _ScopedTaskContextValue scopedColor(ctx, HdAovTokens->color, VtValue(color));
    const _ScopedTaskContextValue scopedDepth(ctx, HdAovTokens->depth, VtValue(depth));
    HdxBoundingBoxTask::Execute(ctx);
}

} // namespace HVT_NS
