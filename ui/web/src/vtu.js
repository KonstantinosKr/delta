// Parses ASCII VTU (FrameStaging.cpp format) into typed arrays.
function section(doc, tag) {
  return doc.getElementsByTagName(tag)[0] || null;
}

function arrays(parent) {
  const out = {};
  if (!parent) return out;
  const elements = parent.getElementsByTagName('DataArray');
  for (let i = 0; i < elements.length; i++) {
    const el = elements[i];
    const fmt = el.getAttribute('format') || 'ascii';
    if (fmt !== 'ascii') throw new Error(`Unsupported VTU DataArray format "${fmt}" (ASCII required)`);
    const txt = el.textContent.trim();
    const data = txt ? Float64Array.from(txt.split(/\s+/), Number) : new Float64Array(0);
    out[el.getAttribute('Name') || ''] = {
      data,
      comps: Number(el.getAttribute('NumberOfComponents') || 1),
    };
  }
  return out;
}

function numberOrThrow(value, label) {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    throw new Error(`VTU ${label} is not a finite number`);
  }
  return value;
}

function parseXml(text, label) {
  const doc = new DOMParser().parseFromString(text, 'text/xml');
  if (doc.getElementsByTagName('parsererror').length) throw new Error(`Invalid ${label} XML`);
  const root = doc.documentElement;
  if (!root || root.tagName !== 'VTKFile') throw new Error(`Invalid ${label} XML`);
  return doc;
}

export function parseVtu(text) {
  const doc = parseXml(text, 'VTU');
  const piece = section(doc, 'Piece');
  if (!piece) throw new Error('VTU has no Piece');
  const nPoints = Number(piece.getAttribute('NumberOfPoints'));
  const nCells = Number(piece.getAttribute('NumberOfCells'));
  if (!Number.isInteger(nPoints) || nPoints < 0 || !Number.isInteger(nCells) || nCells < 0) {
    throw new Error('VTU Piece has invalid NumberOfPoints/NumberOfCells');
  }
  const ptsArrays = arrays(section(doc, 'Points'));
  const points = ptsArrays[''] || Object.values(ptsArrays)[0] || null;
  if (!points || points.data.length !== nPoints * 3) {
    throw new Error('VTU Points array length does not match NumberOfPoints');
  }
  const cells = arrays(section(doc, 'Cells'));
  const pointData = arrays(section(doc, 'PointData'));
  const cellData = arrays(section(doc, 'CellData'));
  const triangles = [];
  const conn = cells.connectivity?.data;
  const offs = cells.offsets?.data;
  const types = cells.types?.data;
  if (nCells > 0 && (!conn || !offs || !types)) {
    throw new Error('VTU Cells arrays are missing');
  }
  if (conn && offs && types) {
    if (conn.length < 3 || offs.length !== nCells || types.length !== nCells) {
      throw new Error('VTU Cells arrays have inconsistent lengths');
    }
  }
  const cellIsTri = [];
  let start = 0;
  for (let c = 0; c < nCells; c++) {
    const end = numberOrThrow(offs?.[c], `offsets[${c}]`);
    if (!Number.isInteger(end) || end < start || end > conn.length) {
      throw new Error(`VTU cell ${c} has invalid offset ${end}`);
    }
    if (start < 0 || end - start < 0) throw new Error(`VTU cell ${c} has invalid connectivity range`);
    const type = numberOrThrow(types?.[c], `types[${c}]`);
    if (type === 5) {
      if (end - start !== 3) throw new Error(`VTU triangle cell ${c} does not have 3 vertices`);
      const a = numberOrThrow(conn[start], 'connectivity');
      const b = numberOrThrow(conn[start + 1], 'connectivity');
      const d = numberOrThrow(conn[start + 2], 'connectivity');
      for (const idx of [a, b, d]) {
        if (!Number.isInteger(idx) || idx < 0 || idx >= nPoints) {
          throw new Error(`VTU cell ${c} vertex index ${idx} out of range`);
        }
      }
      triangles.push(a, b, d);
      cellIsTri.push(c);
    }
    start = end;
  }
  return {
    nPoints,
    nCells,
    positions: points.data,
    triangles: Uint32Array.from(triangles),
    triCells: cellIsTri,
    pointData,
    cellData,
  };
}

export function parsePvd(text) {
  const doc = parseXml(text, 'PVD');
  if (!doc.getElementsByTagName('Collection').length) throw new Error('Invalid PVD XML');
  return Array.from(doc.getElementsByTagName('DataSet')).map((el) => ({
    timestep: Number(el.getAttribute('timestep') || 0),
    file: el.getAttribute('file') || '',
  }));
}
