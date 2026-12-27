import test from 'node:test';
import assert from 'node:assert/strict';
import { DOMParser } from '@xmldom/xmldom';
import {
  SOLVER_MODES, COLLISION_MODELS, DT_SOURCES, FRICTION_LAWS, cleanScenarioPayload,
  hasDuplicateBodyIds, nextBodyId, calibrationMetaMap, applyCalibrationMeta,
  progressPercent, displayContacts,
} from '../src/ui-utils.js';

globalThis.DOMParser = DOMParser;
const { parseVtu, parsePvd } = await import('../src/vtu.js');

test('solver enum lists match the CLI/API contract', () => {
  assert.deepEqual(SOLVER_MODES, ['nogrid', 'regular', 'adaptive', 'reluctant']);
  assert.deepEqual(COLLISION_MODELS, ['sphere', 'convex', 'bruteforce', 'penalty', 'penalty-boundary-aware', 'hybrid', 'hybrid2d']);
  assert.deepEqual(DT_SOURCES, ['fixed', 'grid']);
  assert.deepEqual(FRICTION_LAWS, ['persistent', 'legacy']);
});

test('cleanScenarioPayload omits empty material but keeps valid references', () => {
  const sc = {
    bodies: [
      { type: 'sphere', id: 0, material: '' },
      { type: 'sphere', id: 1, material: 'wood' },
      { type: 'lattice', idStart: 2, count: [2, 2, 2], material: '' },
    ],
  };
  const cleaned = cleanScenarioPayload(sc);
  assert.equal('material' in cleaned.bodies[0], false);
  assert.equal(cleaned.bodies[1].material, 'wood');
  assert.equal('material' in cleaned.bodies[2], false);
  assert.equal('material' in sc.bodies[0], true); // does not mutate source
});

test('duplicate body ids include lattice ranges and C++ sequential auto IDs', () => {
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'lattice', idStart: 0, count: [2, 1, 1] }, { type: 'sphere', id: 0 },
  ] }), true);
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'lattice', idStart: 0, count: [2, 1, 1] }, { type: 'sphere', id: 2 },
  ] }), false);
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'lattice', idStart: 10, count: [2, 2, 2] }, { type: 'lattice', idStart: 17, count: [1, 1, 1] },
  ] }), true);
  // Omitted id takes the running nextId: [4, auto->5] is valid and next is 6.
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'sphere', id: 4 }, { type: 'sphere' },
  ] }), false);
  assert.equal(nextBodyId({ bodies: [{ type: 'sphere', id: 4 }, { type: 'sphere' }] }), 6);
  // Omitted id first (0) collides with explicit 0 later.
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'sphere' }, { type: 'sphere', id: 0 },
  ] }), true);
  // Lattice without idStart starts at running nextId (1 after explicit 0).
  assert.equal(hasDuplicateBodyIds({ bodies: [
    { type: 'sphere', id: 0 }, { type: 'lattice', count: [2, 1, 1] },
  ] }), false);
  assert.equal(nextBodyId({ bodies: [
    { type: 'sphere', id: 0 }, { type: 'lattice', count: [2, 1, 1] },
  ] }), 3);
  assert.equal(nextBodyId({ bodies: [
    { type: 'sphere', id: 4 }, { type: 'lattice', idStart: 10, count: [2, 2, 2] },
  ] }), 18);
  assert.equal(nextBodyId({ bodies: [] }), 0);
});

test('calibration metadata mapping and form application', () => {
  const templates = [
    { name: 'calibration/restitution_drop', calibration: { metric: 'summary.maxForce', vary: 'dashpot', bounds: [0.1, 0.9], samples: 5, target: 800, bodyId: 0 } },
    { name: 'spheres', scenario: {} },
  ];
  const map = calibrationMetaMap(templates);
  assert.deepEqual(Object.keys(map), ['restitution_drop']);
  const form = { template: 'restitution_drop', metric: 'restitution', vary: 'dashpot', lo: 0, hi: 1, samples: 2, target: 0.5, bodyId: 1 };
  applyCalibrationMeta(form, map.restitution_drop);
  assert.equal(form.metric, 'summary.maxForce');
  assert.deepEqual([form.lo, form.hi], [0.1, 0.9]);
  assert.equal(form.samples, 5);
  assert.equal(form.target, 800);
  assert.equal(form.bodyId, 0);
  assert.equal(applyCalibrationMeta(form, null), form);
});

