<script setup>
import { ref, reactive, provide, onMounted } from 'vue';
import { getJson } from './api.js';
import { toasts, dismissToast, toastError } from './toast.js';
import { blankScenario } from './scenario.js';
import Dashboard from './components/Dashboard.vue';
import ScenarioEditor from './components/ScenarioEditor.vue';
import RunMonitor from './components/RunMonitor.vue';
import ResultsViewer from './components/ResultsViewer.vue';
import Calibration from './components/Calibration.vue';
import Validation from './components/Validation.vue';
import ReportPage from './components/ReportPage.vue';

const views = [
  ['dashboard', 'Dashboard'],
  ['editor', 'Scenario'],
  ['run', 'Run'],
  ['results', 'Results'],
  ['calibration', 'Calibration'],
  ['validation', 'Validation'],
  ['report', 'Report'],
];
const view = ref('dashboard');
const health = ref(null);
// Shared state across views
const state = reactive({ scenario: blankScenario('new_scenario'), runId: '' });
provide('state', state);
provide('go', (v) => (view.value = v));

onMounted(async () => {
  try {
    health.value = await getJson('/api/health');
  } catch (e) {
    toastError(e);
  }
});
</script>

<template>
  <nav class="navbar navbar-expand-lg navbar-dark bg-dark">
    <div class="container-fluid">
      <span class="navbar-brand">Delta UI</span>
      <ul class="nav nav-pills flex-wrap">
        <li v-for="[k, label] in views" :key="k" class="nav-item">
          <a href="#" class="nav-link" :class="{ active: view === k }" @click.prevent="view = k">{{ label }}</a>
        </li>
      </ul>
      <span v-if="health" class="badge ms-auto" :class="health.binaryExists ? 'text-bg-success' : 'text-bg-danger'">
        {{ health.binaryExists ? 'binary ok' : 'binary missing' }}
      </span>
    </div>
  </nav>
  <main class="container-fluid py-3">
    <Dashboard v-if="view === 'dashboard'" :health="health" />
    <ScenarioEditor v-show="view === 'editor'" />
    <RunMonitor v-if="view === 'run'" />
    <ResultsViewer v-if="view === 'results'" />
    <Calibration v-if="view === 'calibration'" />
    <Validation v-if="view === 'validation'" />
    <ReportPage v-if="view === 'report'" />
  </main>
  <div class="toast-wrap">
    <div v-for="t in toasts" :key="t.id" class="toast show align-items-center text-bg-light border-0 mb-2" :class="'border-' + t.type" role="alert">
      <div class="d-flex">
        <div class="toast-body">
          <span class="badge me-2" :class="'text-bg-' + t.type">{{ t.type }}</span>{{ t.message }}
        </div>
        <button type="button" class="btn-close me-2 m-auto" aria-label="Close" @click="dismissToast(t.id)"></button>
      </div>
    </div>
  </div>
</template>
