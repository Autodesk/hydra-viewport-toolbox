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

#include <hvt/engine/tileCompositor.h>

#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/tf/diagnostic.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

PXR_NAMESPACE_USING_DIRECTIVE

namespace HVT_NS
{

TileCompositor::TileCompositor(GfVec2i const& imageSize)
{
    if (imageSize[0] <= 0 || imageSize[1] <= 0)
    {
        TF_CODING_ERROR("TileCompositor: the image size (%d, %d) must be positive.",
            imageSize[0], imageSize[1]);
        return;
    }

    _imageSize        = imageSize;
    const size_t size = static_cast<size_t>(imageSize[0]) * imageSize[1] * 4;
    _pixels.assign(size, 0);
}

TileCompositor::TileCompositor(GfVec2i const& imageSize, WriteRowFn writeRow)
{
    if (imageSize[0] <= 0 || imageSize[1] <= 0)
    {
        TF_CODING_ERROR("TileCompositor: the image size (%d, %d) must be positive.",
            imageSize[0], imageSize[1]);
        return;
    }
    if (!writeRow)
    {
        TF_CODING_ERROR("TileCompositor: the row writer must not be null.");
        return;
    }

    _imageSize = imageSize;
    _writeRow  = std::move(writeRow);
}

bool TileCompositor::CompositeTile(TileContext const& tile, uint8_t const* tilePixels,
    bool isTopDownRowOrder)
{
    if (!tilePixels)
    {
        TF_CODING_ERROR("TileCompositor: no tile pixels to composite.");
        return false;
    }
    if (_taken)
    {
        TF_CODING_ERROR("TileCompositor: the image was already taken; composite into a new "
                        "compositor instead.");
        return false;
    }
    if (_pixels.empty() && !_writeRow)
    {
        TF_CODING_ERROR("TileCompositor: no image to composite into.");
        return false;
    }

    const GfRect2i dataWindow = tile.framing.dataWindow;
    const int tileW            = dataWindow.GetWidth();
    const int tileH            = dataWindow.GetHeight();
    if (tileW <= 0 || tileH <= 0)
    {
        TF_CODING_ERROR("TileCompositor: the tile framing data window is empty.");
        return false;
    }

    const int validW = tile.maxCoordinate[0] - tile.minCoordinate[0];
    const int validH = tile.maxCoordinate[1] - tile.minCoordinate[1];
    if (validW <= 0 || validH <= 0)
    {
        return true; // An empty tile contributes nothing.
    }

    // The margin the framing implies: the display window minimum is (margin - tile min), the
    // same derivation as DepthGuideBuilder::AccumulateTile.
    const int marginX = static_cast<int>(std::lround(tile.framing.displayWindow.GetMin()[0])) +
        tile.minCoordinate[0];
    const int marginY = static_cast<int>(std::lround(tile.framing.displayWindow.GetMin()[1])) +
        tile.minCoordinate[1];
    const int margin = std::min(marginX, marginY);
    if (margin < 0)
    {
        TF_CODING_ERROR("TileCompositor: the tile framing implies a negative margin.");
        return false;
    }

    // A tile from an iterator built for another image size or margin would read or write out
    // of bounds; this is a public API, so validate like DepthGuideBuilder::AccumulateTile.
    if (tile.minCoordinate[0] < 0 || tile.minCoordinate[1] < 0 ||
        tile.maxCoordinate[0] > _imageSize[0] || tile.maxCoordinate[1] > _imageSize[1])
    {
        TF_CODING_ERROR("TileCompositor: the tile [%d, %d) x [%d, %d) lies outside the image "
                        "(%d, %d).",
            tile.minCoordinate[0], tile.maxCoordinate[0], tile.minCoordinate[1],
            tile.maxCoordinate[1], _imageSize[0], _imageSize[1]);
        return false;
    }
    const GfVec2f displaySize = tile.framing.displayWindow.GetSize();
    if (std::lround(displaySize[0]) != _imageSize[0] ||
        std::lround(displaySize[1]) != _imageSize[1])
    {
        TF_CODING_ERROR("TileCompositor: the tile framing display window is not the image "
                        "(%d, %d).",
            _imageSize[0], _imageSize[1]);
        return false;
    }
    if (margin + validW > tileW || margin + validH > tileH)
    {
        TF_CODING_ERROR("TileCompositor: the tile's valid region does not fit in its buffer.");
        return false;
    }

    // The valid region of the tile, in the row order of tilePixels: the image is top-down, so
    // on a backend whose textures store the bottom row first the source rows are mirrored,
    // not just offset — the same per-row flip as the how-to's composite loop.
    for (int row = 0; row < validH; ++row)
    {
        const int srcRow = isTopDownRowOrder ? margin + row : tileH - 1 - margin - row;
        const uint8_t* src =
            tilePixels + (static_cast<size_t>(srcRow) * tileW + margin) * 4;

        const int x = tile.minCoordinate[0];
        const int y = tile.minCoordinate[1] + row;
        if (_writeRow)
        {
            _writeRow(x, y, src, validW);
        }
        else
        {
            // The owning mode: one row of the packed, top-down image.
            uint8_t* dst =
                _pixels.data() + (static_cast<size_t>(y) * _imageSize[0] + x) * 4;
            std::memcpy(dst, src, static_cast<size_t>(validW) * 4);
        }
    }
    return true;
}

TiledImage TileCompositor::TakeImage()
{
    if (_pixels.empty())
    {
        return {}; // A client writer already holds the pixels.
    }

    TiledImage image;
    image.size   = _imageSize;
    image.pixels = std::move(_pixels);
    _taken       = true;
    return image;
}

} // namespace HVT_NS
