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

// Tests of hvt::TileCompositor, the composite of the valid regions of rendered tiles into one
// full-resolution image (see include/hvt/engine/tileCompositor.h and docs/README.md, tiled
// rendering). Pure CPU: the tiles are synthetic, no render is involved.

// glew.h has to be included first, through TestContextCreator.h.
#include <RenderingFramework/TestContextCreator.h>

#include <hvt/engine/tileCompositor.h>
#include <hvt/engine/tileIterator.h>

#include <pxr/base/gf/range2f.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/imaging/cameraUtil/framing.h>

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

namespace
{

// The test image: not a multiple of the valid tile size, so the last row and column of tiles
// are partial.
constexpr int kImageWidth  = 300;
constexpr int kImageHeight = 200;
constexpr int kTileSize    = 128;
constexpr int kMargin      = 8;

// The valid tile size of the tests' tiling.
constexpr int kValidTileSize = kTileSize - 2 * kMargin;

// The canary value filling the untouched parts of a client buffer: no synthetic pixel is
// canary on all four channels.
constexpr uint8_t kCanary = 0xCD;

// The synthetic pixel of the visual tile position (x, y), y down: the channels encode the
// position, so a misplaced row, column or tile shows up as a wrong color.
std::vector<uint8_t> MakeTilePixels(int tileW, int tileH, bool isTopDown)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(tileW) * tileH * 4);
    for (int bufferRow = 0; bufferRow < tileH; ++bufferRow)
    {
        // The visual (y-down) row this buffer row holds.
        const int y = isTopDown ? bufferRow : tileH - 1 - bufferRow;
        for (int x = 0; x < tileW; ++x)
        {
            uint8_t* pixel = pixels.data() + (static_cast<size_t>(bufferRow) * tileW + x) * 4;
            pixel[0]       = static_cast<uint8_t>(x % 251);
            pixel[1]       = static_cast<uint8_t>(y % 241);
            pixel[2]       = 77;
            pixel[3]       = 255;
        }
    }
    return pixels;
}

// Expects the synthetic pixel of the full-image position (x, y): the valid regions partition
// the image, so the pixel came from the tile-local position offset by the margin.
void ExpectPixelAt(std::vector<uint8_t> const& image, int x, int y)
{
    const int localX = x % kValidTileSize + kMargin;
    const int localY = y % kValidTileSize + kMargin;
    uint8_t const* pixel = image.data() + (static_cast<size_t>(y) * kImageWidth + x) * 4;
    EXPECT_EQ(pixel[0], localX % 251) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[1], localY % 241) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[2], 77) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[3], 255) << "at (" << x << ", " << y << ")";
}

// Expects the zero fill of the owning compositor's untouched pixels: no synthetic pixel is
// zero on all four channels.
void ExpectUntouchedAt(std::vector<uint8_t> const& image, int x, int y)
{
    uint8_t const* pixel = image.data() + (static_cast<size_t>(y) * kImageWidth + x) * 4;
    EXPECT_EQ(pixel[0], 0) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[1], 0) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[2], 0) << "at (" << x << ", " << y << ")";
    EXPECT_EQ(pixel[3], 0) << "at (" << x << ", " << y << ")";
}

// The tiling of the tests: margin 8, tile 128, over the 300x200 image.
hvt::TileIterator MakeIterator()
{
    hvt::TileIterator iterator;
    EXPECT_TRUE(iterator.Initialize(
        GfVec2i(kImageWidth, kImageHeight), kMargin, GfVec2i(kTileSize, kTileSize)));
    return iterator;
}

