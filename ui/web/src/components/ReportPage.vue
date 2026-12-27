<script setup>
import { ref, inject, onMounted } from 'vue';
import { getJson } from '../api.js';
import { toastError } from '../toast.js';

const state = inject('state');
const input = ref(state.runId);
const run = ref(null);
const base = () => `/api/runs/${encodeURIComponent(state.runId)}`;

async function load() {
  state.runId = input.value.trim();
  run.value = null;
  if (!state.runId) return;
  try {
    run.value = await getJson(base());
  } catch (e) {
    toastError(e);
  }
}
onMounted(load);
</script>

<template>
  <div class="card mb-3"><div class="card-body d-flex gap-2 align-items-center flex-wrap">
    <input v-model="input" class="form-control w-auto" placeholder="run id" @keyup.enter="load" />
    <button class="btn btn-outline-primary" @click="load">Load</button>
    <template v-if="run">
      <a class="btn btn-outline-secondary" :href="base() + '/report'" target="_blank">Open report</a>
      <a class="btn btn-outline-secondary" :href="base() + '/report'" :download="state.runId + '-report.html'">Download</a>
      <a v-if="run.files?.pvd" class="btn btn-outline-secondary" :href="base() + '/files/frames/' + run.files.pvd" target="_blank">PVD</a>
      <a class="btn btn-outline-secondary" :href="base() + '/files/summary.json'" target="_blank">summary.json</a>
      <a class="btn btn-outline-primary" :href="base() + '/files/report.html'" target="_blank">report.html</a>
    </template>
  </div></div>
  <div v-if="run" class="row g-3">
    <div class="col-lg-3"><div class="card"><div class="card-header">Provenance</div>
      <table class="table table-sm mb-0 small"><tbody>
        <tr><th>status</th><td>{{ run.status }}</td></tr>
        <tr><th>created</th><td>{{ run.createdAt }}</td></tr>
        <tr><th>binary</th><td>{{ run.summary?.binary }}</td></tr>
        <tr><th>version</th><td>{{ run.summary?.buildVersion }}</td></tr>
        <tr><th>commit</th><td>{{ run.summary?.gitCommit }}</td></tr>
        <tr><th>frames</th><td>{{ run.files?.frames?.length }}</td></tr>
      </tbody></table></div></div>
    <div class="col-lg-9">
      <iframe class="w-100 border rounded bg-white" style="height:60vh" :src="base() + '/report'" title="Run report"></iframe>
      <div v-if="run.files?.frames?.length" class="card mt-3"><div class="card-header">Frames ({{ run.files.frames.length }})</div>
        <div class="card-body d-flex flex-wrap gap-2">
          <a v-for="f in run.files.frames" :key="f" class="btn btn-sm btn-outline-secondary" :href="base() + '/files/frames/' + f" target="_blank">{{ f }}</a>
        </div>
      </div>
    </div>
  </div>
</template>
