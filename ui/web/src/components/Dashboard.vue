<script setup>
import { ref, onMounted, inject } from 'vue';
import { getJson } from '../api.js';
import { toastError } from '../toast.js';

defineProps({ health: Object });
const state = inject('state');
const go = inject('go');
const runs = ref([]);

const badge = (s) =>
  ({ succeeded: 'success', failed: 'danger', cancelled: 'secondary', running: 'primary', queued: 'info' })[s] || 'light';

function open(r, v) {
  state.runId = r.runId;
  go(v);
}

onMounted(async () => {
  try {
    runs.value = (await getJson('/api/runs')).runs || [];
  } catch (e) {
    toastError(e);
  }
});

const matrix = [
  ['serial', 'nogrid/regular/adaptive/reluctant', 'all models (sphere, convex, brute-force, penalty, hybrid...)', 'Yes', 'Reference CPU engine'],
  ['gpu', 'nogrid/regular/adaptive/reluctant (app passes mode)', 'sphere only', 'No (supported:false)', 'Shared-ID seam pieces allowed'],
  ['amrex', 'nogrid/regular/adaptive/reluctant', 'sphere only', 'No (supported:false)', 'Unique body ids required (fail-fast)'],
];
</script>

<template>
  <div class="row g-3">
    <div class="col-lg-7">
      <div class="card">
        <div class="card-header">Recent runs</div>
        <table class="table table-sm table-hover mb-0">
          <thead><tr><th>Run</th><th>Scenario</th><th>Status</th><th>Created</th><th></th></tr></thead>
          <tbody>
            <tr v-for="r in runs" :key="r.runId">
              <td><code>{{ r.runId }}</code></td>
              <td>{{ r.scenarioName }}</td>
              <td><span class="badge" :class="'text-bg-' + badge(r.status)">{{ r.status }}</span></td>
              <td>{{ r.createdAt }}</td>
              <td class="text-end">
                <button class="btn btn-sm btn-outline-primary me-1" @click="open(r, 'run')">Monitor</button>
                <button class="btn btn-sm btn-outline-success" @click="open(r, 'results')">Results</button>
              </td>
            </tr>
            <tr v-if="!runs.length"><td colspan="5" class="text-muted">No runs yet.</td></tr>
          </tbody>
        </table>
      </div>
    </div>
    <div class="col-lg-5">
      <div class="card mb-3">
        <div class="card-header">Server</div>
        <ul v-if="health" class="list-group list-group-flush small">
          <li class="list-group-item">Binary: <code>{{ health.binary }}</code></li>
          <li class="list-group-item">Workspace: <code>{{ health.workspace }}</code></li>
          <li class="list-group-item">API version: {{ health.version }}</li>
        </ul>
      </div>
      <div class="card mb-3">
        <div class="card-header">Backend matrix</div>
        <table class="table table-sm mb-0 small">
          <thead><tr><th>Backend</th><th>Mode</th><th>Collision</th><th>Contact logs</th><th>Notes</th></tr></thead>
          <tbody>
            <tr v-for="m in matrix" :key="m[0]"><td v-for="c in m" :key="c">{{ c }}</td></tr>
          </tbody>
        </table>
      </div>
      <div class="card">
        <div class="card-header">Help</div>
        <div class="card-body small">
          <ol class="mb-0">
            <li><b>Scenario</b>: pick a template, edit materials/bodies, upload STL, save.</li>
            <li><b>Run</b>: start the run, watch progress and the log, cancel if needed.</li>
            <li><b>Results</b>: scrub frames in 3D and inspect contacts.</li>
            <li><b>Calibration / Validation / Report</b> for parameter fitting and checks.</li>
          </ol>
        </div>
      </div>
    </div>
  </div>
</template>
