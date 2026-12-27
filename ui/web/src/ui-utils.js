// Pure helpers shared by UI components and Node unit tests.

export const SOLVER_MODES = ['nogrid', 'regular', 'adaptive', 'reluctant'];
export const COLLISION_MODELS = [
  'sphere', 'convex', 'bruteforce', 'penalty',
  'penalty-boundary-aware', 'hybrid', 'hybrid2d',
];
export const DT_SOURCES = ['fixed', 'grid'];
export const FRICTION_LAWS = ['persistent', 'legacy'];

export function cleanScenarioPayload(scenario) {
  const sc = JSON.parse(JSON.stringify(scenario || {}));
  for (const b of sc.bodies || []) {
    if (!b.material) delete b.material;
  }
  return sc;
}

export function latticeSize(body) {
  return (body.count || [0, 0, 0]).reduce((a, c) => a * Math.max(0, Number(c) || 0), 1);
}

export function idsOverlap(r1, r2) {
  return r1.lo <= r2.hi && r2.lo <= r1.hi;
}

// Mirrors the C++ loader's sequential ID defaulting: omitted id/idStart takes
// the running nextId, explicit ids advance nextId to id+1, lattice ranges
// advance to idStart + count-product.
export function scenarioIdRanges(scenario) {
  const ranges = [];
  let next = 0;
  for (const b of scenario?.bodies || []) {
    if (b.type === 'lattice') {
      const count = latticeSize(b);
      const lo = b.idStart !== undefined && b.idStart !== null && b.idStart !== ''
        ? Number(b.idStart) : next;
      const hi = lo + count - 1;
      ranges.push({ lo, hi });
      next = Math.max(next, hi + 1);
    } else {
      const id = b.id !== undefined && b.id !== null && b.id !== ''
        ? Number(b.id) : next;
      ranges.push({ lo: id, hi: id });
      next = Math.max(next, id + 1);
    }
  }
  return ranges;
}

export function hasDuplicateBodyIds(scenario) {
  const ranges = scenarioIdRanges(scenario);
  for (let i = 0; i < ranges.length; i++) {
    for (let j = i + 1; j < ranges.length; j++) {
      if (idsOverlap(ranges[i], ranges[j])) return true;
    }
  }
  return false;
}

export function nextBodyId(scenario) {
  const ranges = scenarioIdRanges(scenario);
  if (!ranges.length) return 0;
  return Math.max(...ranges.map((r) => r.hi)) + 1;
}

export function calibrationMetaMap(templates) {
  const map = {};
  for (const t of templates || []) {
    if (t.calibration && String(t.name).startsWith('calibration/')) {
      map[t.name.slice('calibration/'.length)] = t.calibration;
    }
  }
  return map;
}

export function applyCalibrationMeta(form, meta) {
  if (!meta) return form;
  if (meta.metric) form.metric = meta.metric;
  if (meta.vary) form.vary = meta.vary;
  if (Array.isArray(meta.bounds) && meta.bounds.length === 2) {
    form.lo = meta.bounds[0];
    form.hi = meta.bounds[1];
  }
  if (meta.samples) form.samples = meta.samples;
  if (meta.target !== undefined && meta.target !== null) form.target = meta.target;
  if (meta.bodyId !== undefined && meta.bodyId !== null) form.bodyId = meta.bodyId;
  return form;
}

export function progressPercent(run) {
  if (!run) return 0;
  if (run.status === 'succeeded') return 100;
  const p = run.progress;
  if (typeof p === 'number') return Math.min(100, Math.max(0, p));
  return 0;
}

export function displayContacts(log) {
  // Serial logs may carry both endpoint copies of a pair (negated normal).
  // Collapse duplicates for display while keeping every manifold point.
  const seen = new Set();
  const out = [];
  for (const c of log?.contacts || []) {
    const a = Math.min(Number(c.a ?? 0), Number(c.b ?? 0));
    const b = Math.max(Number(c.a ?? 0), Number(c.b ?? 0));
    const pos = (c.position || [0, 0, 0]).map((x) => Math.round(Number(x) * 1e6)).join(',');
    const key = `${a}:${b}:${pos}:${c.manifoldId ?? 0}:${Math.round(Number(c.depth ?? 0) * 1e6)}`;
    if (seen.has(key)) continue;
    seen.add(key);
    out.push(c);
  }
  return out;
}
