/*
 Copyright (C) 2026 NoodleCollie

 This file is part of TrenchBroom.

 TrenchBroom is free software: you can redistribute it and/or modify
 it under the terms of the GNU General Public License as published by
 the Free Software Foundation, either version 3 of the License, or
 (at your option) any later version.

 TrenchBroom is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 GNU General Public License for more details.

 You should have received a copy of the GNU General Public License
 along with TrenchBroom. If not, see <http://www.gnu.org/licenses/>.
 */

#include "mdl/LoadVtfTexture.h"

#include "fs/Reader.h"
#include "gl/Texture.h"

#include "kd/path_utils.h"

#include <squish/squish.h>
#include <vtfparser/vtf.hpp>

#include <functional>

namespace tb
{
namespace mdl
{

// For sanity in this file: squish::u8 and std::byte should be safe to reinterpret_cast
// between one another.
static_assert(
  sizeof(squish::u8) == sizeof(std::byte)
  && std::is_standard_layout_v<squish::u8> && std::is_trivial_v<squish::u8>
  && std::is_standard_layout_v<std::byte> && std::is_trivial_v<std::byte>);

// For sanity in this file: squish::u8 and unsigned char should be safe to
// reinterpret_cast between one another.
static_assert(
  sizeof(squish::u8) == sizeof(unsigned char)
  && std::is_standard_layout_v<squish::u8> && std::is_trivial_v<squish::u8>
  && std::is_standard_layout_v<unsigned char> && std::is_trivial_v<unsigned char>);

using TextureBufferProducerFunc = std::function<gl::TextureBuffer(
  const std::span<const std::byte>& /*inputData*/, size_t /*width*/, size_t /*height*/)>;

static gl::TextureBuffer textureBufferVerbatimCopy(
  const std::span<const std::byte>& inputData, size_t, size_t)
{
  gl::TextureBuffer buffer(inputData.size());
  memcpy(buffer.data(), inputData.data(), buffer.size());
  return buffer;
}

// Assumes input has four channels
template <typename Func>
static gl::TextureBuffer shuffleBytesToRgba(
  const std::span<const std::byte>& rawData, size_t width, size_t height, Func callback)
{
  static constexpr size_t CHANNELS = 4;

  gl::TextureBuffer outData(width * height * CHANNELS);
  const size_t totalPixels = width * height;
  const std::byte* in = rawData.data();
  std::byte* out = reinterpret_cast<std::byte*>(outData.data());

  for (size_t pixel = 0; pixel < totalPixels; ++pixel)
  {
    assert(in + CHANNELS <= rawData.data() + rawData.size());

    assert(
      reinterpret_cast<unsigned char*>(out) + CHANNELS
      <= outData.data() + outData.size());

    callback(in, out);

    in += CHANNELS;
    out += CHANNELS;
  }

  return outData;
}

static gl::TextureBuffer decompressDxtToRgba(
  const std::span<const std::byte>& compressedData,
  size_t width,
  size_t height,
  int squishFlags)
{
  static constexpr size_t CHANNELS = 4;

  gl::TextureBuffer decompressedData(width * height * CHANNELS);

  // Not a particularly safe function call, thanks Squish ¯\_(ツ)_/¯
  // I'm not exactly sure why the function takes "pitch" instead of
  // the number of channels, but it appears to denote the length of
  // each row in the output image buffer.
  squish::DecompressImage(
    reinterpret_cast<squish::u8*>(decompressedData.data()),
    static_cast<int>(width),
    static_cast<int>(height),
    static_cast<int>(width * CHANNELS),
    compressedData.data(),
    squishFlags);

  return decompressedData;
}

static gl::TextureBuffer abgr8888ToRgba8888(
  const std::span<const std::byte>& compressedData, size_t width, size_t height)
{
  return shuffleBytesToRgba(
    compressedData, width, height, [](const std::byte* in, std::byte* out) {
      out[0] = in[3];
      out[1] = in[2];
      out[2] = in[1];
      out[3] = in[0];
    });
}

static gl::TextureBuffer argb8888ToRgba8888(
  const std::span<const std::byte>& compressedData, size_t width, size_t height)
{
  return shuffleBytesToRgba(
    compressedData, width, height, [](const std::byte* in, std::byte* out) {
      out[0] = in[1];
      out[1] = in[2];
      out[2] = in[3];
      out[3] = in[0];
    });
}

// Uses Kahan summation: https://en.wikipedia.org/wiki/Kahan_summation_algorithm
// Assumes RGB(A). If the span length is not a multiple of the pixel length, the
// number of pixels used is truncated.
static Color computeAverageColour(const std::span<const std::byte>& data, bool hasAlpha)
{
  const size_t pixelSize = (hasAlpha ? 4 : 3) * sizeof(std::byte);
  const size_t numPixels = data.size() / pixelSize;

  if (numPixels < 1)
  {
    return Color{};
  }

  if (numPixels == 1)
  {
    return Color{RgbB{
      static_cast<uint8_t>(data[0]),
      static_cast<uint8_t>(data[1]),
      static_cast<uint8_t>(data[2]),
    }};
  }

  vm::vec3d sumHi{
    static_cast<float>(data[0]),
    static_cast<float>(data[1]),
    static_cast<float>(data[2]),
  };

  vm::vec3d sumLo;

  for (size_t pixelIndex = 1; pixelIndex < numPixels; ++pixelIndex)
  {
    const size_t dataOffset = pixelIndex * pixelSize;
    const vm::vec3d oldSum = sumHi;

    sumLo = sumLo
            + vm::vec3d{
              static_cast<float>(data[dataOffset]),
              static_cast<float>(data[dataOffset + 1]),
              static_cast<float>(data[dataOffset + 2]),
            };

    sumHi = sumHi + sumLo;
    sumLo = sumLo + (oldSum - sumHi);
  }

  const vm::vec3d avg = sumHi / static_cast<double>(numPixels);

  return Color{RgbB{
    static_cast<uint8_t>(avg.x()),
    static_cast<uint8_t>(avg.y()),
    static_cast<uint8_t>(avg.z()),
  }};
}

// This uses the low-res thumbnail because we assume that this is already
// essentially a pre-filtered version of the high-res image, and don't
// want to waste loads of time averaging the entire thing.
static Color computeAverageColour(VtfParser::Vtf& vtf)
{
  // DXT1 does not support alpha.
  static constexpr size_t DXT1_CHANNELS = 3;

  const VtfParser::ImageFormat imageFormat = vtf.getLowResImageFormat();

  // This is apparently almost always DXT1.
  // If in some cases it's not, we can deal with that later.
  if (imageFormat != VtfParser::ImageFormat::DXT1)
  {
    throw std::runtime_error("Expected VTF low-res image format to be DXT1");
  }

  std::span<const std::byte> compressedData = vtf.getLowResImageData();
  VtfParser::Vtf::LowResImageExtent extent = vtf.getLowResImageExtent();

  gl::TextureBuffer decompressedData = decompressDxtToRgba(
    compressedData,
    static_cast<size_t>(extent.width),
    static_cast<size_t>(extent.height),
    squish::kDxt1);

  std::span<const std::byte> decompressedSpan(
    reinterpret_cast<const std::byte*>(decompressedData.data()),
    reinterpret_cast<const std::byte*>(decompressedData.data())
      + decompressedData.size());

  return computeAverageColour(decompressedSpan, true);
}

static Result<gl::TextureBufferList> getMipmaps(
  VtfParser::Vtf& vtf, TextureBufferProducerFunc producer)
{
  // Sanity:
  static_assert(
    sizeof(std::byte) == sizeof(decltype(*(gl::TextureBuffer(0).data()))),
    "Expected TextureBuffer to hold bytes");

  if (!producer)
  {
    producer = textureBufferVerbatimCopy;
  }

  const std::span<const std::byte> imageData = vtf.getHighResImageData();
  const uint8_t numMipLevels = vtf.getMipLevels();

  gl::TextureBufferList mipmaps;
  mipmaps.reserve(static_cast<size_t>(numMipLevels));

  for (uint8_t level = 0; level < numMipLevels; ++level)
  {
    const size_t dataOffset = vtf.getImageSliceOffset(level);
    const VtfParser::Vtf::HighResImageExtent mipExtent = vtf.getHighResImageExtent(level);

    // Sanity:
    if (mipExtent.depth != 1)
    {
      return Error{"Expected mipmap depth to be 1"};
    }

    const size_t dataLength = static_cast<size_t>(mipExtent.width)
                              * static_cast<size_t>(mipExtent.height)
                              * (4 * sizeof(std::byte));

    mipmaps.emplace_back(producer(
      imageData.subspan(dataOffset, dataLength), mipExtent.width, mipExtent.height));
  }

  return mipmaps;
}

static Result<gl::Texture> loadTexture(
  VtfParser::Vtf vtf, TextureBufferProducerFunc producer, GLenum glFormat)
{
  return getMipmaps(vtf, std::move(producer))
         | kdl::transform([&](gl::TextureBufferList&& mipmaps) -> gl::Texture {
             const VtfParser::Vtf::HighResImageExtent fullImageExtent =
               vtf.getHighResImageExtent(0);

             return gl::Texture{
               static_cast<size_t>(fullImageExtent.width),
               static_cast<size_t>(fullImageExtent.height),
               computeAverageColour(vtf),
               glFormat,
               gl::NoEmbeddedDefaults{},
               std::move(mipmaps),
             };
           });
}

static Result<gl::Texture> loadTexture(VtfParser::Vtf vtf)
{
  // Leave cubemap support for later.
  if (vtf.getFaces() != 1)
  {
    return Error{"Loading cubemap VTFs is not yet supported"};
  }

  // We probably won't ever need to load volumetric textures.
  if (vtf.getHighResImageExtent().depth != 1)
  {
    return Error{"Loading volumetric VTFs is not supported"};
  }

  // These formats are the common ones. This may need to be updated
  // in future if we find out other textures are not loading properly.
  switch (vtf.getHighResImageFormat())
  {
  case VtfParser::ImageFormat::DXT1: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_RGB);
  }
  case VtfParser::ImageFormat::DXT3: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_RGBA);
  }
  case VtfParser::ImageFormat::DXT5: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_RGBA);
  }
  case VtfParser::ImageFormat::RGBA8888: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_RGBA);
  }
  case VtfParser::ImageFormat::ABGR8888: {
    return loadTexture(vtf, abgr8888ToRgba8888, GL_RGBA);
  }
  case VtfParser::ImageFormat::ARGB8888: {
    return loadTexture(vtf, argb8888ToRgba8888, GL_RGBA);
  }
  case VtfParser::ImageFormat::BGRA8888: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_BGRA);
  }
  case VtfParser::ImageFormat::RGB888: {
    return loadTexture(vtf, textureBufferVerbatimCopy, GL_RGB);
  }
  default: {
    return Error{
      fmt::format(
        "Unsupprted VTF image format (ID: {})",
        static_cast<int32_t>(vtf.getHighResImageFormat())),
    };
  }
  }
}

bool isVtfTexture(const std::filesystem::path& path)
{
  return kdl::path_to_lower(path.extension()) == ".vtf";
}

Result<gl::Texture> loadVtfTexture(fs::Reader& reader)
{
  try
  {
    std::vector<std::byte> textureData(reader.size());
    reader.read(reinterpret_cast<unsigned char*>(textureData.data()), textureData.size());
    std::span<const std::byte> span(textureData);

    return loadTexture(VtfParser::Vtf(span));
  }
  catch (const std::exception& ex)
  {
    return Error{ex.what()};
  }
}

} // namespace mdl
} // namespace tb
