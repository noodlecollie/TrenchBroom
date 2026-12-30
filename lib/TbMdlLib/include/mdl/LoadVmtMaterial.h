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

#pragma once

#include "base/Result.h"
#include "img/ImageAlphaDomain.h"

#include <filesystem>

namespace tb
{
namespace gl
{
class Texture;
}

namespace fs
{
class Reader;
class FileSystem;
} // namespace fs

namespace mdl
{

// For now, each VMT is treated as a separate texture, even though
// this is not strictly true - multiple materials can refer to the
// same texture. I've not got my head around TrenchBroom's material
// system well enough yet to work out how to share textures properly.

bool isVmtMaterial(const std::filesystem::path& path);
Result<gl::Texture> loadVmtMaterial(fs::Reader& reader, const fs::FileSystem& fs);

} // namespace mdl
} // namespace tb
