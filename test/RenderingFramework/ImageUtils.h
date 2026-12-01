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

#pragma once

#if __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wunused-parameter"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4244)
#pragma warning(disable : 4305)
#pragma warning(disable : 4275)
#pragma warning(disable : 4100)
#endif

#include <pxr/base/gf/matrix4d.h>

#if __clang__
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <hvt/engine/tileIterator.h>

#include <cmath>
#include <cstdint>
#include <sstream>
#include <type_traits>
#include <filesystem>
#include <vector>

namespace RenderingUtils
{

template <typename T>
void compare(const T& ref, const T& res, const char* filename, int line)
{
    size_t nbElems = 0;
    if constexpr (std::is_same<T, pxr::GfMatrix4d>::value)
    {
        nbElems = 16;
    }
    else if constexpr (std::is_same<T, pxr::GfVec3d>::value)
    {
        nbElems = 3;
    }
    else
    {
        throw std::runtime_error("Unsupported type!");
    }

    const double* ref_data = ref.data();
    const double* res_data = res.data();

    // The comparison is based on a range around the expected value.

    for (size_t idx = 0; idx < nbElems; ++idx)
    {
        const double fabs_ref  = std::fabs(ref_data[idx]);
        const double threshold = fabs_ref ? fabs_ref * 0.001 : 0.001;

        if ((ref_data[idx] - threshold) <= res_data[idx] &&
            res_data[idx] <= (ref_data[idx] + threshold))
        {
            continue;
        }

        std::stringstream err;
        err << filename << ":" << line << ": ";
        err << "ref[" << idx << "] = " << ref_data[idx] << " != ";
        err << "res[" << idx << "] = " << res_data[idx];
        throw std::runtime_error(err.str());
    }
}

/// Read a PNG image.
std::string readImage(const std::string& filePath, int& width, int& height, int& channels);

/// Writes raw 8-bit RGBA pixels to a PNG file.
/// \note The first row of \p rgbaPixels becomes the top row of the PNG file, unless
///       \p flipVertically is set, in which case it becomes the bottom row.
/// \param filePath The full output file path (including extension).
/// \param width The image width in pixels.
/// \param height The image height in pixels.
/// \param rgbaPixels The pixel data, 4 bytes per pixel.
/// \param flipVertically When true, flips the image vertically while writing.
/// \return True if the file was written successfully.
bool writeImage(std::filesystem::path const& filePath, int width, int height,
    std::vector<uint8_t> const& rgbaPixels, bool flipVertically);

/// Compares two images using a threshold.
///
/// Returns true if the images are similar and throws an exception if more than the number pixels
/// defined by the pixelCountThreshhold differ by more than the threshold amount in one or more
/// channels.
bool compareImages(const std::string& filePath1, const std::string& filePath2,
    uint8_t threshold = 1, uint16_t pixelCountThreshold = 0);

/// Composites the valid region of one rendered tile into a full-resolution image buffer:
/// the tile's margin band is skipped, the valid region lands at the tile's full-image
/// position, and the row order of the backend's textures is handled.
/// \param image The image buffer, imageSize[0] * imageSize[1] * 4 bytes, 8-bit RGBA, the
///        first row being the top of the image.
/// \param imageSize The full image size, in pixels.
/// \param tile The tile, from a TileIterator or the manager's tileOutput hook; the tile
///        dimensions are tile.framing.dataWindow's.
/// \param tilePixels The tile pixels, 8-bit RGBA, in the row order isTopDownRowOrder says.
/// \param isTopDownRowOrder Whether the first row of tilePixels is the top of the tile
///        (Metal) or the bottom (GL, Vulkan).
/// \return False, leaving the image unchanged, when the tile is rejected (a coding error is
///         then posted).
bool compositeTile(std::vector<uint8_t>& image, pxr::GfVec2i const& imageSize,
    hvt::TileContext const& tile, uint8_t const* tilePixels, bool isTopDownRowOrder);

} // namespace RenderingUtils

#define TST_ASSERT(a, b) RenderingUtils::compare(a, b, __FILE__, __LINE__)
