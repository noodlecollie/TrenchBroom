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

#include "mdl/LoadSourceEngineMdlModel.h"

#include "fs/FileSystem.h"
#include "gl/IndexRangeMap.h"
#include "gl/IndexRangeMapBuilder.h"

#include "kd/path_utils.h"

#include <mdlparser/mdlparser.hpp>

/**
 * I'm learning things as I go along. This is a reference for what I've found out so far.
 *
 * There are three different files required for loading a model:
 *
 * 1. MDL
 *    https://developer.valvesoftware.com/wiki/MDL
 *    [source-parsers: packages\mdlparser\mdl.hpp]
 *    The main model file, which describes the general structure of the model, and
 *    its attributes.
 * 2. VTX
 *    https://developer.valvesoftware.com/wiki/VTX
 *    [source-parsers: packages\mdlparser\vtx.hpp]
 *    Holds information about materials, skins and triangles in a hardware-optimised
 *    format. For example, .dx90.vtx files hold vertex information optimised for
 *    drawing using DirectX 9 APIs. The VTX file makes reference to data stored in
 *    the VVD file (see below).
 * 3. VVD
 *    https://developer.valvesoftware.com/wiki/VVD
 *    [source-parsers: packages\mdlparser\vvd.hpp]
 *    Holds the actual vertex data, such as bone weights, positions, normals and
 *    texture co-ordinates. This data is flat, meaning that blocks of data are
 *    laid out in the file one after another. The VTX file contains the information
 *    about how to index into the VVD - for example, where in the file the data for
 *    each vertex strip lives, and how many vertices are in the strip.
 *
 * The MDL format was presumably designed so that the raw vertex data could be kept
 * independent of the most optimal way in which to draw it on different platforms.
 *
 * A breakdown of all the different components that make up an MDL file:
 *
 * - Body part (or body group): one particular element of the MDL, which will be
 *   rendered as one particular model from a list of possible models (with support
 *   for an "empty" model that renders nothing). If you consider a character with a
 *   toggleable hat, this character will have two body parts: one is the slot for
 *   the character model itself, and one is the slot for the hat. Each body part has
 *   a list of two model references. In the first case, the models are "the
 *   character model" and "the hat model", and in the second case, the models are
 *   "the character model" and "empty" (so that the hat is not drawn).
 * - Model: A logical grouping of meshes. This name is mildly confusing because the
 *   overall MDL is often also referred to as "a model", but in this instance, the
 *   "component" model is simply a list of meshes that will be drawn together.
 * - Model LOD: a variation of a model as above, typically designed to have a
 *   particular level of geometric detail. Different model LODs are rendered
 *   depending on how close the model is to the camera: a model further away can
 *   get away with having fewer details, and therefore needing fewer triangles to
 *   be drawn.
 * - Mesh: a collection of 3D primitives with a common material, and a common set of
 *   vertices and indices.
 * - Stip group: a collection of render primitives (in practice, triangle lists
 *   or triangle strips) which share a common set of vertices and indices.
 * - Strip: a chain of triangles referring to a specific set of vertices and indices.
 *   Each strip can be rendered using a single draw call.
 * - Skin family: One set of materials to use on the model. Each "skin" index in
 *   Hammer maps to one of these. For example, for team-coloured models in TF2,
 *   skin family 0 is RED, and skin family 1 is BLU. Each skin family is comprised
 *   of a list of materials, which are referred to by meshes.
 *
 * Although AI-generated, this page has a good description of how the internals of
 * an MDL work together:
 * https://github.com/m8appz-dotcom/visual-development-toolkit/blob/main/plugins/game-modding-toolkit/knowledge/techniques/reading-source-engine-models-and-animations.md
 *
 * TrenchBroom's model architecture is a little confusing to me, but this is what I
 * understand it to be:
 *
 * - EntityModelFrame: a possible "pose" for a model. Each frame is just comprised
 *   of static, textured triangles at its basic level. It does not need to animate.
 * - EntityModelSurface: one part of a model, which defines a list of vertices and
 *   indices to use for each of the model's frames. When drawing a model in a pose,
 *   all surfaces are queried for the vertices they provide for the selected frame,
 *   and each set is drawn in turn.
 * - EntityModelData: Ties together frames and surfaces.
 * - Skin: one particular set of materials to use for a model. This doesn't have
 *   a corresponding class, but an EntityModelSurface allows a list of materials
 *   to be provided to act as skins, and these are stored internally as a
 *   gl::MaterialCollection.
 *
 * TrenchBroom allows the FGD to specify a model, skin and frame to use for an entity.
 * It should be good enough to map each "TB frame" to the first frame of each of the
 * MDL's animations; static props don't animate anyway, and dynamic props don't
 * need to animate in the editor at this stage. The first body group and highest LOD
 * can be used by default, though we may need to extend this in future.
 *
 * The loading process should therefore boil down to this:
 *
 * 1. Create one EntityModelFrame per MDL animation.
 * 2. Create one EntityModelSurface per MDL mesh. Meshes assume one common material,
 *    and model surfaces allow one skin from their skins list to be selected, so
 *    these appear to map onto each other well.
 * 3. For each MDL animation, compute the bone transforms for the first frame of the
 *    animation.
 * 4. For each frame in each model surface, compute the vertex positions based on the
 *    bone transforms in step 3, and provide those vertices to the surface for that
 *    frame. The vertices are taken from the first body group in the MDL, and each
 *    model's highest LOD.
 * 5. For each of the MDL's skin families, determine which textures need to be loaded.
 *    Set the appropriate texture in the appropriate slot for each model surface.
 */

