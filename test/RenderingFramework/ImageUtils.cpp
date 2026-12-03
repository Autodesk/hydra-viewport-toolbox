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

#include <RenderingFramework/ImageUtils.h>

#include <iomanip> // for std::precision()

// For STB headers, disable warnings for deprecated symbols.
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wtype-limits"
#endif

#include <RenderingFramework/stb/stb_image.h>
#include <RenderingFramework/stb/stb_image_write.h>

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <pxr/pxr.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/tf/diagnostic.h>

#include <algorithm>
#include <cmath>
#include <cstring>

PXR_NAMESPACE_USING_DIRECTIVE

namespace RenderingUtils
{

std::string readImage(const std::string& filePath, int& width, int& height, int& channels)
{
    unsigned char* raw = stbi_load(filePath.c_str(), &width, &height, &channels, STBI_rgb_alpha);

    if (!raw)
    {
        throw std::runtime_error("Texture File Loading failed");
    }

    std::string data;
    data.resize(width * height * channels);
    memcpy((void*)data.c_str(), (void*)raw, data.length()); // nosec

    return data;
}

bool writeImage(const std::filesystem::path& filePath, int width, int height,
    const std::vector<uint8_t>& rgbaPixels, bool flipVertically)
{
    const std::filesystem::path directory = filePath.parent_path();
    if (!std::filesystem::exists(directory))
    {
        if (!std::filesystem::create_directories(directory))
        {
            throw std::runtime_error(
                std::string("Failed to create the directory: ") + directory.string());
        }
    }
    std::filesystem::remove(filePath);

    stbi_flip_vertically_on_write(flipVertically ? 1 : 0);
    const bool result =
        stbi_write_png(filePath.string().c_str(), width, height, 4, rgbaPixels.data(), 0);
    stbi_flip_vertically_on_write(0);

    return result;
}

bool compareImages(const std::string& filePath1, const std::string& filePath2, uint8_t threshold,
    uint16_t pixelCountThreshold)
{
    // A simple structure that reads a image file using STB.
    struct LoadPNG
    {
        // Constructor.
        explicit LoadPNG(const std::string& filePath, int& width, int& height, int& channels)
        {
            // Use STB to load the specified file as a RGBA image.
            pData = ::stbi_load(filePath.c_str(), &width, &height, &channels, STBI_rgb_alpha);
            if (!pData)
            {
                throw std::runtime_error(std::string("Error for ") + filePath +
                    ": missing or corrupted file: " + stbi_failure_reason());
            }

            // Make sure the image has RGBA channels.
            if (channels != STBI_rgb_alpha)
            {
                throw std::runtime_error(
                    std::string("Error for ") + filePath + ": wrong number of channels");
            }
        }

        // Destructor.
        ~LoadPNG() { ::stbi_image_free(pData); }

        unsigned char* pData = nullptr;
    };

    // Function that compares data for two pixels and returns the maximum value difference between
    // them among the available channels. For example, [10,10,10,255] vs. [12,10,10,255] returns 2.
    auto fnDiff = [](uint8_t pix1[], uint8_t pix2[], int numChannels) -> int
    {
        int maxDiff = 0;
        for (int i = 0; i < numChannels; i++)
        {
            maxDiff = std::max(maxDiff, std::abs(pix2[i] - pix1[i]));
        }

        return maxDiff;
    };

    // Load the two input files as images.
    int width1 = -1, height1 = -1, channels1 = -1;
    LoadPNG file1(filePath1, width1, height1, channels1);
    int width2 = -1, height2 = -1, channels2 = -1;
    LoadPNG file2(filePath2, width2, height2, channels2);

    // Make sure the images have the same dimensions and number of channels.
    if (width1 != width2 || height1 != height2 || channels1 != channels2)
    {
        throw std::runtime_error("The images are incompatible");
    }

    // Get the pixel data for both images.
    uint8_t* pPix1 = file1.pData;
    uint8_t* pPix2 = file2.pData;

    // Iterate the image pixels and count the number of pixels that have one more channel values
    // that exceed the specified threshold, and determine the largest difference.
    int maxDiff        = 0;
    int countPixelDiff = 0;
    for (int y = 0; y < height1; ++y)
    {
        for (int x = 0; x < width1; ++x)
        {
            // Compute the largest difference among the pixel channel values and record whether it
            // exceeds the specified threshold.
            int currentDiff = fnDiff(pPix1, pPix2, channels1);
            if (currentDiff > threshold)
            {
                maxDiff = std::max(maxDiff, currentDiff);
                countPixelDiff++;
            }

            // Go to the data for the next pixel.
            pPix1 += 4;
            pPix2 += 4;
        }
    }

    // If the threshold was exceeded for more pixels than the pixel count threshold, then create a
    // readable string report and throw an exception with the report.
    if (countPixelDiff > pixelCountThreshold)
    {
        float percentDiff = (100.0f * countPixelDiff) / (width1 * height1);
        std::stringstream str;
        str << std::setprecision(2) << "Image comparison failed: " << countPixelDiff
            << " pixel(s) (" << percentDiff << "%) with max difference " << maxDiff << "/256.\n"
            << "\tBaseline: " << filePath2 << "\n\tComputed: " << filePath1;
        throw std::runtime_error(str.str());
    }

    return true;
}

bool compositeTile(std::vector<uint8_t>& image, pxr::GfVec2i const& imageSize,
    hvt::TileContext const& tile, uint8_t const* tilePixels, bool isTopDownRowOrder)
{
    if (imageSize[0] <= 0 || imageSize[1] <= 0)
    {
        TF_CODING_ERROR("compositeTile: the image size (%d, %d) must be positive.",
            imageSize[0], imageSize[1]);
        return false;
    }
    if (image.size() != static_cast<size_t>(imageSize[0]) * imageSize[1] * 4)
    {
        TF_CODING_ERROR("compositeTile: the image buffer must hold imageSize[0] * "
                        "imageSize[1] * 4 bytes.");
        return false;
    }
    if (!tilePixels)
    {
        TF_CODING_ERROR("compositeTile: no tile pixels to composite.");
        return false;
    }

    const pxr::GfRect2i dataWindow = tile.framing.dataWindow;
    const int tileW                = dataWindow.GetWidth();
    const int tileH                = dataWindow.GetHeight();
    if (tileW <= 0 || tileH <= 0)
    {
        TF_CODING_ERROR("compositeTile: the tile framing data window is empty.");
        return false;
    }

    const int validW = tile.maxCoordinate[0] - tile.minCoordinate[0];
    const int validH = tile.maxCoordinate[1] - tile.minCoordinate[1];
    if (validW <= 0 || validH <= 0)
    {
        return true; // An empty tile contributes nothing.
    }

    // The margin the framing implies: the display window minimum is (margin - tile min).
    const int marginX = static_cast<int>(std::lround(tile.framing.displayWindow.GetMin()[0])) +
        tile.minCoordinate[0];
    const int marginY = static_cast<int>(std::lround(tile.framing.displayWindow.GetMin()[1])) +
        tile.minCoordinate[1];
    const int margin = std::min(marginX, marginY);
    if (margin < 0)
    {
        TF_CODING_ERROR("compositeTile: the tile framing implies a negative margin.");
        return false;
    }

    // A tile from an iterator built for another image size or margin would read or write out
    // of bounds, so validate.
    if (tile.minCoordinate[0] < 0 || tile.minCoordinate[1] < 0 ||
        tile.maxCoordinate[0] > imageSize[0] || tile.maxCoordinate[1] > imageSize[1])
    {
        TF_CODING_ERROR("compositeTile: the tile [%d, %d) x [%d, %d) lies outside the image "
                        "(%d, %d).",
            tile.minCoordinate[0], tile.maxCoordinate[0], tile.minCoordinate[1],
            tile.maxCoordinate[1], imageSize[0], imageSize[1]);
        return false;
    }
    const pxr::GfVec2f displaySize = tile.framing.displayWindow.GetSize();
    if (std::lround(displaySize[0]) != imageSize[0] ||
        std::lround(displaySize[1]) != imageSize[1])
    {
        TF_CODING_ERROR("compositeTile: the tile framing display window is not the image "
                        "(%d, %d).",
            imageSize[0], imageSize[1]);
        return false;
    }
    if (margin + validW > tileW || margin + validH > tileH)
    {
        TF_CODING_ERROR("compositeTile: the tile's valid region does not fit in its buffer.");
        return false;
    }

    // The valid region of the tile, in the row order of tilePixels: the image is top-down, so
    // on a backend whose textures store the bottom row first the source rows are mirrored,
    // not just offset.
    for (int row = 0; row < validH; ++row)
    {
        const int srcRow  = isTopDownRowOrder ? margin + row : tileH - 1 - margin - row;
        const uint8_t* src = tilePixels + (static_cast<size_t>(srcRow) * tileW + margin) * 4;

        // One row of the packed, top-down image.
        const int x = tile.minCoordinate[0];
        const int y = tile.minCoordinate[1] + row;
        uint8_t* dst = image.data() + (static_cast<size_t>(y) * imageSize[0] + x) * 4;
        std::memcpy(dst, src, static_cast<size_t>(validW) * 4);
    }
    return true;
}

} // namespace RenderingUtils
