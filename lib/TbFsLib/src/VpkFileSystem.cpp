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

#include "fs/DiskIO.h"

#include <fmt/format.h>
#include <fmt/std.h>
#include <vpkparser/vpkparser.hpp>

#include <algorithm>

// REMOVE ME
#include <iostream>

namespace tb::fs
{

// Keep a whitelist of the file extensions we actually want to load,
// so that we don't end up pulling in the entire VPK.
static const std::array<std::filesystem::path, 6> ALLOWED_FILE_EXTENSIONS = {
  ".vmt",
  ".vtf",
  ".mdl",
  ".phy",
  ".vvd",
  ".vtx",
};

struct VpkFileSystem::VpkState
{
  BufferedReader reader;
  std::span<std::byte> dataSpan;

  // The *_dir.vpk file
  std::unique_ptr<VpkParser::Vpk> vpk;

  // The other archives, starting from *_000.vpk
  std::vector<std::shared_ptr<CFile>> subArchives;

  std::string vpkBaseName;

  explicit VpkState(tb::fs::CFile& file)
    : reader(file.reader().buffer())
  {
    const std::byte* begin = reinterpret_cast<const std::byte*>(reader.begin());
    const std::byte* end = reinterpret_cast<const std::byte*>(reader.end());
    vpk = std::make_unique<VpkParser::Vpk>(std::span<const std::byte>(begin, end));
  }

  ~VpkState()
  {
    // Make sure the VPK is destroyed first
    vpk.reset();
  }
};

VpkFileSystem::VpkFileSystem(std::filesystem::path filePath, std::shared_ptr<CFile> file)
  : ImageFileSystem<CFile>(std::move(filePath), std::move(file))
{
}

VpkFileSystem::~VpkFileSystem() {}

Result<void> VpkFileSystem::doReadDirectory()
{
  static const std::string DIR_SUFFIX("_dir");

  try
  {
    m_state = std::make_unique<VpkState>(*m_file);

    std::string stem = m_filePath.stem().string();

    if (stem.size() > DIR_SUFFIX.length())
    {
      std::size_t suffixPos = stem.rfind(DIR_SUFFIX);

      if (suffixPos == stem.size() - DIR_SUFFIX.length())
      {
        m_state->vpkBaseName = stem.substr(0, stem.size() - DIR_SUFFIX.length());
      }
    }

    if (m_state->vpkBaseName.empty())
    {
      return Error{
        fmt::format("VPK file {} was not in *{}.vpk form", m_filePath, DIR_SUFFIX)};
    }

    return readDirectoryRecursive("");
  }
  catch (const std::exception& ex)
  {
    return Error{ex.what()};
  }
}

Result<void> VpkFileSystem::readDirectoryRecursive(std::filesystem::path dirPath)
{
  VpkParser::DirectoryContents contents = m_state->vpk->list(dirPath);

  for (const std::filesystem::path& filePath : contents.files)
  {
    if (
      std::ranges::find(ALLOWED_FILE_EXTENSIONS, filePath.extension())
      == ALLOWED_FILE_EXTENSIONS.end())
    {
      continue;
    }

    const std::filesystem::path fullFilePath = dirPath / filePath;

    addFile(fullFilePath, [this, fullFilePath]() -> Result<std::shared_ptr<File>> {
      std::lock_guard lock(m_mutex);

      assert(m_state && m_state->vpk);

      // Should never happen:
      if (!m_state || !m_state->vpk)
      {
        return Error{fmt::format("VPK for {} has been destroyed", fullFilePath)};
      }

      try
      {
        const VpkParser::File& md = m_state->vpk->getFileMetadata(fullFilePath);

        return lazyOpenArchive(static_cast<size_t>(md.archiveIndex))
          .and_then(
            [&](std::shared_ptr<CFile> archiveFile) -> Result<std::shared_ptr<File>> {
              const size_t dataSize = md.size;
              std::unique_ptr<char[]> data(new char[dataSize]);

              Reader reader = archiveFile->reader();
              reader.seekFromBegin(static_cast<size_t>(md.offset));
              reader.read(reinterpret_cast<unsigned char*>(data.get()), dataSize);

              return std::static_pointer_cast<File>(
                std::make_shared<OwningBufferFile>(std::move(data), dataSize));
            });
      }
      catch (const std::exception& ex)
      {
        return Error{fmt::format("Error reading {}: {}", fullFilePath, ex.what())};
      }
    });
  }

  for (const std::filesystem::path& dir : contents.directories)
  {
    Result<void> result = readDirectoryRecursive(dirPath / dir);

    if (result.is_error())
    {
      return result;
    }
  }

  return kdl::void_success;
}

Result<std::shared_ptr<CFile>> VpkFileSystem::lazyOpenArchive(size_t archiveIndex)
{
  assert(!m_state->vpkBaseName.empty());

  if (m_state->subArchives.size() > archiveIndex && m_state->subArchives[archiveIndex])
  {
    return m_state->subArchives[archiveIndex];
  }

  std::stringstream stream;
  stream << m_state->vpkBaseName << "_" << std::setw(3) << std::setfill('0')
         << archiveIndex << ".vpk";

  return fs::Disk::openFile(
           m_filePath.parent_path() / std::filesystem::path(stream.str()))
         | kdl::and_then(
           [this,
            archiveIndex](std::shared_ptr<CFile> file) -> Result<std::shared_ptr<CFile>> {
             m_state->subArchives.resize(archiveIndex + 1);
             m_state->subArchives[archiveIndex] = file;
             return file;
           });
}

} // namespace tb::fs
