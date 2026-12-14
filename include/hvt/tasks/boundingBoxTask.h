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

// clang-format off
#if __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wgnu-anonymous-struct"
#pragma clang diagnostic ignored "-Wnested-anon-types"
#pragma clang diagnostic ignored "-Wgnu-zero-variadic-macro-arguments"
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wdeprecated-copy"
#pragma clang diagnostic ignored "-Wextra-semi"
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4003)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcpp"
#endif
// clang-format on

#include <pxr/imaging/hdx/boundingBoxTask.h>

// clang-format off
#if __clang__
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
// clang-format on

namespace HVT_NS
{

/// HdxBoundingBoxTask drawing into the color and depth AOVs of the render pass state in the task
/// context, like HdxOitResolveTask, instead of the textures an AovInputTask publishes. So it can
/// run among the draws, before the transparency resolve composites the translucent geometry and the
/// volumes over the boxes. When the render buffers are not Hgi textures (non-Storm render
/// delegates), it draws into the textures of the AovInputTask, as HdxBoundingBoxTask does.
class HVT_API BoundingBoxTask : public PXR_NS::HdxBoundingBoxTask
{
public:
    BoundingBoxTask(PXR_NS::HdSceneDelegate* delegate, PXR_NS::SdfPath const& id);
    ~BoundingBoxTask() override = default;

    BoundingBoxTask()                                  = delete;
    BoundingBoxTask(const BoundingBoxTask&)            = delete;
    BoundingBoxTask& operator=(const BoundingBoxTask&) = delete;

    void Prepare(PXR_NS::HdTaskContext* ctx, PXR_NS::HdRenderIndex* renderIndex) override;
    void Execute(PXR_NS::HdTaskContext* ctx) override;

private:
    PXR_NS::HdRenderIndex* _renderIndex { nullptr };
};

} // namespace HVT_NS