test('progressPercent trusts 0-100 server values and clamps', () => {
  assert.equal(progressPercent(null), 0);
  assert.equal(progressPercent({ status: 'succeeded', progress: 0 }), 100);
  assert.equal(progressPercent({ status: 'running', progress: 1 }), 1);
  assert.equal(progressPercent({ status: 'running', progress: 0.62 }), 0.62);
  assert.equal(progressPercent({ status: 'running', progress: 150 }), 100);
  assert.equal(progressPercent({ status: 'running', progress: -5 }), 0);
  assert.equal(progressPercent({ status: 'running' }), 0);
});

test('displayContacts collapses endpoint copies but keeps manifold points', () => {
  const contact = { a: 1, b: 2, position: [0.5, 0.5, 0.5], normal: [0, 1, 0], depth: 0.001, manifoldId: 0 };
  const copy = { ...contact, a: 2, b: 1, normal: [0, -1, 0] };
  const otherManifold = { ...contact, manifoldId: 1 };
  const otherPos = { ...contact, position: [0.6, 0.5, 0.5] };
  const out = displayContacts({ contacts: [contact, copy, otherManifold, otherPos] });
  assert.equal(out.length, 3);
  assert.equal(displayContacts(null).length, 0);
});

test('parseVtu handles named Points, triangles and point/cell data', () => {
  const text = `<?xml version="1.0"?>
<VTKFile type="UnstructuredGrid"><UnstructuredGrid><Piece NumberOfPoints="3" NumberOfCells="1">
<Points><DataArray type="Float64" Name="Points" NumberOfComponents="3" format="ascii">0 0 0 1 0 0 0 1 0</DataArray></Points>
<Cells><DataArray type="Int64" Name="connectivity" format="ascii">0 1 2</DataArray>
<DataArray type="Int64" Name="offsets" format="ascii">3</DataArray>
<DataArray type="UInt8" Name="types" format="ascii">5</DataArray></Cells>
<PointData><DataArray type="Float64" Name="velocity" NumberOfComponents="3" format="ascii">0 1 2 3 4 5 6 7 8</DataArray>
<DataArray type="Int32" Name="body_id" format="ascii">7 7 7</DataArray></PointData>
<CellData><DataArray type="Int32" Name="global_id" format="ascii">7</DataArray></CellData>
</Piece></UnstructuredGrid></VTKFile>`;
  const v = parseVtu(text);
  assert.equal(v.nPoints, 3);
  assert.equal(v.nCells, 1);
  assert.deepEqual(Array.from(v.positions), [0, 0, 0, 1, 0, 0, 0, 1, 0]);
  assert.deepEqual(Array.from(v.triangles), [0, 1, 2]);
  assert.equal(v.pointData.body_id.data[0], 7);
  assert.equal(v.cellData.global_id.data[0], 7);
  assert.throws(() => parseVtu(text.replace('format="ascii"', 'format="binary"')), /ASCII required/);
});

test('parseVtu rejects malformed cells and out-of-range indices', () => {
  const base = `<VTKFile type="UnstructuredGrid"><UnstructuredGrid><Piece NumberOfPoints="3" NumberOfCells="1">
<Points><DataArray type="Float64" Name="Points" NumberOfComponents="3" format="ascii">0 0 0 1 0 0 0 1 0</DataArray></Points>
<Cells><DataArray type="Int64" Name="connectivity" format="ascii">0 1 9</DataArray>
<DataArray type="Int64" Name="offsets" format="ascii">3</DataArray>
<DataArray type="UInt8" Name="types" format="ascii">5</DataArray></Cells>
<PointData></PointData><CellData></CellData></Piece></UnstructuredGrid></VTKFile>`;
  assert.throws(() => parseVtu(base), /out of range/);
  assert.throws(() => parseVtu(base.replace('NumberOfPoints="3"', 'NumberOfPoints="2"')), /Points array length/);
  assert.throws(() => parseVtu(base.replace('>3<', '>99<')), /invalid offset/);
});

test('parsePvd returns timesteps and file links', () => {
  const pvd = `<VTKFile type="Collection"><Collection>
<DataSet timestep="0" file="geometry_0.vtu"/><DataSet timestep="0.001" file="geometry_10.vtu"/>
</Collection></VTKFile>`;
  assert.deepEqual(parsePvd(pvd), [
    { timestep: 0, file: 'geometry_0.vtu' },
    { timestep: 0.001, file: 'geometry_10.vtu' },
  ]);
  assert.throws(() => parsePvd('<VTKFile><Collection>'), /Invalid PVD XML/);
});
