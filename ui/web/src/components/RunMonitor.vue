<script setup>
import { ref, inject, onMounted, onUnmounted, watch } from 'vue';
import { getJson, sendJson } from '../api.js';
import { toast, toastError } from '../toast.js';
import { fmtNum } from '../scenario.js';

const state = inject('state');
const go = inject('go');
const run = ref(null);
const input = ref(state.runId);
let timer = null;

const done = (s) => ['succeeded', 'failed', 'cancelled'].includes(s);
const badge = (s) => ({ succeeded: 'success', failed: 'danger', cancelled: 'secondary', running: 'primary', queued: 'info' })[s] || 'light';

async function poll() {
  clearTimeout(timer);
  if (!state.runId) return;
  try {
    run.value = await getJson(`/api/runs/${encodeURIComponent(state.runId)}`);
  } catch (e) {
    toastError(e);
    return;
  }
  if (!done(run.value.status)) timer = setTimeout(poll, 1000);
}
function track() {
  state.runId = input.value.trim();
  run.value = null;
  poll();
}
async function cancel() {
  try {
    await sendJson(`/api/runs/${encodeURIComponent(state.runId)}/cancel`, 'POST', {});
    toast('Cancel requested', 'warning');
    poll();
  } catch (e) {
    toastError(e);
  }
}
onMounted(poll);
onUnmounted(() => clearTimeout(timer));
watch(() => state.runId, (v) => (input.value = v));

const progress = () => {
  const r = run.value;
  if (!r) return 0;
  if (r.status === 'succeeded') return 100;
  const steps = r.summary?.steps;
  const p = r.progress;
  if (typeof p === 'number') return Math.min(100, Math.max(0, p));
  return steps && r.files?.frames?.length ? Math.min(99, (100 * r.files.frames.length) / (r.summary.frameCount || r.files.frames.length + 1)) : 0;
};
const metrics = ['particles', 'obstacles', 'contacts', 'maxForce', 'maxVelocity', 'finite', 'wallTimeSeconds', 'frameCount', 'backend', 'steps'];
</script>

<template>
  <div class="card mb-3"><div class="card-body d-flex gap-2 align-items-center flex-wrap">
    <input v-model="input" class="form-control w-auto" placeholder="run id" @keyup.enter="track" />
    <button class="btn btn-outline-primary" @click="track">Track</button>
    <template v-if="run">
      <span class="badge" :class="'text-bg-' + badge(run.status)">{{ run.status }}</span>
      <span class="text-muted small">{{ run.scenarioName }} · started {{ run.startedAt || '—' }} · exit {{ run.exitCode ?? '—' }}</span>
      <span class="ms-auto"></span>
      <button class="btn btn-danger" :disabled="done(run.status)" @click="cancel">Cancel</button>
      <button class="btn btn-success" :disabled="run.status !== 'succeeded'" @click="go('results')">Results</button>
      <button class="btn btn-outline-secondary" :disabled="!done(run.status)" @click="go('report')">Report</button>
    </template>
  </div></div>
  <div v-if="run" class="row g-3">
    <div class="col-lg-8">
      <div class="progress mb-3"><div class="progress-bar" :class="{ 'progress-bar-striped progress-bar-animated': !done(run.status) }" :style="{ width: progress() + '%' }">{{ Math.round(progress()) }}%</div></div>
      <div class="card"><div class="card-header">Log tail</div>
        <pre class="log-tail m-0 p-2 bg-dark text-light small">{{ (run.logTail || []).join('\n') }}</pre></div>
    </div>
    <div class="col-lg-4">
      <div class="card"><div class="card-header">Metrics</div>
        <table class="table table-sm mb-0"><tbody>
          <template v-if="run.summary">
            <tr v-for="k in metrics" :key="k"><th>{{ k }}</th><td>{{ fmtNum(run.summary[k]) }}</td></tr>
            <tr v-if="run.summary.error"><th>error</th><td class="text-danger">{{ run.summary.error }}</td></tr>
          </template>
          <tr v-else><td class="text-muted">No summary yet.</td></tr>
        </tbody></table>
      </div>
    </div>
  </div>
  <div v-else class="text-muted">Enter or start a run to monitor.</div>
</template>

<style>
.log-tail { max-height: 50vh; overflow: auto; white-space: pre-wrap; }
</style>
