<script setup>
import { ref, shallowRef, inject, onMounted, onUnmounted, watch } from 'vue';
import * as THREE from 'three';
import { OrbitControls } from 'three/examples/jsm/controls/OrbitControls.js';
import { getJson, api } from '../api.js';
import { toastError } from '../toast.js';
import { parseVtu } from '../vtu.js';
import { fmtNum, fmtVec } from '../scenario.js';
import { displayContacts as groupContacts } from '../ui-utils.js';

const state = inject('state');
const host = ref(null);
const input = ref(state.runId);
const run = shallowRef(null);
const frames = ref([]);
const idx = ref(0);
const playing = ref(false);
const colorBy = ref('speed');
const sizeScale = ref(1);
const showContacts = ref(true);
const contactLog = ref(null);
const selected = ref(null);
const info = ref('');
const cache = new Map();
let renderer, scene, camera, controls, raf, playTimer, fitted = false;
let glyphs = null, tris = null, cpoints = null, clines = null, cur = null;
let showToken = 0;

const num = (n) => Number((/(\d+)/.exec(n) || [0, 0])[1]);
const fileUrl = (n) => `/api/runs/${encodeURIComponent(state.runId)}/files/frames/${n}`;

function disposeAll() {
  disposeObj(glyphs);
  disposeObj(tris);
  disposeObj(cpoints);
  disposeObj(clines);
  glyphs = tris = cpoints = clines = null;
}

function clearView() {
  disposeAll();
  cur = null;
  contactLog.value = null;
  selected.value = null;
  info.value = '';
  fitted = false;
}

async function load() {
  const requested = input.value.trim();
  state.runId = requested;
  cache.clear();
  frames.value = [];
  run.value = null;
  playing.value = false;
  clearInterval(playTimer);
  clearView();
  const token = ++showToken;
  if (!requested) return;
  try {
    const infoResp = await getJson(`/api/runs/${encodeURIComponent(requested)}`);
    if (token !== showToken || state.runId !== requested) return;
    run.value = infoResp;
    frames.value = [...(run.value.files?.frames || [])].sort((a, b) => num(a) - num(b));
    idx.value = 0;
    await show();
  } catch (e) {
    if (token === showToken) toastError(e);
  }
}

async function getFrame(name) {
  if (!cache.has(name)) cache.set(name, parseVtu(await api(fileUrl(name))));
  return cache.get(name);
}

async function show() {
  const token = ++showToken;
  const name = frames.value[idx.value];
  if (!name) {
    clearView();
    return;
  }
  try {
    const frame = await getFrame(name);
    if (token !== showToken) return;
    cur = frame;
    build();
    await loadContacts(num(name), token);
  } catch (e) {
    if (token === showToken) {
      clearView();
      playing.value = false;
      toastError(e);
    }
  }
}

async function loadContacts(step, token) {
  contactLog.value = null;
  selected.value = null;
  const logs = run.value?.files?.contactLogs || [];
  // Only show contacts captured at this exact frame step; a log from an earlier
  // step would overlay stale positions when saveEvery != contactLogEvery.
  const exact = logs.find((l) => num(l) === step);
  if (exact) {
    try {
      const log = await api(fileUrl(exact));
      if (token !== undefined && token !== showToken) return;
      contactLog.value = log;
    } catch (e) {
      if (token === undefined || token === showToken) toastError(e);
    }
  }
  if (token !== undefined && token !== showToken) return;
  drawContacts();
}

function disposeObj(o) {
  if (!o) return;
  scene.remove(o);
  o.geometry?.dispose();
  o.material?.dispose();
}

function ramp(t) {
  return new THREE.Color().setHSL((1 - Math.min(1, Math.max(0, t))) * 0.66, 0.85, 0.5);
}

