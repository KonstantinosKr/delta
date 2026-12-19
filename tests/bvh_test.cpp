/*
 * Static AABB BVH tests: triangle soup BVH query and pair traversal must match
 * brute-force triangle-AABB overlap exactly (no false negatives, no duplicates),
 * and the static obstacle index must return the exact superset of obstacle
 * triangles whose AABB overlaps a sphere's AABB.
 *
 * Wired as delta_bvh_test (ctest name: bvh). CHECK() is used because Release
 * builds define -DNDEBUG.
 */

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

#include "dim3/contact/detection/obstacle_bvh.h"
#include "dim3/contact/detection/tri_bvh.h"

using delta::contact::detection::BvhAabb;
using delta::contact::detection::ObstacleBvh;
using delta::contact::detection::TriBvh;
using delta::contact::detection::TriPair;
using delta::contact::detection::bvhAabbOverlap;
using delta::contact::detection::bvhSphereAabb;

static int failures = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);              \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

struct Soup
{
  std::vector<iREAL> x, y, z;
  int triangles() const { return static_cast<int>(x.size() / 3); }
};

static void addTri(Soup& s,
                   iREAL ax, iREAL ay, iREAL az,
                   iREAL bx, iREAL by, iREAL bz,
                   iREAL cx, iREAL cy, iREAL cz)
{
  s.x.push_back(ax); s.y.push_back(ay); s.z.push_back(az);
  s.x.push_back(bx); s.y.push_back(by); s.z.push_back(bz);
  s.x.push_back(cx); s.y.push_back(cy); s.z.push_back(cz);
}

static Soup randomSoup(std::mt19937& rng, int numTriangles, iREAL extent)
{
  std::uniform_real_distribution<iREAL> dist(-extent, extent);
  Soup s;
  for (int t = 0; t < numTriangles; ++t)
  {
    const iREAL ax = dist(rng), ay = dist(rng), az = dist(rng);
    if (t % 19 == 0)
    {
      /* degenerate: point triangle */
      addTri(s, ax, ay, az, ax, ay, az, ax, ay, az);
    }
    else if (t % 23 == 0)
    {
      /* degenerate: collinear triangle */
      addTri(s, ax, ay, az, ax + 1, ay - 2, az + 3,
             ax - 1, ay + 2, az - 3);
    }
    else
    {
      addTri(s, ax, ay, az, dist(rng), dist(rng), dist(rng),
             dist(rng), dist(rng), dist(rng));
    }
  }
  return s;
}

static BvhAabb triAabb(const Soup& s, int t)
{
  const int p = 3 * t;
  BvhAabb b;
  b.lo[0] = b.hi[0] = s.x[p];
  b.lo[1] = b.hi[1] = s.y[p];
  b.lo[2] = b.hi[2] = s.z[p];
  for (int v = 1; v < 3; ++v)
  {
    const iREAL vx = s.x[p + v], vy = s.y[p + v], vz = s.z[p + v];
    if (vx < b.lo[0]) b.lo[0] = vx;
    if (vx > b.hi[0]) b.hi[0] = vx;
    if (vy < b.lo[1]) b.lo[1] = vy;
    if (vy > b.hi[1]) b.hi[1] = vy;
    if (vz < b.lo[2]) b.lo[2] = vz;
    if (vz > b.hi[2]) b.hi[2] = vz;
  }
  return b;
}

static BvhAabb randomBox(std::mt19937& rng, iREAL extent)
{
  std::uniform_real_distribution<iREAL> center(-extent, extent);
  std::uniform_real_distribution<iREAL> half(0.0, extent * 0.4);
  const iREAL c[3] = { center(rng), center(rng), center(rng) };
  return bvhSphereAabb(c, half(rng));
}

static std::vector<int> bruteQueryBox(const Soup& s, const BvhAabb& box)
{
  std::vector<int> out;
  for (int t = 0; t < s.triangles(); ++t)
    if (bvhAabbOverlap(triAabb(s, t), box))
      out.push_back(t);
  return out;
}

