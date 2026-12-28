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
#include "fs/Reader.h"
#include "mdl/EntityModel.h"
#include "mdl/Palette.h"

#include <filesystem>
#include <optional>
#include <string>

namespace tb
{
class Logger;

namespace fs
{
class FileSystem;
} // namespace fs

namespace mdl
{

bool canLoadSourceEngineMdlModel(const std::filesystem::path& path, fs::Reader reader);

Result<EntityModelData> loadSourceEngineMdlModel(
  const std::filesystem::path& path,
  fs::Reader reader,
  const fs::FileSystem& fs,
  Logger& logger);

} // namespace mdl
} // namespace tb
