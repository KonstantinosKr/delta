<script setup>
defineProps({ modelValue: Array, n: { type: Number, default: 3 } });
const emit = defineEmits(['update:modelValue']);
</script>

<template>
  <div class="input-group input-group-sm">
    <input
      v-for="i in n" :key="i" type="number" step="any" class="form-control"
      :value="modelValue ? modelValue[i - 1] : 0"
      @input="(e) => { const v = [...(modelValue || Array(n).fill(0))]; v[i - 1] = e.target.valueAsNumber; emit('update:modelValue', v); }"
    />
  </div>
</template>
