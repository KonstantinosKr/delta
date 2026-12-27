<script setup>
import { ref, computed, inject, onMounted } from 'vue';
import { getJson, sendJson, uploadRaw } from '../api.js';
import { toast, toastError } from '../toast.js';
import { normalizeScenario, cloneScenario } from '../scenario.js';
import VecInput from './VecInput.vue';

const state = inject('state');
const go = inject('go');
const templates = ref([]);
const saved = ref([]);
const jsonText = ref('');
const jsonOpen = ref(false);
const fileIn = ref(null);
const dragOver = ref(false);
const s = computed(() => state.scenario);

async function refresh() {
  try {
    templates.value = (await getJson('/api/templates')).templates || [];
    saved.value = (await getJson('/api/scenarios')).scenarios || [];
  } catch (e) {
    toastError(e);
  }
}
onMounted(refresh);

function load(sc) {
  state.scenario = normalizeScenario(sc);
}
const loadTemplate = (e) => {
  const t = templates.value.find((x) => x.name === e.target.value);
  if (t) load(t.scenario);
  e.target.value = '';
};
const loadSaved = (e) => {
  const t = saved.value.find((x) => x.name === e.target.value);
  if (t) load(t.scenario);
  e.target.value = '';
};

const latticeSize = (b) => (b.count || [0, 0, 0]).reduce((a, c) => a * Math.max(0, Number(c) || 0), 1);
const idRanges = (b) => (b.type === 'lattice'
  ? [{ lo: Number(b.idStart ?? 0), hi: Number(b.idStart ?? 0) + latticeSize(b) - 1 }]
  : [{ lo: Number(b.id ?? 0), hi: Number(b.id ?? 0) }]);
const idsOverlap = (r1, r2) => r1.lo <= r2.hi && r2.lo <= r1.hi;
const warnings = computed(() => {
  const w = [];
  const sc = s.value;
  if (sc.solver.backend === 'amrex') {
    const ranges = sc.bodies.flatMap(idRanges);
    let duplicate = false;
    for (let i = 0; i < ranges.length && !duplicate; i++) {
      for (let j = i + 1; j < ranges.length; j++) {
        if (idsOverlap(ranges[i], ranges[j])) { duplicate = true; break; }
      }
    }
    if (duplicate) w.push('Duplicate body ids are not supported by the amrex backend.');
  }
  const mats = new Set(sc.materials.map((m) => m.id));
  for (const b of sc.bodies) if (b.material && !mats.has(b.material)) w.push(`Body references unknown material "${b.material}".`);
  return w;
});

const nextId = () => {
  const ranges = s.value.bodies.flatMap(idRanges);
  if (!ranges.length) return 0;
  return Math.max(...ranges.map((r) => r.hi)) + 1;
};

const addMaterial = () =>
  s.value.materials.push({ id: 'mat' + s.value.materials.length, density: 20000 });
const mat0 = () => s.value.materials[0]?.id || '';
function cleanScenario() {
  const sc = cloneScenario(s.value);
  for (const b of sc.bodies) {
    if (!b.material) delete b.material;
  }
  return sc;
}
function addBody(type) {
  const common = { friction: true, epsilon: 0.01 };
  if (mat0()) common.material = mat0();
  const v = { velocity: [0, 0, 0], angularVelocity: [0, 0, 0] };
  const b = {
    sphere: { type, id: nextId(), radius: 0.02, center: [0.5, 0.5, 0.5], ...v, ...common, mass: 0 },
    mesh: { type, id: nextId(), file: '', scale: 1, center: [0.5, 0, 0.5], orientation: [1, 0, 0, 0], kinematics: 'static', ...common },
    lattice: { type, shape: 'grid', idStart: nextId(), count: [5, 5, 5], origin: [0.2, 0.2, 0.2], spacing: [0.04, 0.04, 0.04], radius: 0.02, jitter: 0, ...v, ...common },
  }[type];
  s.value.bodies.push(b);
}

async function upload(file, body) {
  if (!file) return;
  try {
    const r = await uploadRaw(file.name, file);
    if (body) body.file = r.path;
    toast(`Uploaded ${r.path}`, 'success');
  } catch (e) {
    toastError(e);
  }
}
const onDrop = (e, body) => {
  dragOver.value = false;
  upload(e.dataTransfer.files[0], body);
};
const pick = (e, body) => upload(e.target.files[0], body);

