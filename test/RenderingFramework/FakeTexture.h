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

#include <pxr/imaging/hgi/texture.h>

namespace TestSupport
{

// A texture object that owns no GPU resource, so a valid texture handle can be used where the
// texture is never read, without a GPU context.
class FakeTexture : public PXR_NS::HgiTexture
{
public:
    explicit FakeTexture(PXR_NS::HgiTextureDesc const& desc = PXR_NS::HgiTextureDesc()) :
        HgiTexture(desc)
    {
    }

    size_t GetByteSizeOfResource() const override { return 0; }
    uint64_t GetRawResource() const override { return 0; }
    PXR_NS::HgiTextureUsage SubmitLayoutChange(PXR_NS::HgiTextureUsage /* newLayout */) override
    {
        return 0;
    }
};

} // namespace TestSupport
