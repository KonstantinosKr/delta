/*
 The MIT License (MIT)

 Copyright (c) 2022 Konstantinos Krestenitis

 Permission is hereby granted, free of charge, to any person obtaining a copy
 of this software and associated documentation files (the "Software"), to deal
 in the Software without restriction, including without limitation the rights
 to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 copies of the Software, and to permit persons to whom the Software is
 furnished to do so, subject to the following conditions:

 The above copyright notice and this permission notice shall be included in all
 copies or substantial portions of the Software.

 THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 SOFTWARE.
 */

/*
 * Checks that the 2D writer emits real filled cells (a tessellated disk and
 * actual triangles), the per-particle fields, and a ParaView time-series
 * collection that orders frames by step.
 *
 * Run: ctest --test-dir build  (or ./build/delta_dem2d_viz_test)
 */

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "dim2/Dem2D.h"
#include "dim2/Dem2DWrite.h"

using namespace delta::dem2d;

/* assert() is compiled out under -DNDEBUG (the default Release build); CHECK
 * always runs and fails the test with a nonzero exit status. */
#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      return 1;                                                            \
    }                                                                      \
  } while (0)

namespace {

  std::string slurp(const std::string& file)
  {
    std::ifstream in(file.c_str());
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
  }

  /* Value of an XML attribute, e.g. attr(xml, "NumberOfCells=\"") . Returns
   * -1 if the attribute is missing, which CHECK then rejects. */
  int attr(const std::string& xml, const std::string& tag)
  {
    std::size_t pos = xml.find(tag);
    if (pos == std::string::npos) {
      std::fprintf(stderr, "dem2d_viz_test: attribute '%s' missing\n",
                   tag.c_str());
      return -1;
    }
    return std::atoi(xml.c_str() + pos + tag.size());
  }

  int count(const std::string& haystack, const std::string& needle)
  {
    int n = 0;
    for (std::size_t pos = haystack.find(needle); pos != std::string::npos;
         pos = haystack.find(needle, pos + needle.size()))
      ++n;
    return n;
  }

}  // namespace

int main()
{
  const std::string dir = "dem2dviz/";
  if (std::system(("rm -rf " + dir + " && mkdir -p " + dir).c_str()) != 0) {
    std::fprintf(stderr, "dem2d_viz_test: cannot prepare '%s'\n", dir.c_str());
    return 1;
  }

  /* one disk, one triangle, and a wall built from two triangles */
  const int segments = 24;

  std::vector<Particle2D> ps;
  ps.push_back(makeCircle(0, Vec2(1.0, 2.0), 0.5, 1000.0, 0.3));

  std::array<Vec2, 3> tri = { Vec2(3.0, 3.0), Vec2(4.0, 3.0), Vec2(3.5, 4.0) };
  ps.push_back(makeTriangle(1, tri, 1000.0, 0.3));

  std::array<Vec2, 3> w0 = { Vec2(0.0, 0.0), Vec2(10.0, 0.0), Vec2(10.0, 0.5) };
  std::array<Vec2, 3> w1 = { Vec2(0.0, 0.0), Vec2(10.0, 0.5), Vec2(0.0, 0.5) };
  Particle2D wallA = makeTriangle(2, w0, 1000.0, 0.0);
  Particle2D wallB = makeTriangle(3, w1, 1000.0, 0.0);
  makeStatic(wallA);
  makeStatic(wallB);
  ps.push_back(wallA);
  ps.push_back(wallB);

  Engine2D engine(ps);
  writeDem2DToVTK(dir, 0, engine.particles());
  engine.step(1e-3);
  writeDem2DToVTK(dir, 1, engine.particles());

  const std::string vtu = slurp(dir + "dem2d_0.vtu");
  CHECK(!vtu.empty());
  CHECK(vtu.find("<VTKFile") != std::string::npos);

  /* every particle is one cell: the disk is a filled polygon, not a point */
  const int cells = attr(vtu, "NumberOfCells=\"");
  const int points = attr(vtu, "NumberOfPoints=\"");
  CHECK(cells == 4);
  /* 24 ring points for the disk, 3 per triangle */
  CHECK(points == segments + 3 * 3);

  CHECK(vtu.find("Name=\"velocity\"") != std::string::npos);
  CHECK(vtu.find("Name=\"radius\"") != std::string::npos);
  CHECK(vtu.find("Name=\"global_id\"") != std::string::npos);
  CHECK(vtu.find("Name=\"shape\"") != std::string::npos);
  CHECK(vtu.find("Name=\"angular_velocity\"") != std::string::npos);
  CHECK(vtu.find("Name=\"obstacle\"") != std::string::npos);

  const std::string pvd = slurp(dir + "dem2d.pvd");
  const int frames = count(pvd, "<DataSet");
  CHECK(frames == 2);
  CHECK(pvd.find("dem2d_0.vtu") != std::string::npos);
  CHECK(pvd.find("dem2d_1.vtu") != std::string::npos);
  CHECK(pvd.find("dem2d_0.vtu") < pvd.find("dem2d_1.vtu"));

  std::printf("dem2d_viz_test OK: %d cells, %d points, %d frames\n",
              cells, points, frames);
  return 0;
}
