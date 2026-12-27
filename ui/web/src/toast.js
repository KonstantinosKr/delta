import { reactive } from 'vue';

export const toasts = reactive([]);
let nextId = 1;

export function toast(message, type = 'danger') {
  const normalized = type === 'error' ? 'danger' : type;
  const id = nextId++;
  toasts.push({ id, message: String(message), type: normalized });
  setTimeout(() => dismissToast(id), 6000);
}

export function toastError(err) {
  toast(err && err.message ? err.message : String(err), 'danger');
}

export function dismissToast(id) {
  const i = toasts.findIndex((t) => t.id === id);
  if (i >= 0) toasts.splice(i, 1);
}