namespace tb::mdl
{
// Taken from mdl.cpp so that we don't have to parse the entire MDL to check the header.
static constexpr int32_t FILE_ID = u'I' + (u'D' << 8u) + (u'S' << 16u) + (u'T' << 24u);

// As per https://fileformats.org/3d/game-model/mdlsource/
static constexpr int32_t MDL_VERSION_MIN = 46;
static constexpr int32_t MDL_VERSION_MAX = 48;

// TODO: Get animations to work. Some models are created in the floor plane, and
// it's the idle animation that actually orients them correctly. Without being
// able to read and apply animations, some of the models (eg. the level 3 sentry)
// will be oriented wrong. Remove this definition once this process is complete.
#define DRAW_IN_REF_POSE

class MdlLoader
{
public:
  MdlLoader(std::filesystem::path path, fs::Reader reader, const fs::FileSystem& fs)
    : m_path(std::move(path))
  {
    m_mdlFile = loadMdlComponent<MdlParser::Mdl>(reader);

    // On Valve developer wiki (https://developer.valvesoftware.com/wiki/VTX):
    //
    //   As of the 23 November 2026 update, Team Fortress 2 always loads
    //   .dx90.vtx regardless of dxlevel, as .sw.vtx and .dx80.vtx files
    //   have been removed from the VPKs to save space.
    //
    // For now, we only look for .dx90.vtx files. If support for games other
    // than TF2 is required in future then it's possible this could need to
    // change, but only if .dx90.vtx files aren't present in certain cases.
    m_vtxData = loadMdlComponent<MdlParser::Vtx>(
      fs, kdl::path_replace_extension(m_path, ".dx90.vtx"), m_mdlFile->getChecksum());

    m_vvdData = loadMdlComponent<MdlParser::Vvd>(
      fs, kdl::path_replace_extension(m_path, ".vvd"), m_mdlFile->getChecksum());
  }

  EntityModelData createEntityModelData() const
  {
    // Seems the source-parsers don't currently support exposing the animations.
    // We'll need to PR to fix this later. For now, we just treat the model as
    // having one frame (the reference pose).
    // The process here is:
    // 1. Compute all bone transforms (to transform each vertex from its original
    //    position into the position defined by the bone's pose).
    // 2. For each mesh in the MDL, compute its skinned vertices by transforming
    //    them according to the bones.
    // 3. Compute the bounding box for the entire set of skinned vertices.
    // 4. Create an EntityModelFrame that uses the computed bounds.
    // 5. For each primitive strip in each mesh, generate a list of triangles.
    //    Each triangle is a trio of EntityModelVertex items, which combines
    //    the skinned vertex position with a texture co-ordinate.
    // 6. For each triangle list, use a gl::IndexRangeMapBuilder to convert it
    //    into an optimised list of vertices and indices.
    // 7. For each mesh, create an EntityModelSurface that uses the vertices and
    //    indices.

#ifdef DRAW_IN_REF_POSE
    auto [verts, frameBounds] = getAllReferenceVertices();
#else
    std::vector<vm::mat4x4f> boneTransforms = computeBoneTransforms();
    auto [skinnedVerts, frameBounds] = getAllSkinnedVertices(boneTransforms);
#endif


    EntityModelData data{PitchType::MdlInverted, Orientation::Oriented};
    EntityModelFrame& refFrame = data.addFrame("reference", frameBounds);

#ifdef DRAW_IN_REF_POSE
    createSurfacesForMeshes(verts, data, refFrame);
#else
    createSurfacesForMeshes(skinnedVerts, data, refFrame);
#endif

    return data;
  }

private:
  struct MeshCallbackData
  {
    size_t bodyPartIndex;
    const MdlParser::Mdl::BodyPart& mdlBodyPart;
    const MdlParser::Vtx::BodyPart& vtxBodyPart;

