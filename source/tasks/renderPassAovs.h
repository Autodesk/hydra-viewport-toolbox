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

#include <hvt/namespace.h>

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/task.h>
#include <pxr/imaging/hgi/texture.h>

#include <optional>

PXR_NAMESPACE_OPEN_SCOPE
class HdRenderIndex;
class HdRenderPassState;
PXR_NAMESPACE_CLOSE_SCOPE

namespace HVT_NS
{

/// Returns the single-sampled texture of an AOV of the render pass state, i.e., the texture the
/// render tasks draw into, or an empty handle if the AOV has no binding or its render buffer is not
/// backed by an Hgi texture (e.g., non-Storm render delegates).
PXR_NS::HgiTextureHandle GetRenderPassAovTexture(PXR_NS::HdRenderPassState const& renderPassState,
    PXR_NS::HdRenderIndex* renderIndex, PXR_NS::TfToken const& aovName);

/// Same as above, with the render pass state in the task context.
PXR_NS::HgiTextureHandle GetRenderPassAovTexture(
    PXR_NS::HdTaskContext* ctx, PXR_NS::HdRenderIndex* renderIndex, PXR_NS::TfToken const& aovName);

/// Sets a task context value for the lifetime of the instance, then restores the previous one.
class ScopedTaskContextValue
{
public:
    ScopedTaskContextValue(
        PXR_NS::HdTaskContext* ctx, PXR_NS::TfToken const& key, PXR_NS::VtValue const& value) :
        _ctx(ctx), _key(key)
    {
        const auto it = _ctx->find(_key);
        if (it != _ctx->end())
        {
            _previous = it->second;
        }
        (*_ctx)[_key] = value;
    }

    ~ScopedTaskContextValue()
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

    ScopedTaskContextValue(const ScopedTaskContextValue&)            = delete;
    ScopedTaskContextValue& operator=(const ScopedTaskContextValue&) = delete;

private:
    PXR_NS::HdTaskContext* _ctx;
    PXR_NS::TfToken _key;
    std::optional<PXR_NS::VtValue> _previous;
};

} // namespace HVT_NS
