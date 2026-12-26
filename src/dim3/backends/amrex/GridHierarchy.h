/*
 * Adaptive broadphase hierarchy (thesis 6.3 / 6.4.2), ported from the
 * amrex_contact experiment tree onto delta's own types.
 *
 * What it does: pick a cell edge per level (h_L = h0 / refine^L), give every
 * body the deepest level that still resolves it (naturalLevel), and let a level
 * exist cells only where a body of that level sits. Bodies of coarser levels
 * are inherited downwards as virtual links (6.4.2) -- a coarse body appears in
 * the active child cells whose parent cell overlaps its AABB. Candidate pairs
 * are real-vs-real (same cell plus the forward 13-offset half-stencil) and
 * real-vs-virtual within the cell that inherited the coarse body, filtered by
 * the pair reach and deduplicated.
 *
 * Four morphologies live here (thesis 6.3):
 *   NoGrid    one mono-cell, all N(N-1)/2 pairs (the oracle);
 *   Regular   full levels 0..L_max with downward virtual inheritance;
 *   Adaptive  only active levels/cells, same virtual inheritance;
 *   Reluctant adaptive refinement gated on approaching pairs (chapter 7).
 * GridHierarchy is a serial builder over the body vector it is given and has no
 * rank concept of its own. The AMReX engine still uses its uniform neighbour
 * list for NoGrid/Regular (see the contract-mismatch note in DemAmrexEngine.h).
 * For Adaptive/Reluctant it feeds this class an identical global body snapshot
 * on every rank and evaluates the resulting pairs against local real plus
 * ghost-filled partner views, so hierarchy pairs work across ranks.
 */
#ifndef DELTA_CORE_PARALLEL_GRIDHIERARCHY_H_
#define DELTA_CORE_PARALLEL_GRIDHIERARCHY_H_

#include <array>
#include <cstddef>
#include <map>
#include <utility>
#include <vector>

#include "core/delta.h"

namespace delta {
  namespace core {
    namespace parallel {

/* One body as the hierarchy sees it: where it is, how it moves and how far it
 * reaches. */
struct GridBody
{
  std::array<iREAL, 3> pos;
  std::array<iREAL, 3> vel;
  iREAL diameter;
  iREAL reach;      /* 0.5*diameter + epsilon, the pair reach contributed */
};

/* Adaptive: every body sits as deep as its size allows (6.3).
 * Regular: uniform full levels 0..L_max with virtual inheritance.
 * NoGrid: mono-cell oracle, all pairs.
 * Reluctant: everything starts on the mono-cell and a cell is refined only when
 * it holds >= 2 bodies that are approaching (ch. 7), so h_min stays large. */
enum class HierarchyMode
{
  NoGrid,
  Regular,
  Adaptive,
  Reluctant
};

struct GridParams
{
  HierarchyMode mode = HierarchyMode::Adaptive;
  int refineFactor  = 3;      /* children per edge (thesis 6.1) */
  int maxLevel      = 4;      /* deepest level */
  double sizeSlack  = 1.0;    /* a level must satisfy h >= sizeSlack*diameter */
  int minBodiesToRefine = 2;  /* reluctant: bodies a cell needs to be refined */
  double approachGap    = 1.0;/* reluctant: refine when gap < approachGap*h */
};

struct GridStats
{
  int  levels        = 0;
  long cells         = 0;    /* alias of cellsOccupied (kept for callers) */
  long refused       = 0;    /* alias of cellsRefused (kept for callers) */
  long cellPairs     = 0;    /* neighbour lookups performed (cell_pair_checks) */
  long rawPairs      = 0;    /* pair reach checks before dedup */
  long uniquePairs   = 0;
  long virtualLinks  = 0;    /* coarse body -> active finer cell inheritances */
  long cellsTotal    = 0;    /* created cells over all existing levels */
  long cellsOccupied = 0;    /* created cells holding a real body */
  long refinements   = 0;    /* bodies/levels moved deeper vs previous build */
  long coarsenings   = 0;    /* bodies/levels moved shallower vs previous build */
  long cellsRefused  = 0;    /* reluctant: refinable cells failing approach */
  int  finestLevel   = -1;   /* deepest created level (-1 if empty) */
  iREAL minCellEdge  = 0.0;  /* smallest created cell edge (0 if empty) */
};

class GridHierarchy
{
public:
  explicit GridHierarchy(const GridParams& params = GridParams());

  /* Builds the levels for these bodies over the given domain. maxReach is the
   * pair reach: max over body pairs of (a.reach + b.reach). */
  void build(const std::vector<GridBody>& bodies,
             const std::array<iREAL, 3>& lo,
             const std::array<iREAL, 3>& hi,
             iREAL maxReach);

  /* Candidate pairs as indices into the body vector, ascending, unique. */
  const std::vector<std::pair<int, int> >& candidatePairs() const { return _pairs; }

  /* Level a body of this diameter belongs on. */
  int naturalLevel(iREAL diameter) const;

  /* Occupied real cells (one per level/cell pair), for grid visualisation. */
  struct OccupiedCell
  {
    int level;
    std::array<iREAL, 3> center;
    iREAL edge;
  };
  std::vector<OccupiedCell> occupiedCells() const;

  const GridStats& stats() const { return _stats; }
  iREAL cellEdge(int level) const;

  /* Actual deepest created level (-1 when no level was created) and the
   * smallest cell edge among created levels (0 when none). */
  int finestLevel() const { return _finestLevel; }
  iREAL minCellEdge() const { return _minCellEdge; }

private:
  using Cell = std::array<int, 3>;

  struct Level
  {
    int  level = 0;
    iREAL h = 0.0;
    int  n = 1;
    int  stencil = 1;
    std::map<Cell, std::vector<int> > occupied;   /* cell -> body indices */
  };

  Cell cellOf(const Level& level, const std::array<iREAL, 3>& pos) const;

  void buildNoGrid(const std::vector<GridBody>& bodies);
  std::vector<int> buildReluctant(const std::vector<GridBody>& bodies, iREAL maxReach);
  void collectPairs(const std::vector<GridBody>& bodies,
                    const std::vector<int>& levelOf,
                    int topLevel,
                    iREAL maxReach,
                    bool allLevels);
  void countRefinementDeltas(const std::vector<int>& levelOf);

  GridParams _params;
  std::array<iREAL, 3> _lo{{0.0, 0.0, 0.0}};
  iREAL _h0 = 0.0;
  std::vector<Level> _levels;
  std::vector<std::pair<int, int> > _pairs;
  GridStats _stats;
  std::vector<int> _prevLevelOf;
  int _finestLevel = -1;
  iREAL _minCellEdge = 0.0;
};

    }
  }
}

#endif /* DELTA_CORE_PARALLEL_GRIDHIERARCHY_H_ */
