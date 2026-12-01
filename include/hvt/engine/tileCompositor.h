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

#include <hvt/engine/tileIterator.h>

#include <cstdint>
#include <functional>
#include <vector>

namespace HVT_NS
{

/// The result of a tiled render: a full-resolution 8-bit RGBA image, the first row being the
/// top of the image.
struct TiledImage
{
    /// The image size, in pixels.
    PXR_NS::GfVec2i size { 0, 0 };
    /// The pixels, size[0] * size[1] * 4 bytes, top row first.
    std::vector<uint8_t> pixels;

    /// Returns true when the image is not empty.
    explicit operator bool() const { return !pixels.empty(); }
};

/// Composites the valid regions of rendered tiles into one full-resolution image: the margin
/// band of each tile is skipped, the valid region lands at the tile's full-image position, and
/// the row order of the backend's textures is handled. The orientation subtleties that took
/// bug fixes to get right live here, once.
class HVT_API TileCompositor
{
public:
    /// Writes one row of the composited image: the row's full-image position (y = 0 being the
    /// top of the image) and its pixels, 8-bit RGBA. The pixels are only valid during the
    /// call. The writer owns the destination: its container, its row stride, its channel
    /// order.
    using WriteRowFn = std::function<void(int x, int y, uint8_t const* rowPixels, int width)>;

    /// Allocates the full image: imageSize[0] * imageSize[1] * 4 bytes, 8-bit RGBA, top row
    /// first. TakeImage returns it.
    explicit TileCompositor(PXR_NS::GfVec2i const& imageSize);

    /// Composites into an image the client writes row by row, through the given writer — for
    /// clients whose container is not a packed RGBA8 buffer (padded rows, another channel
    /// order, another memory model): the compositor owns the margin, placement and row-order
    /// math, the writer owns the destination. TakeImage returns an empty image.
    TileCompositor(PXR_NS::GfVec2i const& imageSize, WriteRowFn writeRow);

    /// Composites the valid region of one tile (the tile minus its margin band) at the tile's
    /// full-image position.
    /// \param tile The tile, from a TileIterator or the manager's tileOutput hook; the tile
    ///        dimensions are tile.framing.dataWindow's.
    /// \param tilePixels The tile pixels, dataWindow width * height * 4 bytes, 8-bit RGBA.
    /// \param isTopDownRowOrder Whether the first row of tilePixels is the top of the tile
    ///        (Metal) or the bottom (GL, Vulkan); IsTopDownTextureRowOrder reports it.
    /// \return False, leaving the image unchanged, when the tile is rejected or the image
    ///         was already taken (a coding error is then posted).
    bool CompositeTile(TileContext const& tile, uint8_t const* tilePixels, bool isTopDownRowOrder);

    /// The full image size, in pixels.
    PXR_NS::GfVec2i GetImageSize() const { return _imageSize; }

    /// Returns the composited image and releases it; empty when compositing through a client
    /// writer (the client already holds the pixels). Further CompositeTile calls are
    /// rejected: composite into a new compositor instead.
    TiledImage TakeImage();

private:
    /// The full image size, in pixels; zero until successfully constructed.
    PXR_NS::GfVec2i _imageSize { 0, 0 };
    /// The composited pixels, or empty when compositing through a client writer.
    std::vector<uint8_t> _pixels;
    /// Writes one row of the image into the client's destination; empty in the owning mode,
    /// which writes into _pixels directly — a writer capturing `this` would break every
    /// copy and move of the compositor.
    WriteRowFn _writeRow;
    /// True once TakeImage released the pixels: further tiles are rejected.
    bool _taken { false };
};

} // namespace HVT_NS
