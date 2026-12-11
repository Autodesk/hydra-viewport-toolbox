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

#include <pxr/imaging/hdx/oitVolumeRenderTask.h>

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

/// HdxOitVolumeRenderTask changing the layout of the depth AOV of its render pass state, which the
/// volume shader samples, instead of the depth texture an AovInputTask publishes in the task
/// context. So the AovInputTask can run after the transparency resolve.
class HVT_API OitVolumeRenderTask : public PXR_NS::HdxOitVolumeRenderTask
{
public:
    OitVolumeRenderTask(PXR_NS::HdSceneDelegate* delegate, PXR_NS::SdfPath const& id);
    ~OitVolumeRenderTask() override = default;

    OitVolumeRenderTask()                                      = delete;
    OitVolumeRenderTask(const OitVolumeRenderTask&)            = delete;
    OitVolumeRenderTask& operator=(const OitVolumeRenderTask&) = delete;

    void Prepare(PXR_NS::HdTaskContext* ctx, PXR_NS::HdRenderIndex* renderIndex) override;
    void Execute(PXR_NS::HdTaskContext* ctx) override;

private:
    PXR_NS::HdRenderIndex* _renderIndex { nullptr };
};

} // namespace HVT_NS