    const MdlParser::Mdl::Model& mdlModel;
    const MdlParser::Vtx::Model& vtxModel;
    const MdlParser::Vtx::ModelLod& vtxLod;

    size_t meshIndex;
    const MdlParser::Mdl::Mesh& mdlMesh;
    const MdlParser::Vtx::Mesh& vtxMesh;
  };

  std::vector<vm::mat4x4f> computeBoneTransforms() const
  {
    // First is the transform, second is its parent.
    using MatEntry = std::pair<vm::mat4x4f, int32_t>;

    std::vector<MatEntry> flatTransforms =
      m_mdlFile->getBones()
      | std::views::transform([](const MdlParser::Mdl::Bone& bone) -> MatEntry {
          return {convertBoneTransform(bone.poseToBone), bone.parent};
        })
      | kdl::ranges::to<std::vector>();

    for (size_t index = 0; index < flatTransforms.size(); ++index)
    {
      computeHierarchicalBoneTransform(flatTransforms, index);
    }

    return std::move(flatTransforms)
           | std::views::transform(
             [](auto&& entry) -> vm::mat4x4f { return entry.first; })
           | kdl::ranges::to<std::vector>();
  }

  // For each item, item.first is the transform, item.second is its parent.
  // TODO: The MDL format guarantees parents before children,
  // so the hierarchy computation is not quite as complicated as this.
  static const vm::mat4x4f& computeHierarchicalBoneTransform(
    std::vector<std::pair<vm::mat4x4f, int32_t>>& flatTransforms, size_t index)
  {
    auto& entry = flatTransforms[index];

    if (entry.second >= 0)
    {
      // Bone has a parent, so we need to combine the transforms.

      if (static_cast<size_t>(entry.second) >= flatTransforms.size())
      {
        throw std::runtime_error("Encountered bone transform with invalid parent");
      }

      const size_t parentIndex = static_cast<size_t>(entry.second);

      // First of all, reset the parent index to take the transform out of the hierarchy.
      // We *should* never have a cycle in the hierarchy, but doing this now ensures
      // that if we do, we don't recurse forever.
      entry.second = -1;

      // Combine the transforms.
      entry.first =
        entry.first * computeHierarchicalBoneTransform(flatTransforms, parentIndex);
    }

    return entry.first;
  };

