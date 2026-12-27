<script setup>
import { ref } from 'vue';
import { sendJson } from '../api.js';
import { toastError } from '../toast.js';

const cases = ref([]);
const busy = ref(false);
const open = ref({});

async function runAll() {
  busy.value = true;
  try {
    cases.value = (await sendJson('/api/validation/run', 'POST', {})).cases || [];
  } catch (e) {
    toastError(e);
  } finally {
    busy.value = false;
  }
}
</script>

<template>
  <div class="card">
    <div class="card-header d-flex align-items-center">Validation cases
      <button class="btn btn-primary btn-sm ms-auto" :disabled="busy" @click="runAll">
        <span v-if="busy" class="spinner-border spinner-border-sm me-1"></span>Run all</button></div>
    <table class="table table-sm mb-0">
      <thead><tr><th>Case</th><th>Result</th><th>Run</th><th></th></tr></thead>
      <tbody>
        <template v-for="c in cases" :key="c.name">
          <tr>
            <td>{{ c.name }}</td>
            <td><span class="badge" :class="c.passed ? 'text-bg-success' : 'text-bg-danger'">{{ c.passed ? 'pass' : 'fail' }}</span></td>
            <td><code>{{ c.runId }}</code></td>
            <td class="text-end"><button class="btn btn-sm btn-outline-secondary" @click="open[c.name] = !open[c.name]">Checks</button></td>
          </tr>
          <tr v-if="open[c.name]"><td colspan="4">
            <table class="table table-sm table-bordered mb-0 small">
              <thead><tr><th>path</th><th>op</th><th>expected</th><th>actual</th><th></th><th>message</th></tr></thead>
              <tbody><tr v-for="(k, i) in c.checks" :key="i">
                <td>{{ k.path }}</td><td>{{ k.op }}</td><td>{{ k.expected }}</td><td>{{ k.actual }}</td>
                <td><span class="badge" :class="k.passed ? 'text-bg-success' : 'text-bg-danger'">{{ k.passed ? 'ok' : 'x' }}</span></td>
                <td>{{ k.message }}</td></tr></tbody>
            </table>
          </td></tr>
        </template>
        <tr v-if="!cases.length"><td colspan="4" class="text-muted">No results yet.</td></tr>
      </tbody>
    </table>
  </div>
</template>