/* Checks exact set equality and that `got` contains no duplicates. */
static void checkIntSet(const char* tag, std::vector<int> got,
                        const std::vector<int>& expected)
{
  std::sort(got.begin(), got.end());
  const std::size_t before = got.size();
  got.erase(std::unique(got.begin(), got.end()), got.end());
  if (got.size() != before)
  {
    std::printf("FAIL %s: duplicate triangle indices\n", tag);
    ++failures;
  }
  std::vector<int> want = expected;
  std::sort(want.begin(), want.end());
  if (got != want)
  {
    std::printf("FAIL %s: got %zu expected %zu\n", tag, got.size(), want.size());
    /* report first missing/extra to make failures actionable */
    for (std::size_t i = 0; i < want.size(); ++i)
      if (!std::binary_search(got.begin(), got.end(), want[i]))
      {
        std::printf("  missing %d\n", want[i]);
        break;
      }
    for (std::size_t i = 0; i < got.size(); ++i)
      if (!std::binary_search(want.begin(), want.end(), got[i]))
      {
        std::printf("  unexpected %d\n", got[i]);
        break;
      }
    ++failures;
  }
}

static bool pairLess(const TriPair& p, const TriPair& q)
{
  return p.triangleA < q.triangleA ||
         (p.triangleA == q.triangleA && p.triangleB < q.triangleB);
}

static bool pairEqual(const TriPair& p, const TriPair& q)
{
  return p.triangleA == q.triangleA && p.triangleB == q.triangleB;
}

static std::vector<TriPair> brutePairs(const Soup& a, const Soup& b)
{
  std::vector<BvhAabb> ba(a.triangles()), bb(b.triangles());
  for (int i = 0; i < a.triangles(); ++i) ba[i] = triAabb(a, i);
  for (int j = 0; j < b.triangles(); ++j) bb[j] = triAabb(b, j);
  std::vector<TriPair> out;
  for (int i = 0; i < a.triangles(); ++i)
    for (int j = 0; j < b.triangles(); ++j)
      if (bvhAabbOverlap(ba[i], bb[j]))
      {
        TriPair p;
        p.triangleA = i;
        p.triangleB = j;
        out.push_back(p);
      }
  return out;
}

static void checkPairSet(const char* tag, std::vector<TriPair> got,
                         std::vector<TriPair> want)
{
  std::sort(got.begin(), got.end(), pairLess);
  const std::size_t before = got.size();
  got.erase(std::unique(got.begin(), got.end(), pairEqual), got.end());
  if (got.size() != before)
  {
    std::printf("FAIL %s: duplicate triangle pairs\n", tag);
    ++failures;
  }
  std::sort(want.begin(), want.end(), pairLess);
  if (got.size() != want.size() ||
      !std::equal(got.begin(), got.end(), want.begin(), pairEqual))
  {
    std::printf("FAIL %s: got %zu pairs expected %zu\n", tag, got.size(),
                want.size());
    ++failures;
  }
}

static void testTriQuery()
{
  std::mt19937 rng(12345u);
  const int sizes[] = { 0, 1, 2, 5, 37, 200 };
  for (int si = 0; si < 6; ++si)
  {
    const Soup s = randomSoup(rng, sizes[si], 10.0);
    TriBvh bvh;
    bvh.build(s.x.empty() ? 0 : s.x.data(),
              s.y.empty() ? 0 : s.y.data(),
              s.z.empty() ? 0 : s.z.data(), s.triangles());
    CHECK(bvh.numTriangles() == s.triangles());
    CHECK(bvh.empty() == (s.triangles() == 0));

    for (int q = 0; q < 30; ++q)
    {
      const BvhAabb box = randomBox(rng, 10.0);
      std::vector<int> got;
      bvh.queryAabb(box, got);
      checkIntSet("tri query random box", got, bruteQueryBox(s, box));
    }

    /* whole soup box includes every triangle */
    BvhAabb all;
    for (int d = 0; d < 3; ++d) { all.lo[d] = -11.0; all.hi[d] = 11.0; }
    std::vector<int> gotAll;
    bvh.queryAabb(all, gotAll);
    checkIntSet("tri query all", gotAll, bruteQueryBox(s, all));

    /* far away box matches nothing */
    const iREAL farCenter[3] = { 1000.0, -1000.0, 1000.0 };
    const BvhAabb farBox = bvhSphereAabb(farCenter, 0.5);
    std::vector<int> gotFar;
    bvh.queryAabb(farBox, gotFar);
    checkIntSet("tri query far", gotFar, bruteQueryBox(s, farBox));

    /* boundary touch: box exactly equal to first triangle's AABB */
    if (s.triangles() > 0)
    {
      const BvhAabb exact = triAabb(s, 0);
      std::vector<int> gotExact;
      bvh.queryAabb(exact, gotExact);
      checkIntSet("tri query exact aabb", gotExact, bruteQueryBox(s, exact));
    }
  }

  /* explicit degenerate point and face/edge/vertex touching */
  Soup touch;
  addTri(touch, 0, 0, 0, 0, 0, 0, 0, 0, 0);  // point triangle at origin
  addTri(touch, 1, 0, 0, 1, 1, 0, 1, 0, 1);  // plane x = 1
  TriBvh bvh;
  bvh.build(touch.x.data(), touch.y.data(), touch.z.data(), touch.triangles());
  const iREAL origin[3] = { 0, 0, 0 };
  const BvhAabb originBox = bvhSphereAabb(origin, 0.0);
  std::vector<int> got;
  bvh.queryAabb(originBox, got);
  checkIntSet("tri query point", got, bruteQueryBox(touch, originBox));
  const iREAL shared[3] = { 1, 0, 0 };  // shared vertex/edge of tri 1 at x=1
  const BvhAabb sharedBox = bvhSphereAabb(shared, 0.0);
  got.clear();
  bvh.queryAabb(sharedBox, got);
  checkIntSet("tri query shared vertex", got, bruteQueryBox(touch, sharedBox));
  CHECK(std::find(got.begin(), got.end(), 1) != got.end());

  /* clear drops the tree */
  bvh.clear();
  CHECK(bvh.empty());
  got.clear();
  bvh.queryAabb(originBox, got);
  CHECK(got.empty());
}

