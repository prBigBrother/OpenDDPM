// Explicit hardware check. Requires --allow-write; never part of ordinary tests.
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const root = path.resolve(__dirname, '..');
const HttpClient = require(path.join(root, 'local/homekit-check/node_modules/hap-controller/lib/transport/ip/http-client')).default;
const directory = path.join(root, 'local/esp32-monitor-2026-11-13');
const credentials = JSON.parse(fs.readFileSync(path.join(directory, 'controller-private.json')));
const monitorSerial = process.env.OPENDDPM_MONITOR_SERIAL?.trim();
assert(monitorSerial, 'Set OPENDDPM_MONITOR_SERIAL to the target display serial');
const base = `http://${credentials.LAST_IP}`;
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const type = value => parseInt(value.split('-')[0], 16);
async function api(endpoint, body, method) {
  const response = await fetch(base + endpoint, {method: method || (body ? 'POST' : 'GET'),
    headers: {Authorization: `Bearer ${credentials.API_TOKEN}`, 'Content-Type': 'application/json'},
    body: body === undefined ? undefined : JSON.stringify(body), signal: AbortSignal.timeout(20000), redirect: 'error'});
  const value = await response.json();
  if (!response.ok || value.ok === false) throw new Error(`Controller API ${endpoint}: HTTP ${response.status} ${value.error || ''}`);
  return value;
}
async function read(register) {
  let error;
  for (let attempt = 0; attempt < 3; attempt++) {
    try { return (await api('/api/v1/ddc', {version: 1, requestID: crypto.randomUUID(), operation: 'read', serial: monitorSerial, register})).value; }
    catch (failure) { error = failure; await delay(150); }
  }
  throw error;
}
async function state() {return {layout: await read(0xe9), main: (await read(0x60)) & 255, secondary: await read(0xe8)};}
async function wait(predicate) {
  const end = Date.now() + 12000;
  while (Date.now() < end) {if (await predicate()) return; await delay(250);}
  throw new Error('Timed out waiting for confirmed HomeKit state');
}
const getChar = (service, characteristicType) => service.characteristics.find(characteristic => type(characteristic.type) === characteristicType);
function checkInputs(database, rows) {
  assert.equal(database.accessories.length, 1);
  const services = database.accessories[0].services;
  const tv = services.find(service => type(service.type) === 0xd8);
  const inputs = services.filter(service => type(service.type) === 0xd9);
  assert(tv && inputs.length === rows.length);
  assert(!services.some(service => [0x43, 0x49].includes(type(service.type))), 'No light/switch placeholders');
  assert.deepEqual(new Set(tv.linked), new Set(inputs.map(input => input.iid)));
  const ids = new Map(inputs.map(input => [getChar(input, 0xe6).value, input]));
  for (const preset of rows) {
    const input = ids.get(preset.endpoint);
    assert.equal(input?.iid, 100 + preset.endpoint * 16);
    assert.equal(getChar(input, 0xe3).value, preset.name);
  }
  const order = Buffer.from(getChar(tv, 0x136).value, 'base64');
  const identifiers = [];
  for (let offset = 0; offset < order.length;) {
    const tag = order[offset++], length = order[offset++];
    assert(offset + length <= order.length);
    if (tag === 1) { assert.equal(length, 4); identifiers.push(order.readUInt32LE(offset)); }
    offset += length;
  }
  assert.deepEqual(identifiers, rows.map(row => row.endpoint));
  return {tv, inputs};
}
async function savePresets(rows, expectedRevision, serial) {
  return api('/api/v1/presets', {version: 1, requestID: crypto.randomUUID(), expectedRevision, serial,
    presets: rows.map(({id, name, layout, main, secondary}) => ({id, name, layout, main, secondary}))}, 'PUT');
}
async function main() {
  assert(process.argv.includes('--allow-write'), 'Pass --allow-write to authorize temporary pairing and reversible preset changes');
  const pairing = await api('/api/v1/homekit/pairing');
  assert.equal(pairing.protocol, 'homekit');
  assert.equal(pairing.paired, false, 'Already paired: never remove an owner pairing for a test');
  const model = await api('/api/v1/homekit/model');
  const stored = await api('/api/v1/presets');
  const original = await state();
  const client = new HttpClient(pairing.accessoryID, credentials.LAST_IP, 5556, undefined, {usePersistentConnections: true});
  let longTerm, changed = false, storeChanged = false;
  try {
    await client.pairSetup(pairing.manualCode, 0); // Standard software-authenticated HAP, matching advertised ff=0.
    longTerm = client.getLongTermData();
    fs.writeFileSync(path.join(directory, 'homekit-test-pairing.json'), JSON.stringify(longTerm), {mode: 0o600});
    console.log('PASS: real HomeKit SRP pair-setup and encrypted pair-verify (private keys not printed)');
    const database = await client.getAccessories();
    fs.writeFileSync(path.join(directory, 'homekit-accessories-verified.json'), JSON.stringify(database, null, 2), {mode: 0o600});
    const {tv, inputs} = checkInputs(database, stored.presets);
    assert.equal(model.category, 31);
    assert.equal(getChar(tv, 0xe8).value, 1);
    console.log(`PASS: one Television, ${inputs.length} linked InputSource services, stable identifiers; no lamp/switch services`);
    const edited = structuredClone(stored.presets).reverse();
    edited[0].name += ' · check';
    edited.push({id: crypto.randomUUID(), name: 'Temporary HomeKit input', layout: 0, main: 15, secondary: 17});
    storeChanged = true;
    const changedStore = await savePresets(edited, stored.revision, stored.serial);
    const originalIDs = new Map(stored.presets.map(row => [row.id, row.endpoint]));
    for (const row of changedStore.presets) if (originalIDs.has(row.id)) assert.equal(row.endpoint, originalIDs.get(row.id));
    await wait(async () => {
      try { checkInputs(await client.getAccessories(), changedStore.presets); return true; } catch { return false; }
    });
    const restoredStore = await savePresets(stored.presets, changedStore.revision, stored.serial);
    assert.deepEqual(restoredStore.presets, stored.presets);
    await wait(async () => {
      try { checkInputs(await client.getAccessories(), stored.presets); return true; } catch { return false; }
    });
    storeChanged = false;
    console.log('PASS: create, rename, reorder and delete reflected in encrypted HAP database; original names/order/IDs restored');
    const target = stored.presets.find(preset => preset.layout === 0 && preset.main === 15 && !(original.layout === 0 && original.main === 15)) ||
      stored.presets.find(preset => preset.layout !== original.layout || preset.main !== original.main || (preset.layout && preset.secondary !== original.secondary));
    assert(target, 'Need a preset different from current state');
    changed = true;
    await client.setCharacteristics({[`1.${model.activeIdentifierIID}`]: target.endpoint});
    await wait(async () => {
      const result = await client.getCharacteristics([`1.${model.activeIdentifierIID}`]);
      return result.characteristics[0].status === 0 && result.characteristics[0].value === target.endpoint ||
        result.characteristics[0].status === undefined && result.characteristics[0].value === target.endpoint;
    });
    const actual = await state();
    assert.equal(actual.layout, target.layout);assert.equal(actual.main, target.main);
    if (target.layout) assert.equal(actual.secondary, target.secondary);
    console.log(`PASS: encrypted HomeKit ActiveIdentifier selected preset '${target.name}' and physical DDC state matched`);
    const originalPreset = stored.presets.find(preset => preset.layout === original.layout && preset.main === original.main && (!original.layout || preset.secondary === original.secondary));
    if (originalPreset) await client.setCharacteristics({[`1.${model.activeIdentifierIID}`]: originalPreset.endpoint});
    else await api('/api/v1/presets/apply', {version: 1, requestID: crypto.randomUUID(), serial: stored.serial, target: original});
    assert.deepEqual(await state(), original);
    changed = false;
    console.log('PASS: original physical monitor layout/inputs restored');
    fs.writeFileSync(path.join(directory, 'homekit-hardware-check.json'), JSON.stringify({passed: true, televisionCount: 1, inputCount: inputs.length, original, target: target.name, originalRestored: true}), {mode: 0o600});
  } finally {
    try {
      if (storeChanged) {
        const current = await api('/api/v1/presets');
        await savePresets(stored.presets, current.revision, stored.serial);
        console.log('Original preset list restored during cleanup');
      }
      if (changed) {
        await api('/api/v1/presets/apply', {version: 1, requestID: crypto.randomUUID(), serial: stored.serial, target: original});
        assert.deepEqual(await state(), original);
        console.log('Original monitor state restored during cleanup');
      }
    } finally {
      if (longTerm) {
        try {
          await client.removePairing(longTerm.iOSDevicePairingID);
          console.log('PASS: only the temporary test controller was removed; accessory ready for Apple Home');
        } finally { client.closePersistentConnection(); }
      }
    }
  }
}
main().catch(error => {console.error('ERROR:', error.message); process.exitCode = 1;});
