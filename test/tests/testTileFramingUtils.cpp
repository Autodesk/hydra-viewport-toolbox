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

// Tests of the shared tile-framing helpers of include/hvt/tasks/tileFramingUtils.h.

// glew.h has to be included first, through TestContextCreator.h.
#include <RenderingFramework/TestContextCreator.h>

#include <RenderingFramework/TestFlags.h>

#include <hvt/tasks/tileFramingUtils.h>

#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/tokens.h>

#include <gtest/gtest.h>

using namespace TestHelpers;
PXR_NAMESPACE_USING_DIRECTIVE

TEST(TestTileFramingUtils, ComputeImagePixelOffset_AddressesTheTileBufferInTheImage)
{
    // The tile of this framing extends past the bottom of the image (a partial last tile row):
    // the display window is the full image, and the data window is the render buffer.
    const GfRange2f displayWindow(GfVec2f(-96.f, -40.f), GfVec2f(4.f, 60.f));
    const CameraUtilFraming framing(displayWindow, GfRect2i(GfVec2i(0, 0), 64, 64));

    GfVec2i offset, imageSize;

    // An invalid framing addresses the whole buffer.
    hvt::ComputeImagePixelOffset(
        CameraUtilFraming(), GfVec2i(128, 64), /*isTopDown=*/false, &offset, &imageSize);
    EXPECT_EQ(offset, GfVec2i(0, 0));
    EXPECT_EQ(imageSize, GfVec2i(128, 64));

    // Top down: the buffer origin is the negated display window minimum.
    hvt::ComputeImagePixelOffset(framing, GfVec2i(64, 64), /*isTopDown=*/true, &offset, &imageSize);
    EXPECT_EQ(offset, GfVec2i(96, 40));
    EXPECT_EQ(imageSize, GfVec2i(100, 100));

    // Bottom up, on a backend whose textures store the bottom row first: the buffer origin is the
    // bottom row of the buffer, image row imageSize.y - bufferSize.y - originY in texture row
    // order. The tile extends past the bottom of the image, so the offset is negative.
    hvt::ComputeImagePixelOffset(
        framing, GfVec2i(64, 64), /*isTopDown=*/false, &offset, &imageSize);
    EXPECT_EQ(offset, GfVec2i(96, -4));
    EXPECT_EQ(imageSize, GfVec2i(100, 100));
}

HVT_TEST(TestTileFramingUtils, IsTopDownTextureRowOrder_MatchesTheBackend)
{
    auto context       = TestHelpers::CreateTestContext(64, 64);
    const bool isMetal = TestHelpers::GetRenderingBackend() == HgiTokens->Metal;
    EXPECT_EQ(hvt::IsTopDownTextureRowOrder(context->_backend->hgi()), isMetal);
    EXPECT_FALSE(hvt::IsTopDownTextureRowOrder(nullptr));
}
