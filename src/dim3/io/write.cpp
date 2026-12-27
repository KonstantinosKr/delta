/*
 * write.cpp
 *
 *  Created on: 20 Oct 2022
 *      Author: konstantinos
 *
 * The two model-specific writers below do nothing but turn a model into a
 * FrameStaging; emission is shared in core/io/FrameStaging.cpp.
 *
 * writeParticleGeometryToVTK    bodies and their meshes
 * writeSpaceDecompositionToVTK  the subdomain boxes as wireframe
 */

#include "write.h"

#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>

namespace {

bool isDirectory(const std::string& path)
{
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

/* The CLI points --out at a possibly deep path; frames must land there even
 * when the directory does not exist yet. */
void ensureDirectoryRecursive(const std::string& path)
{
  std::string dir = path;
  while (dir.size() > 1 && dir[dir.size() - 1] == '/')
    dir.erase(dir.size() - 1);
  if (dir.empty() || dir == "." || dir == "/") return;
  std::string current;
  std::size_t i = 0;
  if (dir[0] == '/') { current = "/"; i = 1; }
  while (i < dir.size())
  {
    const std::size_t next = dir.find('/', i);
    const std::string part =
        dir.substr(i, next == std::string::npos ? std::string::npos : next - i);
    if (!part.empty())
    {
      if (!current.empty() && current != "/") current += "/";
      current += part;
      if (!isDirectory(current))
      {
        if (::mkdir(current.c_str(), 0777) != 0 && !isDirectory(current))
          throw std::runtime_error("writeParticleGeometryToVTK: cannot create directory '" +
                                   current + "'");
      }
    }
    if (next == std::string::npos) break;
    i = next + 1;
  }
}

}  // namespace



void delta::core::io::writeParticleGeometryToVTK(
    std::string                                     path,
    int                                             step,
    std::vector<delta::core::data::ParticleRecord>& geometries,
    double                                          timeScale) {


  FrameStaging buffer;
  buffer.pointFields.push_back({"velocity", 3, false, {}});
  buffer.pointFields.push_back({"radius", 1, false, {}});
  buffer.pointFields.push_back({"epsilon", 1, false, {}});
  /* Point-level body id lets tools (UI calibration inspector) map a point back
   * to the owning body; spheres have one point, meshes one per vertex. */
  buffer.pointFields.push_back({"body_id", 1, true, {}});
  buffer.cellFields.push_back({"global_id", 1, true, {}});
  buffer.cellFields.push_back({"material", 1, true, {}});

  std::vector<double>& velocity = buffer.pointFields[0].data;
  std::vector<double>& radius = buffer.pointFields[1].data;
  std::vector<double>& epsilon = buffer.pointFields[2].data;
  std::vector<double>& bodyId = buffer.pointFields[3].data;
  std::vector<double>& globalId = buffer.cellFields[0].data;
  std::vector<double>& material = buffer.cellFields[1].data;

  long long offset = 0;

  for (auto& geometry : geometries) {
    const int   numberOfTriangles = geometry.getNumberOfTriangles();
    const iREAL rad = geometry.getRad();
    const iREAL eps = geometry.getEpsilon();

    auto addVertex = [&](iREAL x, iREAL y, iREAL z) {
      buffer.points.push_back({{x, y, z}});
      velocity.push_back(geometry._linearVelocity[0]);
      velocity.push_back(geometry._linearVelocity[1]);
      velocity.push_back(geometry._linearVelocity[2]);
      radius.push_back(rad);
      epsilon.push_back(eps);
      bodyId.push_back(geometry.getGlobalParticleID());
    };

    if (numberOfTriangles == 0) {
      //Non-mesh particle (sphere): keep a point so glyph rendering still works.
      addVertex(geometry._centre[0], geometry._centre[1], geometry._centre[2]);
      ++offset;
      continue;
    }

    const int numberOfVertices = numberOfTriangles * 3;
    for (int v = 0; v < numberOfVertices; ++v) {
      addVertex(geometry._xCoordinates[v],
                geometry._yCoordinates[v],
                geometry._zCoordinates[v]);
    }

    for (int t = 0; t < numberOfTriangles; ++t) {
      buffer.cells.push_back({VTU_TRIANGLE,
                              {offset + t * 3 + 0,
                               offset + t * 3 + 1,
                               offset + t * 3 + 2}});
      globalId.push_back(geometry.getGlobalParticleID());
      material.push_back(int(geometry.getMaterial()));
    }

    offset += numberOfVertices;
  }

  buffer.activeScalars = "radius";
  ensureDirectoryRecursive(path);
  writeVTU(path, "geometry", step, buffer, timeScale);
}

void delta::core::io::writeSpaceDecompositionToVTK(
    std::string 						path,
    int 								step,
    std::vector<std::array<iREAL, 6>> 	boundary)
{
  FrameStaging buffer;
  buffer.pointFields.push_back({"vector123", 3, false, {}});
  std::vector<double>& normals = buffer.pointFields[0].data;

  // The twelve edges of a box, in the point order pushed below.
  static const int edges[12][2] = {
      {0, 1}, {0, 3}, {0, 6}, {1, 2}, {1, 7}, {2, 3},
      {3, 5}, {6, 7}, {6, 5}, {4, 2}, {4, 7}, {4, 5}};

  for (const auto& value : boundary) {
    const iREAL lo[3] = {value[0], value[1], value[2]};
    const iREAL hi[3] = {value[3], value[4], value[5]};

    const double corners[8][3] = {
        {lo[0], lo[1], lo[2]},  //0: A
        {lo[0], hi[1], lo[2]},  //1: B
        {lo[0], hi[1], hi[2]},  //2: E
        {lo[0], lo[1], hi[2]},  //3: F
        {hi[0], hi[1], hi[2]},  //4: H
        {hi[0], lo[1], hi[2]},  //5: G
        {hi[0], lo[1], lo[2]},  //6: D
        {hi[0], hi[1], lo[2]}}; //7: C

    // Points, and therefore cell ids, accumulate across boxes; each box's ids
    // are offset by the running point count.
    const long long base = static_cast<long long>(buffer.points.size());

    for (int c = 0; c < 8; ++c) {
      buffer.points.push_back({{corners[c][0], corners[c][1], corners[c][2]}});
      normals.push_back(-1.0);
      normals.push_back(0.0);
      normals.push_back(0.0);
    }

    for (int e = 0; e < 12; ++e)
      buffer.cells.push_back({VTU_LINE, {base + edges[e][0], base + edges[e][1]}});
  }

  buffer.activeVectors = "vector123";
  writeVTU(path, "grid", step, buffer);
}
