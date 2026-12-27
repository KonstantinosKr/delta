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

export function parseVtu(text) {
  const doc = new DOMParser().parseFromString(text, 'text/xml');
  if (doc.getElementsByTagName('parsererror').length) throw new Error('Invalid VTU XML');
  const piece = section(doc, 'Piece');
  if (!piece) throw new Error('VTU has no Piece');
  const nPoints = Number(piece.getAttribute('NumberOfPoints'));
  const nCells = Number(piece.getAttribute('NumberOfCells'));
  const ptsArrays = arrays(section(doc, 'Points'));
  const points = ptsArrays[''] || Object.values(ptsArrays)[0] || null;
  const cells = arrays(section(doc, 'Cells'));
  const pointData = arrays(section(doc, 'PointData'));
  const cellData = arrays(section(doc, 'CellData'));
  const triangles = [];
  const conn = cells.connectivity?.data;
  const offs = cells.offsets?.data;
  const types = cells.types?.data;
  const cellIsTri = [];
  if (conn && offs && types) {
    let start = 0;
    for (let c = 0; c < nCells; c++) {
      if (types[c] === 5) {
        triangles.push(conn[start], conn[start + 1], conn[start + 2]);
        cellIsTri.push(c);
      }
      start = offs[c];
    }
  }
  return {
    nPoints,
    nCells,
    positions: points ? points.data : new Float64Array(0),
    triangles: Uint32Array.from(triangles),
    triCells: cellIsTri,
    pointData,
    cellData,
  };
}

export function parsePvd(text) {
  const doc = new DOMParser().parseFromString(text, 'text/xml');
  if (doc.getElementsByTagName('parsererror').length) throw new Error('Invalid PVD XML');
  return Array.from(doc.getElementsByTagName('DataSet')).map((el) => ({
    timestep: Number(el.getAttribute('timestep') || 0),
    file: el.getAttribute('file') || '',
  }));
}
