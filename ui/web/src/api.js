async function parseResponse(res) {
  const text = await res.text();
  let data = null;
  if (text) {
    try {
      data = JSON.parse(text);
    } catch {
      data = text;
    }
  }
  if (!res.ok) {
    let msg = `Request failed (${res.status})`;
    if (data && typeof data === 'object' && data.error) msg = data.error;
    else if (typeof data === 'string' && data.trim()) msg = data.trim().slice(0, 400);
    const err = new Error(msg);
    err.status = res.status;
    throw err;
  }
  return data;
}

export async function api(path, options = {}) {
  return parseResponse(await fetch(path, options));
}

export const getJson = (path) => api(path);

export const sendJson = (path, method, body) =>
  api(path, {
    method,
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(body),
  });

export async function uploadRaw(name, blob) {
  const url = `/api/uploads?name=${encodeURIComponent(name)}`;
  const opts = {
    method: 'POST',
    headers: { 'Content-Type': 'application/octet-stream' },
    body: blob,
  };
  let res = await fetch(url, opts);
  if (res.status === 405) res = await fetch(url, { ...opts, method: 'PUT' });
  return parseResponse(res);
}
