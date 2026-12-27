<script setup>
import { ref, inject, onMounted, watch } from 'vue';
import { getJson, sendJson } from '../api.js';
import { toast, toastError } from '../toast.js';
import { fmtNum } from '../scenario.js';

const state = inject('state');
const form = ref({ template: 'restitution_drop', metric: 'summary.maxForce', vary: 'dashpot', lo: 0.1, hi: 0.9, samples: 5, target: 800, bodyId: 0 });
const result = ref(null);
const busy = ref(false);
const templates = ref(['restitution_drop', 'inclined_plane', 'angle_of_repose']);
const metaByName = ref({});

function applyMeta() {
  const m = metaByName.value[form.value.template];
  if (!m) return;
  if (m.metric) form.value.metric = m.metric;
  if (m.vary) form.value.vary = m.vary;
  if (Array.isArray(m.bounds) && m.bounds.length === 2) {
    form.value.lo = m.bounds[0];
    form.value.hi = m.bounds[1];
  }
  if (m.samples) form.value.samples = m.samples;
  if (m.target !== undefined && m.target !== null) form.value.target = m.target;
  if (m.bodyId !== undefined && m.bodyId !== null) form.value.bodyId = m.bodyId;
}
watch(() => form.value.template, applyMeta);
onMounted(async () => {
  try {
    const r = await getJson('/api/templates');
    const map = {};
    for (const t of r.templates || []) {
      if (t.calibration && t.name.startsWith('calibration/')) {
        map[t.name.slice('calibration/'.length)] = t.calibration;
      }
    }
    metaByName.value = map;
    const names = Object.keys(map);
    if (names.length) templates.value = names;
    applyMeta();
  } catch (e) {
    toastError(e);
  }
});

async function fit() {
  busy.value = true;
  result.value = null;
  const f = form.value;
  try {
    result.value = await sendJson('/api/calibration/fit', 'POST', {
      template: f.template, metric: f.metric, vary: f.vary, bounds: [f.lo, f.hi],
      samples: f.samples, target: f.target, bodyId: f.bodyId,
    });
  } catch (e) {
    toastError(e);
  } finally {
    busy.value = false;
  }
}
function apply() {
  Object.assign(state.scenario.contact, result.value.best.contact || { [form.value.vary]: result.value.best.value });
  toast('Applied best contact params to the scenario', 'success');
}
const maxErr = () => Math.max(1e-12, ...(result.value?.runs || []).map((r) => Math.abs(r.metric - form.value.target) || 0));
</script>

<template>
  <div class="row g-3">
    <div class="col-lg-4"><div class="card"><div class="card-header">Calibration wizard</div><div class="card-body row g-2">
      <div class="col-12"><label class="form-label">Test</label>
        <select v-model="form.template" class="form-select"><option v-for="t in templates" :key="t">{{ t }}</option></select></div>
      <div class="col-6"><label class="form-label">Metric</label><input v-model="form.metric" class="form-control" list="metrics" />
        <datalist id="metrics"><option>restitution</option><option>finalSpeed</option><option>meanX</option><option>maxY</option><option>summary.maxForce</option></datalist></div>
      <div class="col-6"><label class="form-label">Vary contact.</label><input v-model="form.vary" class="form-control" /></div>
      <div class="col-6"><label class="form-label">Min</label><input v-model.number="form.lo" type="number" step="any" class="form-control" /></div>
      <div class="col-6"><label class="form-label">Max</label><input v-model.number="form.hi" type="number" step="any" class="form-control" /></div>
      <div class="col-4"><label class="form-label">Samples</label><input v-model.number="form.samples" type="number" min="2" class="form-control" /></div>
      <div class="col-4"><label class="form-label">Target</label><input v-model.number="form.target" type="number" step="any" class="form-control" /></div>
      <div class="col-4"><label class="form-label">Body id</label><input v-model.number="form.bodyId" type="number" class="form-control" /></div>
      <div class="col-12"><button class="btn btn-primary" :disabled="busy" @click="fit">
        <span v-if="busy" class="spinner-border spinner-border-sm me-1"></span>Fit</button></div>
    </div></div></div>
    <div class="col-lg-8">
      <div v-if="result" class="card"><div class="card-header">Samples</div>
        <table class="table table-sm mb-0"><thead><tr><th>{{ form.vary }}</th><th>metric</th><th>residual</th><th style="width:30%"></th><th>run</th></tr></thead><tbody>
          <tr v-for="r in result.runs" :key="r.value" :class="{ 'table-success': result.best && r.value === result.best.value }">
            <td>{{ fmtNum(r.value) }}</td>
            <td>{{ r.error ? '' : fmtNum(r.metric) }}<span v-if="r.error" class="text-danger small">{{ r.error }}</span></td>
            <td>{{ r.error ? '' : fmtNum(r.metric - form.target) }}</td>
            <td><div class="progress"><div class="progress-bar bg-warning" :style="{ width: (r.error ? 0 : 100 * Math.abs(r.metric - form.target) / maxErr()) + '%' }"></div></div></td>
            <td><code>{{ r.runId }}</code></td>
          </tr></tbody></table>
        <div v-if="result.best" class="card-footer d-flex align-items-center gap-2">
          <span class="badge text-bg-success">best</span>
          {{ form.vary }} = {{ fmtNum(result.best.value) }}, metric {{ fmtNum(result.best.metric) }}, error {{ fmtNum(result.best.error) }}
          <button class="btn btn-success btn-sm ms-auto" @click="apply">Apply to scenario</button>
        </div>
      </div>
      <div v-else class="text-muted">Configure and run a fit.</div>
    </div>
  </div>
</template>