static void testPairs()
{
  std::mt19937 rng(67890u);
  const int as[] = { 0, 1, 5, 37, 120 };
  const int bs[] = { 10, 1, 23, 37, 200 };
  for (int k = 0; k < 5; ++k)
  {
    const Soup a = randomSoup(rng, as[k], 8.0);
    const Soup b = randomSoup(rng, bs[k], 8.0);
    TriBvh ba, bb;
    ba.build(a.x.empty() ? 0 : a.x.data(),
             a.y.empty() ? 0 : a.y.data(),
             a.z.empty() ? 0 : a.z.data(), a.triangles());
    bb.build(b.x.empty() ? 0 : b.x.data(),
             b.y.empty() ? 0 : b.y.data(),
             b.z.empty() ? 0 : b.z.data(), b.triangles());

    std::vector<TriPair> got;
    ba.queryPairs(bb, got);
    checkPairSet("pairs random soup", got, brutePairs(a, b));
  }

  /* disjoint soups produce no pairs */
  Soup left, right;
  addTri(left, -3, -1, -1, -3, 1, -1, -2, 0, 1);
  addTri(right, 2, 0, 0, 2, 1, 0, 3, 1, 0);
  TriBvh bl, br;
  bl.build(left.x.data(), left.y.data(), left.z.data(), left.triangles());
  br.build(right.x.data(), right.y.data(), right.z.data(), right.triangles());
  std::vector<TriPair> disjoint;
  bl.queryPairs(br, disjoint);
  CHECK(disjoint.empty());

  /* AABBs touching exactly at x = 1 must be reported (inclusive overlap) */
  Soup a1, b1;
  addTri(a1, 0, 0, 0, 1, 0, 0, 0, 1, 0);
  addTri(b1, 1, 0, 0, 1, 1, 0, 1, 0, 1);
  TriBvh ta, tb;
  ta.build(a1.x.data(), a1.y.data(), a1.z.data(), a1.triangles());
  tb.build(b1.x.data(), b1.y.data(), b1.z.data(), b1.triangles());
  std::vector<TriPair> touching;
  ta.queryPairs(tb, touching);
  checkPairSet("pairs touching faces", touching, brutePairs(a1, b1));
  CHECK(touching.size() == 1);

  /* self pairs on a small soup: every ordered overlapping (i, j) once */
  Soup s = randomSoup(rng, 12, 2.0);
  TriBvh self;
  self.build(s.x.data(), s.y.data(), s.z.data(), s.triangles());
  std::vector<TriPair> got;
  self.queryPairs(self, got);
  checkPairSet("pairs self", got, brutePairs(s, s));

  /* empty tree on either side yields nothing */
  TriBvh empty;
  got.clear();
  self.queryPairs(empty, got);
  CHECK(got.empty());
  got.clear();
  empty.queryPairs(self, got);
  CHECK(got.empty());
}