async function save() {
  try {
    const name = s.value.name;
    await sendJson(`/api/scenarios/${encodeURIComponent(name)}`, 'PUT', { scenario: cleanScenario() });
    toast(`Saved ${name}`, 'success');
    refresh();
  } catch (e) {
    toastError(e);
  }
}
async function run() {
  try {
    const r = await sendJson('/api/runs', 'POST', { scenario: cleanScenario() });
    state.runId = r.runId;
    toast(`Run ${r.runId} ${r.status}`, 'success');
    go('run');
  } catch (e) {
    toastError(e);
  }
}

function showJson() {
  jsonText.value = JSON.stringify(cleanScenario(), null, 2);
  jsonOpen.value = !jsonOpen.value;
}
function applyJson() {
  try {
    load(JSON.parse(jsonText.value));
    toast('JSON applied', 'success');
  } catch (e) {
    toastError(e);
  }
}
function exportJson() {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([JSON.stringify(cleanScenario(), null, 2)], { type: 'application/json' }));
  a.download = `${s.value.name || 'scenario'}.json`;
  a.click();
  URL.revokeObjectURL(a.href);
}
async function importJson(e) {
  const f = e.target.files[0];
  if (!f) return;
  try {
    load(JSON.parse(await f.text()));
    toast('Imported ' + f.name, 'success');
  } catch (err) {
    toastError(err);
  }
  e.target.value = '';
}
const dup = () => (state.scenario = cloneScenario(state.scenario));
</script>

