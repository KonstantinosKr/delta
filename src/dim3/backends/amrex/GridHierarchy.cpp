#include "GridHierarchy.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace delta {
  namespace core {
    namespace parallel {

namespace {

inline iREAL sqr(iREAL v) {return v * v;}

inline int powInt(int base, int exponent)
{
  int value = 1;
  for (int k = 0; k < exponent; ++k) {value *= base;}
  return value;
}

/* Unnormalised gap between surfaces: negative when overlapping. Uses the real
 * bounding radius (thesis 6.3 reluctant criterion: radii sum, not halos). */
inline iREAL pairGap(const GridBody& a, const GridBody& b)
{
  const iREAL dx = b.pos[0] - a.pos[0];
  const iREAL dy = b.pos[1] - a.pos[1];
  const iREAL dz = b.pos[2] - a.pos[2];
  return std::sqrt(dx*dx + dy*dy + dz*dz) - 0.5 * (a.diameter + b.diameter);
}

/* Rest policy: at rest the gap is exactly 0 and the strict test would never
 * refine a static pile, collapsing Reluctant to the mono-cell for every
 * scenario in this repo. Rest therefore counts as approaching (v < eps), which
 * is the documented deviation from the strict v_BA < 0 in SPEC 1. */
constexpr iREAL kRestEps = 1.0e-12;

inline bool approachingOrRest(const GridBody& a, const GridBody& b)
{
  const iREAL dx = a.pos[0] - b.pos[0];
  const iREAL dy = a.pos[1] - b.pos[1];
  const iREAL dz = a.pos[2] - b.pos[2];
  const iREAL dvx = a.vel[0] - b.vel[0];
  const iREAL dvy = a.vel[1] - b.vel[1];
  const iREAL dvz = a.vel[2] - b.vel[2];
  /* (v_B - v_A) . (c_B - c_A) = (v_A - v_B) . (c_A - c_B); closing < 0. */
  return (dvx*dx + dvy*dy + dvz*dz) < kRestEps;
}

}  // namespace

GridHierarchy::GridHierarchy(const GridParams& params)
  : _params(params)
{
}

iREAL GridHierarchy::cellEdge(int level) const
{
  return _h0 / static_cast<iREAL>(powInt(_params.refineFactor, level));
}

std::vector<GridHierarchy::OccupiedCell> GridHierarchy::occupiedCells() const
{
  std::vector<OccupiedCell> out;
  for (std::size_t li = 0; li < _levels.size(); ++li)
  {
    const Level& level = _levels[li];
    for (std::map<Cell, std::vector<int> >::const_iterator it = level.occupied.begin();
         it != level.occupied.end(); ++it)
    {
      OccupiedCell c;
      c.level = level.level;
      c.edge = level.h;
      for (int d = 0; d < 3; ++d)
        c.center[d] = _lo[d] + (static_cast<iREAL>(it->first[d]) + 0.5) * level.h;
      out.push_back(c);
    }
  }
  return out;
}

int GridHierarchy::naturalLevel(iREAL diameter) const
{
  /* Deepest level whose cell still resolves the body (thesis 6.3). */
  for (int level = _params.maxLevel; level >= 0; --level) {
    if (cellEdge(level) >= _params.sizeSlack * diameter) {return level;}
  }
  return _params.maxLevel;
}

GridHierarchy::Cell GridHierarchy::cellOf(const Level& level,
                                          const std::array<iREAL, 3>& pos) const
{
  Cell cell{{0, 0, 0}};
  for (int d = 0; d < 3; ++d) {
    int index = static_cast<int>(std::floor((pos[d] - _lo[d]) / level.h));
    /* Bodies outside the domain must not corrupt the bins. */
    if (index < 0) {index = 0;}
    if (index > level.n - 1) {index = level.n - 1;}
    cell[d] = index;
  }
  return cell;
}

void GridHierarchy::countRefinementDeltas(const std::vector<int>& levelOf)
{
  if (!_prevLevelOf.empty() && _prevLevelOf.size() == levelOf.size()) {
    for (std::size_t b = 0; b < levelOf.size(); ++b) {
      if (levelOf[b] > _prevLevelOf[b]) {++_stats.refinements;}
      else if (levelOf[b] < _prevLevelOf[b]) {++_stats.coarsenings;}
    }
  } else {
    /* First build (or a changed body set): count depth relative to mono-cell. */
    for (std::size_t b = 0; b < levelOf.size(); ++b) {
      if (levelOf[b] > 0) {++_stats.refinements;}
    }
  }
  _prevLevelOf = levelOf;
}

void GridHierarchy::build(const std::vector<GridBody>& bodies,
                          const std::array<iREAL, 3>& lo,
                          const std::array<iREAL, 3>& hi,
                          iREAL maxReach)
{
  _levels.clear();
  _pairs.clear();
  _stats = GridStats();
  _lo = lo;
  _finestLevel = -1;
  _minCellEdge = 0.0;

  iREAL extent = 0.0;
  for (int d = 0; d < 3; ++d) {extent = std::max(extent, hi[d] - lo[d]);}
  _h0 = (extent > 0.0) ? extent : 1.0;

  if (bodies.empty()) {_prevLevelOf.clear(); return;}

  const int count = static_cast<int>(bodies.size());
  std::vector<int> levelOf(static_cast<std::size_t>(count), 0);

  if (_params.mode == HierarchyMode::NoGrid) {
    buildNoGrid(bodies);
    return;
  }

  if (_params.mode == HierarchyMode::Regular) {
    for (int b = 0; b < count; ++b) {
      levelOf[b] = naturalLevel(bodies[b].diameter);
    }
    /* L_max is the level of the smallest body. */
    iREAL smallest = bodies[0].diameter;
    for (int b = 1; b < count; ++b) {
      if (bodies[b].diameter < smallest) {smallest = bodies[b].diameter;}
    }
    const int lastLevel = naturalLevel(smallest);
    collectPairs(bodies, levelOf, lastLevel, maxReach, true);
    countRefinementDeltas(levelOf);
    return;
  }

  for (int b = 0; b < count; ++b) {levelOf[b] = naturalLevel(bodies[b].diameter);}

  if (_params.mode == HierarchyMode::Reluctant) {
    levelOf = buildReluctant(bodies, maxReach);
    collectPairs(bodies, levelOf, _params.maxLevel, maxReach, false);
    countRefinementDeltas(levelOf);
    return;
  }

  int deepest = 0;
  for (int b = 0; b < count; ++b) {deepest = std::max(deepest, levelOf[b]);}
  collectPairs(bodies, levelOf, deepest, maxReach, false);
  countRefinementDeltas(levelOf);
}

void GridHierarchy::buildNoGrid(const std::vector<GridBody>& bodies)
{
  const int count = static_cast<int>(bodies.size());
  const long long raw = static_cast<long long>(count) * (count - 1) / 2;
  _pairs.clear();
  _pairs.reserve(static_cast<std::size_t>(raw));
  for (int i = 0; i < count; ++i)
    for (int j = i + 1; j < count; ++j)
      _pairs.push_back(std::make_pair(i, j));

  _stats.levels = 1;
  _stats.cellsTotal = 1;
  _stats.cellsOccupied = 1;
  _stats.cells = 1;
  _stats.rawPairs = static_cast<long>(raw);
  _stats.uniquePairs = static_cast<long>(raw);
  _finestLevel = 0;
  _minCellEdge = _h0;
  _stats.finestLevel = _finestLevel;
  _stats.minCellEdge = _minCellEdge;

  Level mono;
  mono.level = 0;
  mono.h = _h0;
  mono.n = 1;
  for (int b = 0; b < count; ++b) {mono.occupied[Cell{{0, 0, 0}}].push_back(b);}
  _levels.push_back(mono);

  std::vector<int> levelOf(static_cast<std::size_t>(count), 0);
  countRefinementDeltas(levelOf);
}

/* Reluctant: all bodies start on the mono-cell and a cell is refined one level
 * only when it holds >= minBodiesToRefine bodies that are approaching (rest
 * counts as approaching, see approachingOrRest) within approachGap*h. */
std::vector<int> GridHierarchy::buildReluctant(const std::vector<GridBody>& bodies,
                                               iREAL maxReach)
{
  (void)maxReach;
  const int count = static_cast<int>(bodies.size());
  std::vector<int> natural(static_cast<std::size_t>(count), 0);
  std::vector<int> levelOf(static_cast<std::size_t>(count), 0);   /* mono-cell */
  for (int b = 0; b < count; ++b) {natural[b] = naturalLevel(bodies[b].diameter);}

  for (int level = 0; level < _params.maxLevel; ++level) {
    Level current;
    current.level = level;
    current.h = cellEdge(level);
    current.n = powInt(_params.refineFactor, level);

    std::map<Cell, std::vector<int> > real;
    for (int b = 0; b < count; ++b) {
      if (levelOf[b] != level) {continue;}
      real[cellOf(current, bodies[b].pos)].push_back(b);
    }
    if (real.empty()) {break;}

    std::map<Cell, std::vector<int> > cellBodies = real;
    std::vector<Cell> refined;

    for (std::map<Cell, std::vector<int> >::const_iterator it = cellBodies.begin();
         it != cellBodies.end(); ++it) {
      const std::vector<int>& here = it->second;

      bool canRefine = false;
      for (std::size_t k = 0; k < here.size(); ++k) {
        if (natural[here[k]] > level) {canRefine = true; break;}
      }
      /* Only refinable cells that fail the approach test are "refused"; cells
       * with too few bodies or already at their natural level are not counted. */
      if (!canRefine || static_cast<int>(here.size()) < _params.minBodiesToRefine) {
        continue;
      }

      /* Refine only when two bodies in this cell or its 26 neighbours are
       * within approachGap cells and not separating: that keeps h_min -- and
       * with it the chapter-7 step bound -- as large as possible. */
      bool refine = false;
      for (int dx = -1; dx <= 1 && !refine; ++dx)
        for (int dy = -1; dy <= 1 && !refine; ++dy)
          for (int dz = -1; dz <= 1 && !refine; ++dz) {
            const Cell neighbour = {{it->first[0] + dx, it->first[1] + dy, it->first[2] + dz}};
            const std::map<Cell, std::vector<int> >::const_iterator found =
                cellBodies.find(neighbour);
            if (found == cellBodies.end()) {continue;}
            const std::vector<int>& other = found->second;
            for (std::size_t ia = 0; ia < here.size() && !refine; ++ia)
              for (std::size_t ib = 0; ib < other.size() && !refine; ++ib) {
                const int a = here[ia];
                const int b = other[ib];
                if (a == b) {continue;}
                if (neighbour == it->first && b < a) {continue;}   /* each pair once */
                if (!approachingOrRest(bodies[a], bodies[b])) {continue;}
                if (pairGap(bodies[a], bodies[b]) >= _params.approachGap * current.h) {continue;}
                refine = true;
              }
          }

      if (!refine) {++_stats.cellsRefused; continue;}
      refined.push_back(it->first);
    }

    if (refined.empty()) {break;}

    /* Drop the bodies of refined cells one level down, as far as their own size
     * allows (6.4.1); the others stay where they are. */
    for (std::size_t r = 0; r < refined.size(); ++r) {
      const std::vector<int>& here = cellBodies[refined[r]];
      for (std::size_t k = 0; k < here.size(); ++k) {
        const int b = here[k];
        if (natural[b] > level) {levelOf[b] = level + 1;}
      }
    }
  }

  _stats.refused = _stats.cellsRefused;
  return levelOf;
}

/*
 * Shared pair generation. Active cells are those holding a real body of this
 * level; a coarser body is inherited (virtual link) into every active cell at
 * this level whose parent cell overlaps the coarse body's AABB (6.4.2). Pairs
 * are real-vs-real over the same cell plus forward half-stencil, and
 * real-vs-virtual inside the cell that inherited the virtual body, filtered by
 * pair reach and deduplicated globally. A pair is found at the level of its
 * finest member, so no level-0 claim is needed.
 */
void GridHierarchy::collectPairs(const std::vector<GridBody>& bodies,
                                 const std::vector<int>& levelOf,
                                 int topLevel,
                                 iREAL maxReach,
                                 bool allLevels)
{
  const int count = static_cast<int>(bodies.size());
  int deepest = 0;
  for (int b = 0; b < count; ++b) {deepest = std::max(deepest, levelOf[b]);}
  if (topLevel < deepest) {deepest = topLevel;}

  std::set<std::pair<int, int> > unique;
  int created = 0;

  for (int level = 0; level <= deepest; ++level) {
    Level current;
    current.level = level;
    current.h = cellEdge(level);
    current.n = powInt(_params.refineFactor, level);

    std::map<Cell, std::vector<int> > real;
    for (int b = 0; b < count; ++b) {
      if (levelOf[b] == level) {real[cellOf(current, bodies[b].pos)].push_back(b);}
    }
    if (real.empty() && !allLevels) {continue;}

    /* Map parent cells at level-1 to their active children at this level. */
    std::map<Cell, std::vector<Cell> > childrenOfParent;
    for (std::map<Cell, std::vector<int> >::const_iterator it = real.begin();
         it != real.end(); ++it) {
      const Cell parent = {{it->first[0] / _params.refineFactor,
                            it->first[1] / _params.refineFactor,
                            it->first[2] / _params.refineFactor}};
      childrenOfParent[parent].push_back(it->first);
    }

    std::map<Cell, std::vector<int> > virt;
    if (level > 0 && !childrenOfParent.empty()) {
      const int refinement = powInt(_params.refineFactor, level - 1);
      const iREAL parentH = cellEdge(level - 1);
      for (int b = 0; b < count; ++b) {
        if (levelOf[b] >= level) {continue;}
        /* Conservative virtual inheritance: expand the coarse body AABB by the
         * pair reach so a fine partner in the parent cell is never missed when
         * its own radius bridges a parent boundary (SPEC 1 real-radius AABB). */
        const iREAL half = 0.5 * bodies[b].diameter + (maxReach > 0.0 ? maxReach : 0.0);
        int pLo[3] = {0, 0, 0};
        int pHi[3] = {0, 0, 0};
        for (int d = 0; d < 3; ++d) {
          const iREAL a0 = bodies[b].pos[d] - half;
          const iREAL a1 = bodies[b].pos[d] + half;
          int i0 = static_cast<int>(std::floor((a0 - _lo[d]) / parentH));
          int i1 = static_cast<int>(std::floor((a1 - _lo[d]) / parentH));
          if (i0 < 0) {i0 = 0;}
          if (i1 < 0) {i1 = 0;}
          if (i0 > refinement - 1) {i0 = refinement - 1;}
          if (i1 > refinement - 1) {i1 = refinement - 1;}
          pLo[d] = i0;
          pHi[d] = i1;
        }
        for (int px = pLo[0]; px <= pHi[0]; ++px)
          for (int py = pLo[1]; py <= pHi[1]; ++py)
            for (int pz = pLo[2]; pz <= pHi[2]; ++pz) {
              const Cell parent = {{px, py, pz}};
              const std::map<Cell, std::vector<Cell> >::const_iterator found =
                  childrenOfParent.find(parent);
              if (found == childrenOfParent.end()) {continue;}
              for (std::size_t c = 0; c < found->second.size(); ++c) {
                virt[found->second[c]].push_back(b);
                ++_stats.virtualLinks;
              }
            }
      }
    }

    current.stencil = static_cast<int>(std::ceil(maxReach / current.h));
    if (current.stencil < 1) {current.stencil = 1;}
    if (current.stencil > current.n) {current.stencil = current.n;}

    auto consider = [&](int i, int j) {
      if (i == j) {return;}
      ++_stats.rawPairs;
      const GridBody& bodyA = bodies[static_cast<std::size_t>(i)];
      const GridBody& bodyB = bodies[static_cast<std::size_t>(j)];
      const iREAL reach = bodyA.reach + bodyB.reach;
      const iREAL distance2 = sqr(bodyA.pos[0] - bodyB.pos[0]) +
                              sqr(bodyA.pos[1] - bodyB.pos[1]) +
                              sqr(bodyA.pos[2] - bodyB.pos[2]);
      if (distance2 > reach * reach) {return;}
      unique.insert(i < j ? std::make_pair(i, j) : std::make_pair(j, i));
    };

    /* Real-vs-real: same cell and the forward half-stencil (each unordered
     * cell pair is visited once; zero offset pairs each unordered body pair
     * once as well). */
    const int s = current.stencil;
    for (std::map<Cell, std::vector<int> >::const_iterator it = real.begin();
         it != real.end(); ++it) {
      for (int dx = -s; dx <= s; ++dx)
        for (int dy = -s; dy <= s; ++dy)
          for (int dz = -s; dz <= s; ++dz) {
            const bool forward = (dx > 0) ||
                                 (dx == 0 && dy > 0) ||
                                 (dx == 0 && dy == 0 && dz >= 0);
            if (!forward) {continue;}
            const Cell neighbour = {{it->first[0] + dx, it->first[1] + dy, it->first[2] + dz}};
            const std::map<Cell, std::vector<int> >::const_iterator found =
                real.find(neighbour);
            if (found == real.end()) {continue;}
            ++_stats.cellPairs;
            if (dx == 0 && dy == 0 && dz == 0) {
              const std::vector<int>& here = it->second;
              for (std::size_t a = 0; a < here.size(); ++a)
                for (std::size_t b = a + 1; b < here.size(); ++b) {
                  consider(here[a], here[b]);
                }
            } else {
              const std::vector<int>& lhs = it->second;
              const std::vector<int>& rhs = found->second;
              for (std::size_t a = 0; a < lhs.size(); ++a)
                for (std::size_t b = 0; b < rhs.size(); ++b) {
                  consider(lhs[a], rhs[b]);
                }
            }
          }
    }

    /* Real-vs-virtual: the virtual body is compared with the real occupants of
     * the cell that inherited it. */
    for (std::map<Cell, std::vector<int> >::const_iterator it = virt.begin();
         it != virt.end(); ++it) {
      const std::map<Cell, std::vector<int> >::const_iterator found =
          real.find(it->first);
      if (found == real.end()) {continue;}
      ++_stats.cellPairs;
      const std::vector<int>& reals = found->second;
      const std::vector<int>& virtuals = it->second;
      for (std::size_t a = 0; a < reals.size(); ++a)
        for (std::size_t b = 0; b < virtuals.size(); ++b) {
          consider(reals[a], virtuals[b]);
        }
    }

    ++created;
    _stats.cellsOccupied += static_cast<long>(real.size());
    _stats.cellsTotal += allLevels ? static_cast<long>(powInt(current.n, 3))
                                   : static_cast<long>(real.size());
    current.occupied = real;
    _levels.push_back(current);
    if (level > _finestLevel) {_finestLevel = level;}
    if (_minCellEdge <= 0.0 || current.h < _minCellEdge) {_minCellEdge = current.h;}
  }

  _stats.levels = created;
  _stats.cells = _stats.cellsOccupied;
  _stats.finestLevel = _finestLevel;
  _stats.minCellEdge = _minCellEdge;
  _pairs.assign(unique.begin(), unique.end());
  _stats.uniquePairs = static_cast<long>(_pairs.size());
  _stats.refused = _stats.cellsRefused;
}

    }
  }
}