static void testObstacles()
{
  /* three wall meshes: two plane walls (2 triangles each) plus random soup */
  std::mt19937 rng(24680u);
  Soup walls[3];
  addTri(walls[0], 0, 0, 0, 0, 1, 0, 0, 0, 1);
  addTri(walls[0], 0, 1, 0, 0, 1, 1, 0, 0, 1);
  addTri(walls[1], -1, -1, -2, 1, -1, -2, 0, 1, -2);
  addTri(walls[1], -1, -1, -2, 1, -1, -2, 0, -1, -4);
  walls[2] = randomSoup(rng, 80, 3.0);

  ObstacleBvh index;
  CHECK(index.empty());
  CHECK(index.numMeshes() == 0);

  std::vector<int> meshId;
  for (int m = 0; m < 3; ++m)
    meshId.push_back(index.addMesh(walls[m].x.data(), walls[m].y.data(),
                                   walls[m].z.data(), walls[m].triangles()));
  CHECK(meshId[0] == 0 && meshId[1] == 1 && meshId[2] == 2);
  CHECK(index.numMeshes() == 3);

  int total = 0;
  for (int m = 0; m < 3; ++m) total += walls[m].triangles();
  CHECK(index.numTriangles() == total);
  CHECK(!index.empty());

  /* queries before build() are empty */
  const iREAL origin[3] = { 0, 0, 0 };
  std::vector<int> got;
  index.querySphere(origin, 100.0, got);
  CHECK(got.empty());

  index.build();

  /* mapping and stored triangle AABBs match the source meshes */
  std::vector<BvhAabb> flatAabb;
  int global = 0;
  for (int m = 0; m < 3; ++m)
    for (int t = 0; t < walls[m].triangles(); ++t, ++global)
    {
      CHECK(index.meshOf(global) == m);
      CHECK(index.localTriangleOf(global) == t);
      const BvhAabb want = triAabb(walls[m], t);
      const BvhAabb& have = index.triangleAabb(global);
      for (int d = 0; d < 3; ++d)
      {
        CHECK(have.lo[d] == want.lo[d]);
        CHECK(have.hi[d] == want.hi[d]);
      }
      flatAabb.push_back(want);
    }
  CHECK(global == total);
  CHECK(index.meshOf(-1) == -1);
  CHECK(index.meshOf(total) == -1);
  CHECK(index.localTriangleOf(total) == -1);

  std::uniform_real_distribution<iREAL> center(-4.0, 4.0);
  std::uniform_real_distribution<iREAL> radius(0.0, 1.5);
  for (int q = 0; q < 120; ++q)
  {
    const iREAL c[3] = { center(rng), center(rng), center(rng) };
    const iREAL r = radius(rng);
    const BvhAabb box = bvhSphereAabb(c, r);

    std::vector<int> want;
    for (int t = 0; t < total; ++t)
      if (bvhAabbOverlap(flatAabb[t], box))
        want.push_back(t);

    std::vector<int> have;
    index.querySphere(c, r, have);
    checkIntSet("obstacle sphere query", have, want);

    /* independent AABB query agrees with sphere query */
    std::vector<int> haveBox;
    index.queryAabb(box, haveBox);
    checkIntSet("obstacle aabb query", haveBox, want);

    /* every triangle whose AABB midpoint is inside the sphere is reported */
    for (int t = 0; t < total; ++t)
    {
      const BvhAabb& b = flatAabb[t];
      const iREAL cx = 0.5 * (b.lo[0] + b.hi[0]);
      const iREAL cy = 0.5 * (b.lo[1] + b.hi[1]);
      const iREAL cz = 0.5 * (b.lo[2] + b.hi[2]);
      const iREAL dx = cx - c[0], dy = cy - c[1], dz = cz - c[2];
      if (dx * dx + dy * dy + dz * dz <= r * r)
        CHECK(std::find(have.begin(), have.end(), t) != have.end());
    }
  }

  /* invalid/empty mesh still gets an id and adds no triangles */
  const int emptyId = index.addMesh(0, 0, 0, 0);
  CHECK(emptyId == 3);
  CHECK(index.numMeshes() == 4);
  CHECK(index.numTriangles() == total);

  /* adding after build invalidates until build() again */
  got.clear();
  index.querySphere(origin, 100.0, got);
  CHECK(got.empty());
  index.build();
  std::vector<int> allGot;
  const BvhAabb allBox = bvhSphereAabb(origin, 100.0);
  index.queryAabb(allBox, allGot);
  std::vector<int> allWant(total);
  for (int t = 0; t < total; ++t) allWant[t] = t;
  checkIntSet("obstacle query all", allGot, allWant);

  index.clear();
  CHECK(index.empty());
  CHECK(index.numMeshes() == 0);
  CHECK(index.numTriangles() == 0);
  got.clear();
  index.querySphere(origin, 100.0, got);
  CHECK(got.empty());
}

int main()
{
  testTriQuery();
  testPairs();
  testObstacles();

  if (failures == 0)
    std::printf("bvh tests passed\n");
  else
    std::printf("bvh tests: %d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
}
