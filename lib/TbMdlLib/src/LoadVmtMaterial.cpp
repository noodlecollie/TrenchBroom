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

#include "mdl/LoadVmtMaterial.h"

#include "fs/FileSystem.h"
#include "fs/Reader.h"
#include "gl/Texture.h"
#include "mdl/LoadVtfTexture.h"

#include "kd/path_utils.h"
#include "kd/string_compare.h"
#include "kd/string_format.h"

#include <vdfparser/vdf.hpp>

namespace tb
{
namespace mdl
{

static bool isSupportedMaterialShader(const std::string& shader)
{
  return kdl::ci::str_compare(shader, "LightmappedGeneric")
         || kdl::ci::str_compare(shader, "LightmappedReflective")
         || kdl::ci::str_compare(shader, "WorldTwoTextureBlend")
         || kdl::ci::str_compare(shader, "WorldVertexTransition")
         || kdl::ci::str_compare(shader, "VertexLitGeneric")
         || kdl::ci::str_compare(shader, "Water")
         || kdl::ci::str_compare(shader, "UnlitGeneric");
}

// If the alpha channel is being used as a mask, or the material is
// for an eye, ignore the alpha component.
static bool shouldIgnoreAlphaChannel(const VdfParser::KeyValue& kv)
{
  return kv.hasChild("$basealphaenvmapmask") || kv.hasChild("$selfillum")
         || kv.hasChild("$basemapalphaphongmask") || kv.hasChild("$iris");
}

static Result<std::pair<std::string, VdfParser::KeyValue>> getShader(
  const VdfParser::KeyValue& kv)
{
  const auto& children = kv.getChildren();

  if (children == std::nullopt || children->size() == 0)
  {
    return Error{"VMT file contained no root node"};
  }

  if (children->size() != 1)
  {
    return Error{"VMT file contained more than one root node"};
  }

  return std::pair<std::string, VdfParser::KeyValue>{
    children->begin()->first,
    children->begin()->second,
  };
}

static Result<gl::Texture> parseMaterial(VdfParser::KeyValue kv, const fs::FileSystem& fs)
{
  Result<std::pair<std::string, VdfParser::KeyValue>> shaderResult = getShader(kv);

  if (shaderResult.is_error())
  {
    return std::get<Error>(shaderResult.error());
  }

  auto [shaderName, shaderDetails] = std::move(shaderResult.value());

  if (!isSupportedMaterialShader(shaderName))
  {
    return Error{fmt::format("VMT shader '{}' is not supported", shaderName)};
  }

  std::optional<std::string> baseTexture =
    kv.getNestedValue({shaderName, "$basetexture"});

  if (!baseTexture.has_value())
  {
    return Error{
      fmt::format("Could not find '{}/{}' in VMT shader", shaderName, "$basetexture"),
    };
  }

  const bool ignoreAlpha = shouldIgnoreAlphaChannel(shaderDetails);

  return fs.openFile(std::filesystem::path(*baseTexture)) | kdl::and_then([&](auto file) {
           auto reader = file->reader().buffer();
           return loadVtfTexture(reader);
         })
         | kdl::transform([&](gl::Texture&& texture) -> gl::Texture {
             if (ignoreAlpha)
             {
               texture.setAlphaDomain(img::ImageAlphaDomain::Opaque);
             }
             return texture;
           });
}

bool isVmtMaterial(const std::filesystem::path& path)
{
  return kdl::path_to_lower(path.extension()) == ".vmt";
}

Result<gl::Texture> loadVmtMaterial(fs::Reader& reader, const fs::FileSystem& fs)
{
  try
  {
    return parseMaterial(VdfParser::fromString(reader.readString(reader.size())), fs);
  }
  catch (const std::exception& ex)
  {
    return Error{ex.what()};
  }
}

} // namespace mdl
} // namespace tb