  std::pair<std::vector<EntityModelVertex>, vm::bbox3f> getAllSkinnedVertices(
    const std::vector<vm::mat4x4f>& boneTransforms) const
  {
    const std::vector<MdlParser::Structs::Vvd::Vertex>& vvdVerts =
      m_vvdData->getVertices();

    std::vector<EntityModelVertex> skinnedVerts{vvdVerts.size()};

    // This is a std::optional so that we don't automatically
    // assume that the default bounds of (0,0,0) will be included
    // (the vertices may not actually encompass the origin).
    std::optional<vm::bbox3f> bounds;

    // TODO: std::range pipeline transformation
    for (size_t vIndex = 0; vIndex < vvdVerts.size(); ++vIndex)
    {
      const MdlParser::Structs::Vvd::Vertex& vvdVertex = vvdVerts[vIndex];

      vm::vec3f pos{vvdVertex.pos.x, vvdVertex.pos.y, vvdVertex.pos.z};

      // TODO: Proper weighting. For quick testing, just transform based on the parent
      // bone.
      const int8_t parentBone = vvdVertex.boneWeights.bone[0];

      if (parentBone >= 0 && static_cast<size_t>(parentBone) < boneTransforms.size())
      {
        pos = boneTransforms[static_cast<size_t>(parentBone)] * pos;
      }

      if (bounds.has_value())
      {
        bounds = vm::merge(*bounds, pos);
      }
      else
      {
        bounds = vm::bbox3f(pos);
      }

      skinnedVerts[vIndex] = EntityModelVertex(
        std::move(pos), vm::vec2f{vvdVertex.texCoord.x, vvdVertex.texCoord.y});
    }

    return {skinnedVerts, bounds.value_or(vm::bbox3f{})};
  }

#ifdef DRAW_IN_REF_POSE
  std::pair<std::vector<EntityModelVertex>, vm::bbox3f> getAllReferenceVertices() const
  {
    const std::vector<MdlParser::Structs::Vvd::Vertex>& vvdVerts =
      m_vvdData->getVertices();

    std::vector<EntityModelVertex> verts{vvdVerts.size()};

    // This is a std::optional so that we don't automatically
    // assume that the default bounds of (0,0,0) will be included
    // (the vertices may not actually encompass the origin).
    std::optional<vm::bbox3f> bounds;

    // TODO: std::range pipeline transformation
    for (size_t vIndex = 0; vIndex < vvdVerts.size(); ++vIndex)
    {
      const MdlParser::Structs::Vvd::Vertex& vvdVertex = vvdVerts[vIndex];

      vm::vec3f pos{vvdVertex.pos.x, vvdVertex.pos.y, vvdVertex.pos.z};

      if (bounds.has_value())
      {
        bounds = vm::merge(*bounds, pos);
      }
      else
      {
        bounds = vm::bbox3f(pos);
      }

      verts[vIndex] = EntityModelVertex(
        std::move(pos), vm::vec2f{vvdVertex.texCoord.x, vvdVertex.texCoord.y});
    }

    return {verts, bounds.value_or(vm::bbox3f{})};
  }
#endif

  void createSurfacesForMeshes(
    const std::vector<EntityModelVertex>& skinnedVertices,
    EntityModelData& data,
    EntityModelFrame& refFrame) const
  {
    iterateAllMeshes([&, this](const MeshCallbackData& cbData) {
      createSurfaceForMesh(skinnedVertices, data, refFrame, cbData);
    });
  }

