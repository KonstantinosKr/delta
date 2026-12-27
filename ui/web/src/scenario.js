export function blankScenario(name = 'scenario') {
  return {
    version: 1,
    name,
    description: '',
    units: 'SI',
    domain: { lo: [0, 0, 0], hi: [1, 1, 1] },
    gravity: { enabled: true, vector: [0, -9.8, 0] },
    solver: {
      backend: 'serial',
      mode: 'nogrid',
      collisionModel: 'sphere',
      dtSource: 'fixed',
      dt: 1e-5,
      steps: 100,
      seed: 42,
    },
    contact: {
      spring: 200000,
      dashpot: 0.5,
      friction: 0.5,
      frictionLaw: 'persistent',
      staticFriction: -1,
      dynamicFriction: -1,
      restitution: -1,
      rollingFriction: 0,
      youngModulus: 0,
      characteristicSize: 0,
      tangentialStiffness: 0,
      stabilityFraction: 0.2,
    },
    materials: [],
    bodies: [],
    output: {
      dir: 'output/ui_run',
      saveEvery: 10,
      contactLogEvery: 0,
      summary: true,
    },
  };
}

export function cloneScenario(s) {
  return JSON.parse(JSON.stringify(s));
}

export function normalizeScenario(s) {
  const base = blankScenario(s && s.name ? s.name : 'scenario');
  const src = cloneScenario(s || {});
  const out = { ...base, ...src };
  for (const key of ['domain', 'gravity', 'solver', 'contact', 'output']) {
    out[key] = { ...base[key], ...(src[key] || {}) };
  }
  out.materials = Array.isArray(src.materials) ? src.materials : [];
  out.bodies = Array.isArray(src.bodies) ? src.bodies : [];
  return out;
}

export function fmtNum(v) {
  if (v === null || v === undefined || v === '') return '—';
  if (typeof v !== 'number') return String(v);
  if (!Number.isFinite(v)) return String(v);
  if (v === 0) return '0';
  const a = Math.abs(v);
  if (a < 1e-3 || a >= 1e5) return v.toExponential(3);
  return Number(v.toPrecision(5)).toString();
}

export function fmtVec(v) {
  if (!Array.isArray(v)) return '—';
  return v.map(fmtNum).join(', ');
}

export function valOrDash(v) {
  return v === null || v === undefined ? '—' : v;
}