function build() {
  disposeObj(glyphs);
  disposeObj(tris);
  glyphs = tris = null;
  const f = cur;
  if (!f) return;
  const used = new Uint8Array(f.nPoints);
  for (const v of f.triangles) used[v] = 1;
  const radius = f.pointData.radius?.data;
  const vel = f.pointData.velocity?.data;
  const pts = [];
  for (let i = 0; i < f.nPoints; i++) if (!used[i] && (!radius || radius[i] > 0)) pts.push(i);
  const scalar = (i) => (colorBy.value === 'radius' ? (radius ? radius[i] : 0) : vel ? Math.hypot(vel[3 * i], vel[3 * i + 1], vel[3 * i + 2]) : 0);
  const vals = pts.map(scalar);
  let lo = vals.length ? vals[0] : 0;
  let hi = vals.length ? vals[0] : 0;
  for (let k = 1; k < vals.length; k++) {
    if (vals[k] < lo) lo = vals[k];
    if (vals[k] > hi) hi = vals[k];
  }
  const span = hi - lo || 1;
  info.value = `${pts.length} particles, ${f.triangles.length / 3} triangles; ${colorBy.value} ${fmtNum(lo)}…${fmtNum(hi)}`;
  if (pts.length) {
    glyphs = new THREE.InstancedMesh(new THREE.SphereGeometry(1, 12, 8), new THREE.MeshLambertMaterial(), pts.length);
    const m = new THREE.Matrix4();
    pts.forEach((p, k) => {
      const r = (radius ? radius[p] : 0.01) * sizeScale.value;
      m.makeScale(r, r, r).setPosition(f.positions[3 * p], f.positions[3 * p + 1], f.positions[3 * p + 2]);
      glyphs.setMatrixAt(k, m);
      glyphs.setColorAt(k, ramp((vals[k] - lo) / span));
    });
    glyphs.userData.pts = pts;
    scene.add(glyphs);
  }
  if (f.triangles.length) {
    const g = new THREE.BufferGeometry();
    g.setAttribute('position', new THREE.BufferAttribute(Float32Array.from(f.positions), 3));
    g.setIndex(new THREE.BufferAttribute(f.triangles, 1));
    g.computeVertexNormals();
    tris = new THREE.Mesh(g, new THREE.MeshLambertMaterial({ color: 0x9aa7b5, side: THREE.DoubleSide, transparent: true, opacity: 0.8 }));
    scene.add(tris);
  }
  if (!fitted && (glyphs || tris)) {
    const box = new THREE.Box3().setFromObject(glyphs || tris);
    if (glyphs && tris) box.union(new THREE.Box3().setFromObject(tris));
    const c = box.getCenter(new THREE.Vector3());
    const d = Math.max(box.getSize(new THREE.Vector3()).length(), 1e-3);
    controls.target.copy(c);
    camera.near = d / 1000;
    camera.far = d * 100;
    camera.position.copy(c).add(new THREE.Vector3(d, d * 0.7, d));
    camera.updateProjectionMatrix();
    fitted = true;
  }
}

const displayContacts = () => groupContacts(contactLog.value);

function drawContacts() {
  disposeObj(cpoints);
  disposeObj(clines);
  cpoints = clines = null;
  const cs = displayContacts();
  if (!showContacts.value || !cs.length) return;
  const p = [], l = [];
  const len = (cur ? 0.02 : 0.02);
  for (const c of cs) {
    p.push(...c.position);
    l.push(...c.position, ...c.position.map((x, i) => x + c.normal[i] * len));
  }
  const g1 = new THREE.BufferGeometry().setAttribute('position', new THREE.Float32BufferAttribute(p, 3));
  cpoints = new THREE.Points(g1, new THREE.PointsMaterial({ color: 0xff3366, size: 6, sizeAttenuation: false, depthTest: false }));
  const g2 = new THREE.BufferGeometry().setAttribute('position', new THREE.Float32BufferAttribute(l, 3));
  clines = new THREE.LineSegments(g2, new THREE.LineBasicMaterial({ color: 0xffee33, depthTest: false }));
  cpoints.renderOrder = clines.renderOrder = 10;
  scene.add(cpoints, clines);
}

function onClick(e) {
  const cs = displayContacts();
  if (!cs?.length || !showContacts.value) return;
  const r = renderer.domElement.getBoundingClientRect();
  const v = new THREE.Vector3();
  let best = null, bd = 12;
  cs.forEach((c) => {
    v.set(...c.position).project(camera);
    const d = Math.hypot(((v.x + 1) / 2) * r.width - (e.clientX - r.left), ((1 - v.y) / 2) * r.height - (e.clientY - r.top));
    if (v.z < 1 && d < bd) { bd = d; best = c; }
  });
  selected.value = best;
}

function resize() {
  if (!host.value || !renderer) return;
  const w = host.value.clientWidth, h = host.value.clientHeight;
  renderer.setSize(w, h, false);
  camera.aspect = w / h;
  camera.updateProjectionMatrix();
}

function loop() {
  raf = requestAnimationFrame(loop);
  controls.update();
  renderer.render(scene, camera);
}

function togglePlay() {
  playing.value = !playing.value;
  clearInterval(playTimer);
  if (playing.value) {
    playTimer = setInterval(() => {
      if (!frames.value.length) return;
      idx.value = (idx.value + 1) % frames.value.length;
    }, 250);
  }
}

watch(idx, () => show());
watch([colorBy, sizeScale], build);
watch(showContacts, drawContacts);