  // The way Source MDLs work is that all the vertices used by a mesh are stored together
  // in a list, and each mesh is comprised of a group of strips which index into this big
  // list at potentially non-sequential locations.
  //
  // In an ideal world, we would just provide TrenchBroom with all of this information.
  // However, it doesn't look like the EntityModelSurface::addMesh() supports this setup:
  // it expects indices to be provided in an IndexRangeMap, and this class only supports
  // referring to vertices in the vertex buffer using a base offset and a count. This
  // means that it isn't possible to create a primitive where the vertices it refers to
  // are non-sequential in the buffer.
  //
  // Because of this, we can't reliably translate the mesh's entire vertex list
  // one-to-one. We may need to duplicate some vertices so that primitives can refer to
  // them sequentially. This is annoying, but perhaps it can be improved in future.
  void createSurfaceForMesh(
    const std::vector<EntityModelVertex>& skinnedVertices,
    EntityModelData& data,
    EntityModelFrame& refFrame,
    const MeshCallbackData& cbData) const
  {
    if (
      cbData.mdlMesh.vertexOffset < 0
      || static_cast<size_t>(cbData.mdlMesh.vertexOffset) >= skinnedVertices.size())
    {
      throw std::runtime_error("Encountered mesh with invalid vertex offset");
    }

    if (
      cbData.mdlMesh.vertexCount < 0
      || static_cast<size_t>(cbData.mdlMesh.vertexOffset)
             + static_cast<size_t>(cbData.mdlMesh.vertexCount)
           > skinnedVertices.size())
    {
      throw std::runtime_error("Encountered mesh with invalid vertex count");
    }

    const size_t meshVertexOffset = static_cast<size_t>(cbData.mdlMesh.vertexOffset);

    // We will parse the indices used by the mesh. To do this, we want to count
    // the number of primitives so that we minimise vector reallocations.
    gl::IndexRangeMap::Size indexRangeMapSize;

    // Re-count the vertices, since we may need to duplicate some of them (see this
    // function's comment).
    size_t totalMeshVertices = 0;

    // Firstly, check every strip in the mesh, validate it, and count the primitives it
    // uses.
    for (const MdlParser::Vtx::StripGroup& group : cbData.vtxMesh.stripGroups)
    {
      for (const MdlParser::Vtx::Strip& strip : group.strips)
      {
        bool isTriStrip = false;

        if (strip.flags == MdlParser::Enums::Vtx::StripFlags::IS_TRISTRIP)
        {
          isTriStrip = true;
        }
        else if (strip.flags != MdlParser::Enums::Vtx::StripFlags::IS_TRILIST)
        {
          throw std::runtime_error("Unexpected strip flags");
        }

        if (strip.indicesOffset < 0)
        {
          throw std::runtime_error("Invalid strip indices offset");
        }

        if (strip.indicesCount < 0)
        {
          throw std::runtime_error("Invalid strip indices count");
        }

        if (!isTriStrip && strip.indicesCount % 3 != 0)
        {
          throw std::runtime_error(
            "Triangle list had number of indices that was not a multiple of 3");
        }

        // According to buildFrame() in lib/TbMdlLib/src/LoadDkmModel.cpp,
        // this counts *primitives*, not *indices*, so it only needs a count of 1 per
        // strip that we encounter.
        indexRangeMapSize.inc(
          isTriStrip ? gl::PrimType::TriangleStrip : gl::PrimType::Triangles);

        totalMeshVertices += static_cast<size_t>(strip.indicesCount);
      }
    }

    // Now that we know the number of primitives we need, we can create a builder.
    gl::IndexRangeMapBuilder<EntityModelVertex::Type> builder{
      totalMeshVertices, indexRangeMapSize};

    // Go through each strip again and collect the vertices.
    for (const MdlParser::Vtx::StripGroup& group : cbData.vtxMesh.stripGroups)
    {
      for (const MdlParser::Vtx::Strip& strip : group.strips)
      {
        // Already validated this is a correct assumption
        const bool isTriStrip =
          strip.flags == MdlParser::Enums::Vtx::StripFlags::IS_TRISTRIP;

        const size_t sgIndexBegin = static_cast<size_t>(strip.indicesOffset);
        const size_t sgIndexCount = static_cast<size_t>(strip.indicesCount);

        // Duplicate the vertices that this strip refers to.
        std::vector<EntityModelVertex> stripVertices;
        stripVertices.reserve(sgIndexCount);

        for (size_t i = 0; i < sgIndexCount; ++i)
        {
          // Each strip indexes into the strip group, so we need to resolve this
          // indirection.
          const uint16_t vIndex = group.indices[sgIndexBegin + i];

          // Then we can get the Vtx::Vertex and find out which mesh vertex it refers to.
          const MdlParser::Structs::Vtx::Vertex& vertex =
            group.vertices[static_cast<size_t>(vIndex)];
          const size_t vertexIdInMesh = static_cast<size_t>(vertex.origMeshVertId);
          const size_t vertexIndexInVvd = meshVertexOffset + vertexIdInMesh;

          if (vertexIndexInVvd >= skinnedVertices.size())
          {
            throw std::runtime_error("Encountered out-of-range vertex index");
          }

          stripVertices.push_back(skinnedVertices[meshVertexOffset + vertexIdInMesh]);
        }

        if (isTriStrip)
        {
          builder.addTriangleStrip(stripVertices);
        }
        else
        {
          builder.addTriangles(stripVertices);
        }
      }
    }

    // Now we can create a surface for this mesh.
    // There is only frame for now, but this should be updated in future.
    EntityModelSurface& surface = data.addSurface(
      fmt::format("bodypart{}_mesh{}", cbData.bodyPartIndex, cbData.meshIndex), 1);

    // Assign the vertices and indices to the frame.
    surface.addMesh(
      refFrame, std::move(builder.vertices()), std::move(builder.indices()));
  }