// Expects two images of the test size to be identical, reporting the count and the first
// location of the differing pixels: a plain EXPECT_EQ on the vectors would only print the
// first 32 bytes.
void ExpectIdentical(std::vector<uint8_t> const& lhs, std::vector<uint8_t> const& rhs)
{
    ASSERT_EQ(lhs.size(), rhs.size());

    size_t diffCount = 0;
    int firstX       = -1;
    int firstY       = -1;
    for (int y = 0; y < kImageHeight; ++y)
    {
        for (int x = 0; x < kImageWidth; ++x)
        {
            const size_t i = (static_cast<size_t>(y) * kImageWidth + x) * 4;
            if (std::memcmp(lhs.data() + i, rhs.data() + i, 4) != 0)
            {
                ++diffCount;
                if (firstX < 0)
                {
                    firstX = x;
                    firstY = y;
                }
            }
        }
    }

    EXPECT_EQ(diffCount, 0u) << "first differing pixel at (" << firstX << ", " << firstY << ")";
}

} // namespace

// ===========================================================================
// CompositeTile
// ===========================================================================

TEST(TestTileCompositor, CompositeTile_PlacesEveryValidRegionAtItsTilePosition)
{
    hvt::TileIterator iterator = MakeIterator();
    ASSERT_EQ(iterator.GetNumberOfTiles(), 6u); // 3 columns x 2 rows of 112-valid-pixel tiles.

    hvt::TileCompositor compositor(GfVec2i(kImageWidth, kImageHeight));
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    for (unsigned int row = 0; row < iterator.GetNumberOfRows(); ++row)
    {
        for (unsigned int col = 0; col < iterator.GetNumberOfColumns(); ++col)
        {
            ASSERT_TRUE(compositor.CompositeTile(iterator.GetTile(row, col), tilePixels.data(),
                /*isTopDownRowOrder=*/true));
        }
    }

    // Every image pixel holds the synthetic pixel of its own position: the valid regions
    // landed where their tiles say, the margin bands never leaked, and the partial last row
    // and column clamped to the image.
    const hvt::TiledImage image = compositor.TakeImage();
    ASSERT_EQ(image.size, GfVec2i(kImageWidth, kImageHeight));
    ASSERT_EQ(image.pixels.size(), static_cast<size_t>(kImageWidth) * kImageHeight * 4);
    for (int y = 0; y < kImageHeight; ++y)
    {
        for (int x = 0; x < kImageWidth; ++x)
        {
            ExpectPixelAt(image.pixels, x, y);
        }
    }
}

TEST(TestTileCompositor, CompositeTile_SkipsTheMarginBandAndWritesNothingElse)
{
    hvt::TileIterator iterator = MakeIterator();

    hvt::TileCompositor compositor(GfVec2i(kImageWidth, kImageHeight));
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    // One interior tile: only its valid region may reach the image.
    const hvt::TileContext tile = iterator.GetTile(0, 0);
    ASSERT_TRUE(compositor.CompositeTile(tile, tilePixels.data(), /*isTopDownRowOrder=*/true));

    const hvt::TiledImage image = compositor.TakeImage();
    for (int y = 0; y < kImageHeight; ++y)
    {
        for (int x = 0; x < kImageWidth; ++x)
        {
            const bool inValidRegion = x >= tile.minCoordinate[0] && x < tile.maxCoordinate[0] &&
                y >= tile.minCoordinate[1] && y < tile.maxCoordinate[1];
            if (inValidRegion)
            {
                ExpectPixelAt(image.pixels, x, y);
            }
            else
            {
                ExpectUntouchedAt(image.pixels, x, y);
            }
        }
    }
}

TEST(TestTileCompositor, CompositeTile_FlipsTheRowsOfABottomUpTile)
{
    hvt::TileIterator iterator = MakeIterator();

    // The same visual tile, stored in the two row orders the backends produce.
    std::vector<uint8_t> const topDownPixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);
    std::vector<uint8_t> const bottomUpPixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/false);

    hvt::TileCompositor topDownCompositor(GfVec2i(kImageWidth, kImageHeight));
    hvt::TileCompositor bottomUpCompositor(GfVec2i(kImageWidth, kImageHeight));
    for (unsigned int row = 0; row < iterator.GetNumberOfRows(); ++row)
    {
        for (unsigned int col = 0; col < iterator.GetNumberOfColumns(); ++col)
        {
            const hvt::TileContext tile = iterator.GetTile(row, col);
            ASSERT_TRUE(topDownCompositor.CompositeTile(
                tile, topDownPixels.data(), /*isTopDownRowOrder=*/true));
            ASSERT_TRUE(bottomUpCompositor.CompositeTile(
                tile, bottomUpPixels.data(), /*isTopDownRowOrder=*/false));
        }
    }

    // A bottom-up tile composited with the flip lands on the same pixels as the top-down
    // one: the per-row flip mirrors the source rows, not just their block origin.
    ExpectIdentical(topDownCompositor.TakeImage().pixels, bottomUpCompositor.TakeImage().pixels);
}

