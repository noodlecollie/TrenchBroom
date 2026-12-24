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

#include "fs/VpkFileSystem.h"

#include <fmt/format.h>
#include <fmt/std.h>
#include <vpkpp/vpkpp.h>

#include <algorithm>

namespace tb::fs
{

// Keep a whitelist of the file extensions we actually want to load,
// so that we don't end up pulling in the entire VPK.
static const std::array<std::filesystem::path, 2> ALLOWED_FILE_EXTENSIONS = {
  ".vmt",
  ".vtf",
};

Result<void> VpkFileSystem::doReadDirectory()
{
  std::unique_ptr<vpkpp::PackFile> vpkFile = vpkpp::VPK::open(m_filePath.string());

  if (!vpkFile)
  {
    return Error({"VPK file was invalid or not supported"});
  }

  const vpkpp::PackFile::EntryTrie& entries = vpkFile->getBakedEntries();

  for (auto it = entries.begin(); it != entries.end(); ++it)
  {
    const std::filesystem::path path(it.key());

    if (
      std::ranges::find(ALLOWED_FILE_EXTENSIONS, path.extension())
      == ALLOWED_FILE_EXTENSIONS.end())
    {
      continue;
    }

    addFile(path, [&vpkFile, path]() -> Result<std::shared_ptr<File>> {
      std::optional<std::vector<std::byte>> data = vpkFile->readEntry(path.string());

      if (!data.has_value())
      {
        return Error{fmt::format("Failed to read {} from VPK", path)};
      }

      // Annoyingly, we must copy the data from the vector
      std::unique_ptr<char[]> dataCopy(new char[data->size()]);
      std::memcpy(dataCopy.get(), data->data(), data->size());

      return std::static_pointer_cast<File>(
        std::make_shared<OwningBufferFile>(std::move(dataCopy), data->size()));
    });
  }

  return kdl::void_success;
}

} // namespace tb::fs
