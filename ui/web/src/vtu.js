// Parses ASCII VTU (FrameStaging.cpp format) into typed arrays.
function section(doc, tag) {
  return doc.getElementsByTagName(tag)[0] || null;
}

function arrays(parent) {
  const out = {};
  if (!parent) return out;
  for (const el of parent.getElementsByTagName('DataArray')) {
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
  const points = arrays(section(doc, 'Points'))[''];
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