onMounted(() => {
  scene = new THREE.Scene();
  scene.background = new THREE.Color(0x0b1020);
  scene.add(new THREE.AmbientLight(0xffffff, 1.2));
  const dl = new THREE.DirectionalLight(0xffffff, 2);
  dl.position.set(1, 2, 1.5);
  scene.add(dl);
  camera = new THREE.PerspectiveCamera(50, 1, 0.01, 100);
  camera.position.set(2, 1.5, 2);
  renderer = new THREE.WebGLRenderer({ antialias: true });
  host.value.appendChild(renderer.domElement);
  controls = new OrbitControls(camera, renderer.domElement);
  renderer.domElement.addEventListener('click', onClick);
  window.addEventListener('resize', resize);
  resize();
  loop();
  if (state.runId) load();
});
onUnmounted(() => {
  clearInterval(playTimer);
  cancelAnimationFrame(raf);
  window.removeEventListener('resize', resize);
  if (renderer?.domElement) renderer.domElement.removeEventListener('click', onClick);
  clearView();
  controls.dispose();
  renderer.dispose();
  renderer.forceContextLoss?.();
});
</script>

<template>
  <div class="card mb-3"><div class="card-body d-flex gap-2 align-items-center flex-wrap">
    <input v-model="input" class="form-control w-auto" placeholder="run id" @keyup.enter="load" />
    <button class="btn btn-outline-primary" @click="load">Load</button>
    <button class="btn btn-primary" :disabled="!frames.length" @click="togglePlay">{{ playing ? 'Pause' : 'Play' }}</button>
    <input v-model.number="idx" type="range" class="form-range w-auto flex-grow-1" min="0" :max="Math.max(0, frames.length - 1)" />
    <span class="small text-muted">{{ frames[idx] || 'no frames' }} ({{ idx + 1 }}/{{ frames.length }})</span>
  </div></div>
  <div class="row g-3">
    <div class="col-lg-9">
      <div ref="host" class="viewer-wrap rounded"></div>
      <div class="d-flex gap-3 align-items-center mt-2 flex-wrap small">
        <div class="btn-group btn-group-sm">
          <input id="cs" v-model="colorBy" type="radio" value="speed" class="btn-check" /><label class="btn btn-outline-secondary" for="cs">Speed</label>
          <input id="cr" v-model="colorBy" type="radio" value="radius" class="btn-check" /><label class="btn btn-outline-secondary" for="cr">Radius</label>
        </div>
        <div class="legend-bar"></div>
        <label>Glyph size <input v-model.number="sizeScale" type="range" min="0.2" max="3" step="0.1" /></label>
        <div class="form-check"><input id="sc" v-model="showContacts" type="checkbox" class="form-check-input" /><label for="sc" class="form-check-label">Contacts</label></div>
        <span class="text-muted">{{ info }}</span>
      </div>
    </div>
    <div class="col-lg-3">
      <div class="card">
        <div class="card-header">Contact inspector</div>
        <div class="card-body small">
          <div v-if="run && run.summary && run.summary.contactLogSupported === false" class="alert alert-warning">
            This backend/model cannot expose contacts (contactLogSupported = false).
          </div>
          <div v-else-if="contactLog && contactLog.supported === false" class="alert alert-warning">Contact logging is not supported for this run.</div>
          <div v-else-if="!contactLog" class="text-muted">No contact log for this frame. Set <code>output.contactLogEvery</code> in the scenario.</div>
          <div v-else class="mb-2">Step {{ contactLog.step }} · {{ contactLog.contacts.length }} contacts. Click a red point.</div>
          <table v-if="selected" class="table table-sm mb-0"><tbody>
            <tr><th>bodies</th><td>{{ selected.a }} ↔ {{ selected.b }}</td></tr>
            <tr><th>position</th><td>{{ fmtVec(selected.position) }}</td></tr>
            <tr><th>normal</th><td>{{ fmtVec(selected.normal) }}</td></tr>
            <tr><th>depth</th><td>{{ fmtNum(selected.depth) }}</td></tr>
            <tr><th>triangles</th><td>{{ selected.triangleA }}, {{ selected.triangleB }}</td></tr>
            <tr><th>features</th><td>{{ selected.featureA }}, {{ selected.featureB }}</td></tr>
            <tr><th>manifold</th><td>{{ selected.manifoldId }} / {{ selected.manifoldCount }}</td></tr>
            <tr><th>master/slave</th><td>{{ selected.master }} / {{ selected.slave }}</td></tr>
          </tbody></table>
        </div>
      </div>
    </div>
  </div>
</template>