  template <typename Func>
  void iterateAllMeshes(const Func& callback) const
  {
    size_t bodyPartIndex = 0;

    MdlParser::Accessors::iterateBodyParts(
      *m_mdlFile,
      *m_vtxData,
      [&](
        const MdlParser::Mdl::BodyPart& mdlBodyPart,
        const MdlParser::Vtx::BodyPart& vtxBodyPart) {
        if (mdlBodyPart.models.size() != vtxBodyPart.models.size())
        {
          throw std::runtime_error("MDL and VTX body part counts did not match");
        }

        if (mdlBodyPart.models.empty())
        {
          throw std::runtime_error("No body parts present in MDL");
        }

        // Use only the first body part configuration for now.
        const MdlParser::Mdl::Model& mdlModel = mdlBodyPart.models[0];
        const MdlParser::Vtx::Model& vtxModel = vtxBodyPart.models[0];

        // Use only the highest LOD for now.
        const MdlParser::Vtx::ModelLod& vtxLod = vtxModel.levelOfDetails[0];

        size_t meshIndex = 0;

        MdlParser::Accessors::iterateMeshes(
          mdlModel,
          vtxLod,
          [&](const MdlParser::Mdl::Mesh& mdlMesh, const MdlParser::Vtx::Mesh& vtxMesh) {
            callback(
              MeshCallbackData{
                .bodyPartIndex = bodyPartIndex,
                .mdlBodyPart = mdlBodyPart,
                .vtxBodyPart = vtxBodyPart,
                .mdlModel = mdlModel,
                .vtxModel = vtxModel,
                .vtxLod = vtxLod,
                .meshIndex = meshIndex,
                .mdlMesh = mdlMesh,
                .vtxMesh = vtxMesh,
              });

            ++meshIndex;
          });

        ++bodyPartIndex;
      });
  }

  template <typename T>
  std::unique_ptr<const T> loadMdlComponent(
    fs::Reader reader, const std::optional<int32_t>& checksum = std::nullopt)
  {
    std::vector<std::byte> mdlData(reader.size());
    reader.read(reinterpret_cast<unsigned char*>(mdlData.data()), mdlData.size());
    std::span<const std::byte> span(mdlData);
    return std::make_unique<T>(span, checksum);
  }

  template <typename T>
  std::unique_ptr<const T> loadMdlComponent(
    const fs::FileSystem& fs,
    std::filesystem::path path,
    const std::optional<int32_t>& checksum = std::nullopt)
  {
    return fs.openFile(path)
      .and_then(
        [this,
         &checksum](std::shared_ptr<fs::File> file) -> Result<std::unique_ptr<const T>> {
          return loadMdlComponent<T>(file->reader(), checksum);
        })
      .if_error([](const tb::Error& error) { throw std::runtime_error(error.msg); })
      .value();
  }

  // A bone transform has three columns and four rows, but TB
  // doesn't support 3x4 matrices, so we construct a 4x4 one instead.
  static vm::mat4x4f convertBoneTransform(const MdlParser::Structs::Matrix3x4& transform)
  {
    const auto& col0 = transform.m[0];
    const auto& col1 = transform.m[1];
    const auto& col2 = transform.m[2];

    return {
      col0[0],
      col0[1],
      col0[2],
      col0[3],

      col1[0],
      col1[1],
      col1[2],
      col1[3],

      col2[0],
      col2[1],
      col2[2],
      col2[3],

      0.0f,
      0.0f,
      0.0f,
      1.0f,
    };
  }

  std::filesystem::path m_path;
  std::unique_ptr<const MdlParser::Mdl> m_mdlFile;
  std::unique_ptr<const MdlParser::Vtx> m_vtxData;
  std::unique_ptr<const MdlParser::Vvd> m_vvdData;
};

bool canLoadSourceEngineMdlModel(const std::filesystem::path& path, fs::Reader reader)
{
  if (!kdl::path_has_extension(kdl::path_to_lower(path), ".mdl"))
  {
    return false;
  }

  const int32_t ident = reader.readInt<int32_t>();

  if (ident != FILE_ID)
  {
    return false;
  }

  const int32_t version = reader.readInt<int32_t>();

  if (version < MDL_VERSION_MIN || version > MDL_VERSION_MAX)
  {
    return false;
  }

  return true;
}

Result<EntityModelData> loadSourceEngineMdlModel(
  const std::filesystem::path& path, fs::Reader reader, const fs::FileSystem& fs, Logger&)
{
  try
  {
    MdlLoader loader(path, reader, fs);
    return loader.createEntityModelData();
  }
  catch (const std::exception& ex)
  {
    return Error{fmt::format("Error reading {}: {}", path.string(), ex.what())};
  }
}

} // namespace tb::mdl