TEST(TestTileCompositor, CompositeTile_RejectsInvalidTiles)
{
    hvt::TileIterator iterator = MakeIterator();
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    hvt::TileCompositor compositor(GfVec2i(kImageWidth, kImageHeight));

    // A null pixel buffer.
    TfErrorMark mark;
    EXPECT_FALSE(compositor.CompositeTile(
        iterator.GetTile(0, 0), nullptr, /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // An empty tile: the framing data window is empty.
    EXPECT_FALSE(compositor.CompositeTile(
        hvt::TileContext {}, tilePixels.data(), /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A tile from a tiling of another image: the framing display window is not the image.
    hvt::TileIterator otherIterator;
    ASSERT_TRUE(otherIterator.Initialize(
        GfVec2i(100, 100), kMargin, GfVec2i(kTileSize, kTileSize)));
    EXPECT_FALSE(compositor.CompositeTile(otherIterator.GetTile(0, 0), tilePixels.data(),
        /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A tile whose valid region lies outside the image.
    hvt::TileContext outside;
    outside.minCoordinate = GfVec2i(0, 0);
    outside.maxCoordinate = GfVec2i(kImageWidth + 10, kTileSize);
    outside.displayWindow = GfRange2f(GfVec2f(0.0f, 0.0f),
        GfVec2f(static_cast<float>(kImageWidth), static_cast<float>(kImageHeight)));
    outside.framing        = CameraUtilFraming(outside.displayWindow,
        GfRect2i(GfVec2i(0, 0), kTileSize, kTileSize));
    EXPECT_FALSE(compositor.CompositeTile(outside, tilePixels.data(), /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A tile whose valid region lies outside the image, with a display window and buffer
    // that fit: only the image-bounds check rejects it.
    hvt::TileContext pastEdge;
    pastEdge.minCoordinate = GfVec2i(250, 0);
    pastEdge.maxCoordinate = GfVec2i(310, 112);
    pastEdge.displayWindow = GfRange2f(GfVec2f(8.0f - 250.0f, 8.0f),
        GfVec2f(8.0f - 250.0f + kImageWidth, 8.0f + kImageHeight));
    pastEdge.framing        = CameraUtilFraming(pastEdge.displayWindow,
        GfRect2i(GfVec2i(0, 0), kTileSize, kTileSize));
    EXPECT_FALSE(compositor.CompositeTile(pastEdge, tilePixels.data(), /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // A null row writer: the compositor rejects every tile.
    hvt::TileCompositor nullWriter(
        GfVec2i(kImageWidth, kImageHeight), hvt::TileCompositor::WriteRowFn {});
    EXPECT_FALSE(nullWriter.CompositeTile(iterator.GetTile(0, 0), tilePixels.data(),
        /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // No rejected tile wrote to the image.
    const hvt::TiledImage image = compositor.TakeImage();
    for (int y = 0; y < kImageHeight; ++y)
    {
        for (int x = 0; x < kImageWidth; ++x)
        {
            ExpectUntouchedAt(image.pixels, x, y);
        }
    }
}

TEST(TestTileCompositor, CompositeTile_RejectsCompositingAfterTakeImage)
{
    hvt::TileIterator iterator = MakeIterator();
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    hvt::TileCompositor compositor(GfVec2i(kImageWidth, kImageHeight));
    const hvt::TileContext firstTile = iterator.GetTile(0, 0);
    ASSERT_TRUE(
        compositor.CompositeTile(firstTile, tilePixels.data(), /*isTopDownRowOrder=*/true));
    const hvt::TiledImage image = compositor.TakeImage();
    ASSERT_TRUE(image);

    // The compositor no longer holds an image: compositing another tile is rejected, not
    // written through a dangling destination.
    const hvt::TileContext secondTile = iterator.GetTile(0, 1);
    TfErrorMark mark;
    EXPECT_FALSE(
        compositor.CompositeTile(secondTile, tilePixels.data(), /*isTopDownRowOrder=*/true));
    EXPECT_FALSE(mark.IsClean());
    mark.Clear();

    // The taken image is unchanged: the first tile's region holds its pixels, the second
    // tile's region is still untouched.
    ExpectPixelAt(image.pixels, firstTile.minCoordinate[0], firstTile.minCoordinate[1]);
    ExpectUntouchedAt(image.pixels, secondTile.minCoordinate[0], secondTile.minCoordinate[1]);
}

TEST(TestTileCompositor, CopiesAndMovesCompositeIntoTheirOwnImage)
{
    hvt::TileIterator iterator = MakeIterator();
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    // A half-composited owning compositor, then a copy and a move of it: each must hold its
    // own image. The owning writer once captured `this`, so a copy composited into the
    // original's pixels and a move into a released vector.
    hvt::TileCompositor original(GfVec2i(kImageWidth, kImageHeight));
    const hvt::TileContext firstTile = iterator.GetTile(0, 0);
    ASSERT_TRUE(
        original.CompositeTile(firstTile, tilePixels.data(), /*isTopDownRowOrder=*/true));

    hvt::TileCompositor copy  = original;
    hvt::TileCompositor moved = std::move(original);

    const hvt::TileContext secondTile = iterator.GetTile(0, 1);
    const hvt::TileContext thirdTile  = iterator.GetTile(1, 0);
    ASSERT_TRUE(copy.CompositeTile(secondTile, tilePixels.data(), /*isTopDownRowOrder=*/true));
    ASSERT_TRUE(moved.CompositeTile(thirdTile, tilePixels.data(), /*isTopDownRowOrder=*/true));

    // Each image holds exactly the tiles its compositor received, and nothing leaked between
    // them.
    const hvt::TiledImage copyImage  = copy.TakeImage();
    const hvt::TiledImage movedImage = moved.TakeImage();
    ExpectPixelAt(copyImage.pixels, firstTile.minCoordinate[0], firstTile.minCoordinate[1]);
    ExpectPixelAt(copyImage.pixels, secondTile.minCoordinate[0], secondTile.minCoordinate[1]);
    ExpectUntouchedAt(copyImage.pixels, thirdTile.minCoordinate[0], thirdTile.minCoordinate[1]);
    ExpectPixelAt(movedImage.pixels, firstTile.minCoordinate[0], firstTile.minCoordinate[1]);
    ExpectPixelAt(movedImage.pixels, thirdTile.minCoordinate[0], thirdTile.minCoordinate[1]);
    ExpectUntouchedAt(movedImage.pixels, secondTile.minCoordinate[0], secondTile.minCoordinate[1]);
}

// ===========================================================================
// The row writer
// ===========================================================================

TEST(TestTileCompositor, RowWriter_MatchesTheOwningConstructor)
{
    hvt::TileIterator iterator = MakeIterator();
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    // The owning constructor.
    hvt::TileCompositor owning(GfVec2i(kImageWidth, kImageHeight));
    // A writer into a packed client buffer, the same layout the owning one produces.
    std::vector<uint8_t> clientBuffer(
        static_cast<size_t>(kImageWidth) * kImageHeight * 4, kCanary);
    hvt::TileCompositor writer(GfVec2i(kImageWidth, kImageHeight),
        [&clientBuffer](int x, int y, uint8_t const* rowPixels, int width)
        {
            // Every row the compositor writes lies inside the image: a stray write shows
            // here, on any edge.
            EXPECT_GE(x, 0);
            EXPECT_LE(x + width, kImageWidth);
            EXPECT_GE(y, 0);
            EXPECT_LT(y, kImageHeight);
            std::memcpy(clientBuffer.data() + (static_cast<size_t>(y) * kImageWidth + x) * 4,
                rowPixels, static_cast<size_t>(width) * 4);
        });

    for (unsigned int row = 0; row < iterator.GetNumberOfRows(); ++row)
    {
        for (unsigned int col = 0; col < iterator.GetNumberOfColumns(); ++col)
        {
            const hvt::TileContext tile = iterator.GetTile(row, col);
            ASSERT_TRUE(owning.CompositeTile(tile, tilePixels.data(), /*isTopDownRowOrder=*/true));
            ASSERT_TRUE(writer.CompositeTile(tile, tilePixels.data(), /*isTopDownRowOrder=*/true));
        }
    }

    // The writer produced the same bytes as the owning constructor...
    const hvt::TiledImage image = owning.TakeImage();
    ExpectIdentical(clientBuffer, image.pixels);

    // ...and holds no image itself: the client already has the pixels.
    const hvt::TiledImage empty = writer.TakeImage();
    EXPECT_FALSE(empty);
    EXPECT_EQ(writer.GetImageSize(), GfVec2i(kImageWidth, kImageHeight));

    // TakeImage released the owning compositor's image: a second take is empty.
    EXPECT_FALSE(owning.TakeImage());
}

TEST(TestTileCompositor, RowWriter_WritesAtTheClientStride)
{
    hvt::TileIterator iterator = MakeIterator();
    std::vector<uint8_t> const tilePixels =
        MakeTilePixels(kTileSize, kTileSize, /*isTopDown=*/true);

    // A padded-stride destination, like Revit's ARasterImageBuffer: each row is wider than the
    // image by 16 bytes of padding.
    constexpr int64_t kStride = static_cast<int64_t>(kImageWidth) * 4 + 16;
    std::vector<uint8_t> clientBuffer(static_cast<size_t>(kStride) * kImageHeight, kCanary);
    hvt::TileCompositor writer(GfVec2i(kImageWidth, kImageHeight),
        [&clientBuffer, kStride](int x, int y, uint8_t const* rowPixels, int width)
        {
            // Every row the compositor writes lies inside the image: a stray write shows
            // here, on any edge.
            EXPECT_GE(x, 0);
            EXPECT_LE(x + width, kImageWidth);
            EXPECT_GE(y, 0);
            EXPECT_LT(y, kImageHeight);
            std::memcpy(clientBuffer.data() + static_cast<size_t>(y) * kStride + x * 4, rowPixels,
                static_cast<size_t>(width) * 4);
        });

    for (unsigned int row = 0; row < iterator.GetNumberOfRows(); ++row)
    {
        for (unsigned int col = 0; col < iterator.GetNumberOfColumns(); ++col)
        {
            ASSERT_TRUE(writer.CompositeTile(iterator.GetTile(row, col), tilePixels.data(),
                /*isTopDownRowOrder=*/true));
        }
    }

    // Every row landed at its stride, and the padding was never touched.
    for (int y = 0; y < kImageHeight; ++y)
    {
        for (int x = 0; x < kImageWidth; ++x)
        {
            const int localX  = x % kValidTileSize + kMargin;
            const int localY  = y % kValidTileSize + kMargin;
            uint8_t const* pixel =
                clientBuffer.data() + static_cast<size_t>(y) * kStride + x * 4;
            EXPECT_EQ(pixel[0], localX % 251) << "at (" << x << ", " << y << ")";
            EXPECT_EQ(pixel[1], localY % 241) << "at (" << x << ", " << y << ")";
            EXPECT_EQ(pixel[2], 77) << "at (" << x << ", " << y << ")";
            EXPECT_EQ(pixel[3], 255) << "at (" << x << ", " << y << ")";
        }
        uint8_t const* padding =
            clientBuffer.data() + static_cast<size_t>(y) * kStride + kImageWidth * 4;
        for (int byte = 0; byte < 16; ++byte)
        {
            EXPECT_EQ(padding[byte], kCanary) << "in the padding of row " << y;
        }
    }
}