<template>
  <div class="row g-3">
    <div class="col-12">
      <div class="card"><div class="card-body d-flex flex-wrap gap-2 align-items-center">
        <select class="form-select w-auto" @change="loadTemplate"><option value="">Load template…</option>
          <option v-for="t in templates" :key="t.name" :value="t.name">{{ t.title || t.name }}</option></select>
        <select class="form-select w-auto" @change="loadSaved"><option value="">Load saved…</option>
          <option v-for="t in saved" :key="t.name" :value="t.name">{{ t.name }}</option></select>
        <button class="btn btn-outline-secondary" @click="state.scenario = normalizeScenario({ name: 'new_scenario' })">New</button>
        <button class="btn btn-outline-secondary" @click="showJson">JSON view</button>
        <button class="btn btn-outline-secondary" @click="fileIn.click()">Import</button>
        <input ref="fileIn" type="file" accept=".json,application/json" hidden @change="importJson" />
        <button class="btn btn-outline-secondary" @click="exportJson">Export</button>
        <span class="ms-auto"></span>
        <button class="btn btn-primary" @click="save">Save</button>
        <button class="btn btn-success" @click="run">Run</button>
      </div></div>
    </div>
    <div v-if="jsonOpen" class="col-12">
      <div class="card"><div class="card-body">
        <textarea v-model="jsonText" class="form-control font-monospace" rows="14"></textarea>
        <button class="btn btn-primary btn-sm mt-2" @click="applyJson">Apply JSON</button>
      </div></div>
    </div>
    <div v-if="warnings.length" class="col-12">
      <div class="alert alert-warning mb-0"><div v-for="w in warnings" :key="w">{{ w }}</div></div>
    </div>

    <div class="col-lg-4">
      <div class="card mb-3"><div class="card-header">General</div><div class="card-body">
        <label class="form-label">Name</label><input v-model="s.name" class="form-control mb-2" />
        <label class="form-label">Description</label><input v-model="s.description" class="form-control mb-2" />
        <label class="form-label">Domain lo</label><VecInput v-model="s.domain.lo" />
        <label class="form-label mt-2">Domain hi</label><VecInput v-model="s.domain.hi" />
        <div class="form-check form-switch mt-2"><input id="g" v-model="s.gravity.enabled" class="form-check-input" type="checkbox" /><label for="g" class="form-check-label">Gravity</label></div>
        <VecInput v-model="s.gravity.vector" />
      </div></div>
      <div class="card mb-3"><div class="card-header">Solver</div><div class="card-body row g-2">
        <div class="col-6"><label class="form-label">Backend</label>
          <select v-model="s.solver.backend" class="form-select"><option>serial</option><option>gpu</option><option>amrex</option></select></div>
        <div class="col-6"><label class="form-label">Mode</label>
          <select v-model="s.solver.mode" class="form-select"><option>nogrid</option><option>regular</option><option>adaptive</option><option>reluctant</option></select></div>
        <div class="col-6"><label class="form-label">Collision</label>
          <select v-model="s.solver.collisionModel" class="form-select"><option>sphere</option><option>convex</option><option>bruteforce</option><option>penalty</option><option>penalty-boundary-aware</option><option>hybrid</option><option>hybrid2d</option></select></div>
        <div class="col-6"><label class="form-label">dt source</label>
          <select v-model="s.solver.dtSource" class="form-select"><option>fixed</option><option>grid</option></select></div>
        <div class="col-4"><label class="form-label">dt</label><input v-model.number="s.solver.dt" type="number" step="any" class="form-control" /></div>
        <div class="col-4"><label class="form-label">Steps</label><input v-model.number="s.solver.steps" type="number" class="form-control" /></div>
        <div class="col-4"><label class="form-label">Seed</label><input v-model.number="s.solver.seed" type="number" class="form-control" /></div>
      </div></div>
      <div class="card"><div class="card-header">Output</div><div class="card-body row g-2">
        <div class="col-12"><label class="form-label">Dir</label><input v-model="s.output.dir" class="form-control" /></div>
        <div class="col-6"><label class="form-label">Save every</label><input v-model.number="s.output.saveEvery" type="number" class="form-control" /></div>
        <div class="col-6"><label class="form-label">Contact log every</label><input v-model.number="s.output.contactLogEvery" type="number" class="form-control" /></div>
        <div class="form-check form-switch ms-2 mt-2"><input id="sm" v-model="s.output.summary" class="form-check-input" type="checkbox" /><label for="sm" class="form-check-label">Summary</label></div>
      </div></div>
    </div>

    <div class="col-lg-8">
      <div class="card mb-3"><div class="card-header">Contact</div><div class="card-body row g-2">
        <div v-for="(v, k) in s.contact" :key="k" class="col-6 col-md-3">
          <label class="form-label small">{{ k }}</label>
          <select v-if="k === 'frictionLaw'" v-model="s.contact[k]" class="form-select form-select-sm"><option>persistent</option><option>legacy</option></select>
          <input v-else v-model.number="s.contact[k]" type="number" step="any" class="form-control form-control-sm" />
        </div>
      </div></div>

      <div class="card mb-3">
        <div class="card-header d-flex align-items-center">Materials <button class="btn btn-sm btn-outline-primary ms-auto" @click="addMaterial">+ Material</button></div>
        <div class="card-body row g-2">
          <div v-for="(m, i) in s.materials" :key="i" class="col-md-6">
            <div class="card"><div class="card-body row g-2 p-2">
              <div class="col-8"><input v-model="m.id" class="form-control form-control-sm" placeholder="id" /></div>
              <div class="col-4 text-end"><button class="btn btn-sm btn-outline-danger" @click="s.materials.splice(i, 1)">Remove</button></div>
              <div v-for="k in ['density']" :key="k" class="col-4">
                <label class="form-label small mb-0">{{ k }}</label><input v-model.number="m[k]" type="number" step="any" class="form-control form-control-sm" />
              </div>
            </div></div>
          </div>
          <div v-if="!s.materials.length" class="text-muted">No materials.</div>
        </div>
      </div>

      <div class="card">
        <div class="card-header d-flex align-items-center gap-2">Bodies ({{ s.bodies.length }})
          <span class="ms-auto"></span>
          <button class="btn btn-sm btn-outline-primary" @click="addBody('sphere')">+ Sphere</button>
          <button class="btn btn-sm btn-outline-primary" @click="addBody('mesh')">+ Mesh</button>
          <button class="btn btn-sm btn-outline-primary" @click="addBody('lattice')">+ Lattice</button>
        </div>
        <div class="card-body">
          <div v-for="(b, i) in s.bodies" :key="i" class="card mb-2"><div class="card-body p-2 row g-2">
            <div class="col-12 d-flex align-items-center">
              <span class="badge text-bg-secondary me-2">{{ b.type }}</span>
              <span v-if="b.type !== 'lattice'" class="me-2">id <input v-model.number="b.id" type="number" class="form-control form-control-sm d-inline-block w-auto" style="width:90px!important" /></span>
              <span v-else class="me-2">idStart <input v-model.number="b.idStart" type="number" class="form-control form-control-sm d-inline-block w-auto" style="width:90px!important" /></span>
              <button class="btn btn-sm btn-outline-danger ms-auto" @click="s.bodies.splice(i, 1)">Remove</button>
            </div>
            <template v-if="b.type === 'sphere'">
              <div class="col-md-3"><label class="form-label small mb-0">radius</label><input v-model.number="b.radius" type="number" step="any" class="form-control form-control-sm" /></div>
              <div class="col-md-9"><label class="form-label small mb-0">center</label><VecInput v-model="b.center" /></div>
              <div class="col-md-6"><label class="form-label small mb-0">velocity</label><VecInput v-model="b.velocity" /></div>
              <div class="col-md-6"><label class="form-label small mb-0">angularVelocity</label><VecInput v-model="b.angularVelocity" /></div>
              <div class="col-md-3"><label class="form-label small mb-0">mass (0=auto)</label><input v-model.number="b.mass" type="number" step="any" class="form-control form-control-sm" /></div>
            </template>
            <template v-else-if="b.type === 'mesh'">
              <div class="col-md-8" v-if="b.vertices"><div class="text-muted small">Inline mesh: {{ b.vertices.length }} vertices, {{ (b.triangles || []).length }} triangles</div></div>
              <div v-else class="col-md-8">
                <label class="form-label small mb-0">STL file</label>
                <div class="input-group input-group-sm mb-1"><input v-model="b.file" class="form-control" placeholder="assets/floor.stl" />
                  <label class="btn btn-outline-secondary mb-0">Upload<input type="file" accept=".stl" hidden @change="pick($event, b)" /></label></div>
                <div class="dropzone border rounded p-2 text-center small" :class="{ 'border-primary': dragOver }"
                  @dragover.prevent="dragOver = true" @dragleave="dragOver = false" @drop.prevent="onDrop($event, b)">Drop STL here</div>
              </div>
              <div class="col-md-2"><label class="form-label small mb-0">scale</label><input v-model.number="b.scale" type="number" step="any" class="form-control form-control-sm" /></div>
              <div class="col-md-2"><label class="form-label small mb-0">kinematics</label><select v-model="b.kinematics" class="form-select form-select-sm"><option>static</option><option>free</option></select></div>
              <div class="col-md-6"><label class="form-label small mb-0">center</label><VecInput v-model="b.center" /></div>
              <div class="col-md-6"><label class="form-label small mb-0">orientation [w,x,y,z]</label><VecInput v-model="b.orientation" :n="4" /></div>
            </template>
            <template v-else>
              <div class="col-md-4"><label class="form-label small mb-0">count</label><VecInput v-model="b.count" /></div>
              <div class="col-md-4"><label class="form-label small mb-0">origin</label><VecInput v-model="b.origin" /></div>
              <div class="col-md-4"><label class="form-label small mb-0">spacing</label><VecInput v-model="b.spacing" /></div>
              <div class="col-md-2"><label class="form-label small mb-0">radius</label><input v-model.number="b.radius" type="number" step="any" class="form-control form-control-sm" /></div>
              <div class="col-md-2"><label class="form-label small mb-0">jitter</label><input v-model.number="b.jitter" type="number" step="any" class="form-control form-control-sm" /></div>
              <div class="col-md-4"><label class="form-label small mb-0">velocity</label><VecInput v-model="b.velocity" /></div>
              <div class="col-md-4"><label class="form-label small mb-0">angularVelocity</label><VecInput v-model="b.angularVelocity" /></div>
            </template>
            <div class="col-md-4"><label class="form-label small mb-0">material</label>
              <select v-model="b.material" class="form-select form-select-sm"><option value="">(none)</option><option v-for="m in s.materials" :key="m.id">{{ m.id }}</option></select></div>
            <div class="col-md-2"><label class="form-label small mb-0">epsilon</label><input v-model.number="b.epsilon" type="number" step="any" class="form-control form-control-sm" /></div>
            <div class="col-md-2 pt-3"><div class="form-check"><input v-model="b.friction" type="checkbox" class="form-check-input" /><label class="form-check-label small">friction</label></div></div>
          </div></div>
          <div v-if="!s.bodies.length" class="text-muted">No bodies.</div>
        </div>
      </div>
    </div>
  </div>
</template>
