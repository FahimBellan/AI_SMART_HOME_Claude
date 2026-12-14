/* Domi Home web UI. Plain JavaScript, no build step, no external libraries.
 * Talks to the Domi Hub REST API (/api/v1, docs/06_REST_API.md) and keeps
 * itself up to date with the server-sent event stream (/api/v1/events). */
'use strict';

const S = {
  token: localStorage.getItem('domi_token') || '',
  devices: [], pending: [], rooms: [], bindings: [], scenes: [], automations: [],
  faults: [], images: [], jobs: [], system: {}, tab: 'home', es: null,
};
const $ = (sel, el = document) => el.querySelector(sel);
const $$ = (sel, el = document) => [...el.querySelectorAll(sel)];
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const KIND_ICON = { light: '💡', socket: '🔌', fan: '🌀', pump: '💧', boiler: '🔥', shutter_up: '⬆', shutter_down: '⬇', door: '🚪', other: '⏻' };
const SENSOR_UNIT = { light: ' lx', temperature: ' °C', humidity: ' %', power: ' W' };

/* ------------------------------------------------------------------ API */
async function api(method, path, body, raw) {
  const opt = { method, headers: {} };
  if (S.token) opt.headers.Authorization = 'Bearer ' + S.token;
  if (body !== undefined) {
    if (raw) { opt.body = body; opt.headers['Content-Type'] = 'application/octet-stream'; }
    else { opt.body = JSON.stringify(body); opt.headers['Content-Type'] = 'application/json'; }
  }
  const r = await fetch('/api/v1' + path, opt);
  if (r.status === 401) { showLogin(); throw new Error('API token required'); }
  const txt = await r.text();
  let j = null;
  try { j = txt ? JSON.parse(txt) : null; } catch { j = { error: txt }; }
  if (!r.ok) throw new Error((j && j.error) || r.statusText);
  return j;
}
function toast(msg, err) {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast' + (err ? ' err' : '');
  clearTimeout(t._h);
  t._h = setTimeout(() => t.classList.add('hidden'), err ? 6000 : 2500);
}
async function act(fn, okMsg) {
  try { const r = await fn(); if (okMsg) toast(okMsg); return r; } catch (e) { toast(e.message, true); return null; }
}

/* ------------------------------------------------------------------ helpers */
const dev = (id) => S.devices.find((d) => d.id === id);
const devName = (id) => (dev(id) ? dev(id).name : 'device ' + id);
const roomName = (id) => (S.rooms.find((r) => r.id === id) || {}).name || id || 'No room';
const outName = (d, p) => { const o = (dev(d) || { outputs: [] }).outputs.find((x) => x.port === p); return o ? o.name : 'output ' + (p + 1); };
const inName = (d, i) => { const x = (dev(d) || { inputs: [] }).inputs.find((y) => y.index === i); return x ? x.name : 'button ' + (i + 1); };
const fmtTime = (ms) => (ms ? new Date(ms).toLocaleString() : '-');
const verNum = (v) => v.split('.').reduce((a, x) => a * 256 + Number(x), 0);
function options(list, sel) {
  return list.map(([v, t]) => `<option value="${esc(v)}" ${String(v) === String(sel) ? 'selected' : ''}>${esc(t)}</option>`).join('');
}
const deviceOptions = (pred, sel) => options(S.devices.filter(pred).map((d) => [d.id, `${d.name} (${d.id})`]), sel);
const roomOptions = (sel) => options([['', '- none -'], ...S.rooms.map((r) => [r.id, r.name])], sel);

/* ------------------------------------------------------------------ dialog */
function dialog(title, html, onOk, okText = 'Save') {
  const dlg = $('#dlg');
  $('#dlg-title').textContent = title;
  $('#dlg-body').innerHTML = html;
  $('#dlg-ok').textContent = okText;
  dlg.onclose = null;
  $('#dlg-form').onsubmit = async (ev) => {
    if (ev.submitter && ev.submitter.value === 'cancel') return;
    ev.preventDefault();
    const fd = Object.fromEntries(new FormData($('#dlg-form')));
    const ok = await act(() => onOk(fd, $('#dlg-body')));
    if (ok !== null) { dlg.close(); refresh(); }
  };
  dlg.showModal();
}
function showLogin() {
  const d = $('#login');
  if (d.open) return;
  d.showModal();
}
$('#login-form').onsubmit = () => {
  S.token = $('#login-token').value.trim();
  localStorage.setItem('domi_token', S.token);
  connectEvents();
  refresh();
};

/* ------------------------------------------------------------------ data */
async function refresh() {
  try {
    const [devices, pending, rooms, bindings, scenes, automations, faults, system] = await Promise.all([
      api('GET', '/devices'), api('GET', '/pending'), api('GET', '/rooms'), api('GET', '/bindings'),
      api('GET', '/scenes'), api('GET', '/automations'), api('GET', '/faults' + ($('#fault-all').checked ? '' : '?active=1')),
      api('GET', '/system')]);
    Object.assign(S, { devices, pending, rooms, bindings, scenes, automations, faults, system });
    if (S.tab === 'firmware') { S.images = await api('GET', '/firmware'); S.jobs = await api('GET', '/firmware/jobs'); }
    render();
  } catch (e) { if (!/token/.test(e.message)) toast('Hub not reachable: ' + e.message, true); }
}
let refreshTimer = null;
const refreshSoon = () => { clearTimeout(refreshTimer); refreshTimer = setTimeout(refresh, 250); };

function connectEvents() {
  if (S.es) S.es.close();
  const url = '/api/v1/events' + (S.token ? '?token=' + encodeURIComponent(S.token) : '');
  const es = new EventSource(url);
  S.es = es;
  es.onopen = () => $('#conn').classList.add('ok');
  es.onerror = () => $('#conn').classList.remove('ok');
  es.addEventListener('output', (e) => {
    const m = JSON.parse(e.data);
    const d = dev(m.device);
    const o = d && d.outputs.find((x) => x.port === m.port);
    if (o) { o.state = m.state; renderHome(); }
  });
  es.addEventListener('sensor', (e) => {
    const m = JSON.parse(e.data);
    const d = dev(m.device);
    const s = d && d.sensors.find((x) => x.index === m.index);
    if (s) { s.value = m.value; s.valid = true; renderHome(); } else refreshSoon();
  });
  for (const t of ['device', 'device_added', 'device_removed', 'pairing_request', 'fault', 'firmware_job', 'firmware', 'firmware_available', 'automation']) {
    es.addEventListener(t, refreshSoon);
  }
  es.addEventListener('notification', (e) => toast(JSON.parse(e.data).message || 'Notification'));
}

/* ------------------------------------------------------------------ render */
function render() {
  const np = S.pending.length, nf = S.faults.filter((f) => !f.acked).length;
  $('#pending-badge').textContent = np; $('#pending-badge').classList.toggle('hidden', !np);
  $('#fault-badge').textContent = nf; $('#fault-badge').classList.toggle('hidden', !nf);
  renderHome(); renderDevices(); renderBindings(); renderScenes(); renderAutomations(); renderFirmware(); renderSystem();
}

function renderHome() {
  $('#scene-bar').innerHTML = S.scenes.map((s) => `<button data-scene="${s.id}">▶ ${esc(s.name)}</button>`).join('');
  const groups = new Map();
  const add = (room, html) => { if (!groups.has(room)) groups.set(room, []); groups.get(room).push(html); };
  for (const d of S.devices) {
    for (const o of d.outputs) {
      if (o.hidden) continue;
      const cls = ['tile', o.state ? 'on' : '', d.online ? '' : 'offline'].join(' ');
      add(o.room || d.room, `<div class="${cls}" data-dev="${d.id}" data-port="${o.port}">
        <div class="icon">${KIND_ICON[o.kind] || KIND_ICON.other}</div>
        <div><div class="name">${esc(o.name)}</div><div class="sub">${d.online ? (o.state ? 'On' : 'Off') : 'Offline'}${o.auto_off_s ? ' · auto-off ' + o.auto_off_s + 's' : ''}</div></div></div>`);
    }
    for (const s of d.sensors) {
      const v = s.valid ? (s.kind === 'motion' ? (s.value ? 'Motion' : 'Clear') : (s.kind === 'contact' ? (s.value ? 'Open' : 'Closed')
        : Number(s.value).toFixed(s.scale < 0 ? -s.scale : 0) + (SENSOR_UNIT[s.kind] || ''))) : '-';
      add(d.room, `<div class="tile sensor ${d.online ? '' : 'offline'}"><div class="sub">${esc(s.name)}</div><div class="value">${esc(v)}</div><div class="sub">${esc(d.name)}</div></div>`);
    }
  }
  const order = [...S.rooms.map((r) => r.id), ...[...groups.keys()].filter((k) => !S.rooms.some((r) => r.id === k))];
  $('#rooms').innerHTML = order.filter((r) => groups.has(r)).map((r) =>
    `<div class="room"><h2>${esc(roomName(r))}</h2><div class="tiles">${groups.get(r).join('')}</div></div>`).join('')
    || '<p class="hint">No devices yet. Power a Domi device on the bus and add it under Devices.</p>';
}

function statusPill(d) {
  if (!d.online) return '<span class="pill err">offline</span>';
  if (d.last_error) return '<span class="pill warn">online</span>';
  return '<span class="pill ok">online</span>';
}
function renderDevices() {
  $('#pending').innerHTML = S.pending.map((p) => `<div class="card pending-card">
      <div><h4>New ${esc(p.type)} found</h4><div class="desc">${esc(p.part_number)} · serial ${esc(p.serial)} · firmware ${esc(p.fw_version)} ·
      ${p.outputs} outputs, ${p.inputs} inputs, ${p.sensors} sensors · via ${esc(p.link)}</div></div>
      <div class="row">${p.adopting ? '<span class="pill info">adding…</span>' :
      `<button class="primary" data-adopt="${p.temp_id}">Add</button><button data-reject="${p.temp_id}">Ignore</button>`}</div></div>`).join('');
  $('#device-table tbody').innerHTML = S.devices.map((d) => `<tr>
      <td>${d.id}</td><td>${esc(d.name)}</td><td>${esc(d.type)}</td><td>${esc(roomName(d.room))}</td><td>${esc(d.part_number)}</td>
      <td>${esc(d.fw_version)}</td><td>${statusPill(d)}</td>
      <td class="actions"><button class="small" data-edit-dev="${d.id}">Edit</button>
      <button class="small" data-identify="${d.id}" title="Blink the device">Identify</button>
      <button class="small" data-diag="${d.id}">Info</button></td></tr>`).join('');
}

function renderBindings() {
  $('#binding-table tbody').innerHTML = S.bindings.map((b) => `<tr>
    <td>${esc(devName(b.source.device))} · ${esc(inName(b.source.device, b.source.input))}</td><td>${esc(b.source.event)}</td>
    <td>${esc(devName(b.target.device))} · ${esc(outName(b.target.device, b.target.port))}</td>
    <td>${esc(b.action)}${b.action === 'pulse' ? ' ' + b.pulse_ms + ' ms' : ''}</td><td>${b.led >= 0 ? b.led + 1 : '-'}</td>
    <td>${b.enabled ? '✔' : '–'}</td>
    <td class="actions"><button class="small" data-edit-binding="${b.id}">Edit</button><button class="small danger" data-del-binding="${b.id}">Delete</button></td></tr>`).join('')
    || '<tr><td colspan="7" class="hint">No bindings yet.</td></tr>';
}

function renderScenes() {
  $('#scene-list').innerHTML = S.scenes.map((s) => `<div class="card"><h4>${esc(s.name)}</h4>
    <div class="desc">${s.actions.map((a) => `${esc(outName(a.device, a.port))} → ${esc(a.state)}`).join(', ') || 'no actions'}</div>
    <div class="row"><button class="primary" data-scene="${s.id}">Run</button><button data-edit-scene="${s.id}">Edit</button>
    <button class="danger" data-del-scene="${s.id}">Delete</button></div></div>`).join('') || '<p class="hint">No scenes yet.</p>';
}

function describeTrigger(t) {
  switch (t.type) {
    case 'sensor': return `when ${devName(t.device)} sensor ${t.sensor + 1} ${t.op} ${t.value}`;
    case 'time': return `at ${t.at}` + (t.days ? ' on ' + t.days.map((d) => 'SMTWTFS'[d]).join('') : ' every day');
    case 'input': return `when ${inName(t.device, t.input ?? 0)} on ${devName(t.device)} is ${t.event || 'click'}ed`;
    case 'output': return `when ${outName(t.device, t.port)} turns ${t.state === false ? 'off' : 'on'}`;
    case 'device_offline': return `when ${devName(t.device)} goes offline`;
    default: return JSON.stringify(t);
  }
}
function renderAutomations() {
  $('#automation-list').innerHTML = S.automations.map((a) => `<div class="card"><h4>${esc(a.name)} ${a.enabled ? '' : '<span class="pill">disabled</span>'}</h4>
    <div class="desc">${esc(describeTrigger(a.trigger))}${a.conditions.length ? ', if ' + a.conditions.length + ' condition(s)' : ''},
    then ${a.actions.length} action(s). Last run: ${fmtTime(a.last_fired_ms)}</div>
    <div class="row"><button data-edit-auto="${a.id}">Edit</button><button data-toggle-auto="${a.id}">${a.enabled ? 'Disable' : 'Enable'}</button>
    <button class="danger" data-del-auto="${a.id}">Delete</button></div></div>`).join('') || '<p class="hint">No automations yet.</p>';
}

function bestImage(d) {
  return S.images.filter((i) => i.device_type === d.type && (!i.part_number || d.part_number.startsWith(i.part_number)))
    .sort((a, b) => verNum(b.version) - verNum(a.version))[0];
}
function renderFirmware() {
  $('#fw-devices tbody').innerHTML = S.devices.filter((d) => d.driver === 'domibus').map((d) => {
    const img = bestImage(d), job = S.jobs.find((j) => j.device === d.id && !['done', 'failed', 'cancelled'].includes(j.state));
    const lastJob = S.jobs.filter((j) => j.device === d.id).slice(-1)[0];
    let upd = '';
    if (job) upd = `<div class="progress"><div style="width:${job.progress}%"></div></div> ${esc(job.state)} <button class="small" data-fw-cancel="${d.id}">Cancel</button>`;
    else if (img && verNum(img.version) > verNum(d.fw_version)) upd = `<button class="small primary" data-fw-update="${d.id}" ${d.online ? '' : 'disabled'}>Update to ${esc(img.version)}</button>`;
    else upd = '<span class="pill ok">up to date</span>';
    if (!job && lastJob && lastJob.state === 'failed') upd += ` <span class="pill err" title="${esc(lastJob.message)}">last update failed</span>`;
    return `<tr><td>${esc(d.name)}</td><td>${esc(d.type)}</td><td>${esc(d.part_number)}</td><td>${esc(d.fw_version)}</td><td>${img ? esc(img.version) : '-'}</td><td>${upd}</td></tr>`;
  }).join('');
  $('#fw-images tbody').innerHTML = S.images.map((i) => `<tr><td>${esc(i.file)}</td><td>${esc(i.device_type)}</td><td>${esc(i.part_number || 'any')}</td>
    <td>${esc(i.version)}</td><td>${(i.size / 1024).toFixed(1)} KB</td><td>${fmtTime(i.build_time * 1000)}</td></tr>`).join('')
    || '<tr><td colspan="6" class="hint">No images. Upload a .dfw file or use "Check online".</td></tr>';
}

function renderSystem() {
  const s = S.system;
  const bus = s.bus || {};
  $('#sys-info').innerHTML = [
    ['Version', s.version], ['Hub id', s.hub_id], ['Uptime', s.uptime_s !== undefined ? Math.floor(s.uptime_s / 3600) + ' h ' + Math.floor(s.uptime_s % 3600 / 60) + ' min' : '-'],
    ['Devices', `${s.devices_online ?? '-'} of ${s.devices ?? '-'} online`], ['Bus links', (bus.links || []).map((l) => `${l.name} ${l.up ? '✔' : '✖'}`).join(', ') || '-'],
    ['Frames rx / tx', `${bus.frames_rx ?? '-'} / ${bus.frames_tx ?? '-'}`], ['CRC errors', bus.crc_errors ?? '-'], ['Timeouts / retries', `${bus.timeouts ?? '-'} / ${bus.retries ?? '-'}`],
  ].map(([k, v]) => `<dt>${esc(k)}</dt><dd>${esc(v)}</dd>`).join('');
  $('#room-list').innerHTML = S.rooms.map((r) => `<li><span>${esc(r.name)} <span class="hint">floor ${r.floor}</span></span><button class="small danger" data-del-room="${esc(r.id)}">Delete</button></li>`).join('');
  const sev = { critical: 'err', high: 'err', medium: 'warn', low: 'info', info: 'info' };
  $('#fault-table tbody').innerHTML = S.faults.map((f) => `<tr><td>${fmtTime(f.last_ms)}</td><td><span class="pill ${sev[f.severity] || ''}">${esc(f.severity)}</span></td>
    <td>${f.device ? esc(devName(f.device)) : 'hub'}</td><td><b>${esc(f.name)}</b><div class="hint">${esc(f.message)}</div></td><td>${f.count}</td>
    <td class="actions">${f.acked ? '' : `<button class="small" data-ack="${f.id}">Acknowledge</button>`}</td></tr>`).join('')
    || '<tr><td colspan="6" class="hint">No faults. Everything is working.</td></tr>';
}
async function loadLog() {
  const lines = await act(() => api('GET', '/logs?lines=400&level=' + $('#log-level').value));
  if (lines) { const el = $('#log'); el.textContent = lines.join('\n'); el.scrollTop = el.scrollHeight; }
}

/* ------------------------------------------------------------------ editors */
function editDevice(id) {
  const d = dev(id);
  const outs = d.outputs.map((o) => `<tr><td>${o.port + 1}</td><td><input name="o${o.port}_name" value="${esc(o.name)}"></td>
    <td><select name="o${o.port}_kind">${options(Object.keys(KIND_ICON).map((k) => [k, k]), o.kind)}</select></td>
    <td><select name="o${o.port}_room">${roomOptions(o.room)}</select></td>
    <td><input name="o${o.port}_auto" type="number" min="0" value="${o.auto_off_s}" style="width:80px" title="auto-off seconds, 0 = none"></td>
    <td><select name="o${o.port}_il">${options([[-1, '-'], ...d.outputs.filter((x) => x.port !== o.port).map((x) => [x.port, x.port + 1])], o.interlock_with)}</select></td>
    <td><input type="checkbox" name="o${o.port}_def" ${o.default_on ? 'checked' : ''} title="on after power-up"></td>
    <td><input type="checkbox" name="o${o.port}_hid" ${o.hidden ? 'checked' : ''}></td></tr>`).join('');
  const ins = d.inputs.map((i) => `<div class="field"><span>Button ${i.index + 1}</span><input name="i${i.index}" value="${esc(i.name)}"></div>`).join('');
  dialog(`Device ${d.id} · ${d.type}`, `
    <div class="field-row"><label class="field"><span>Name</span><input name="name" value="${esc(d.name)}" required></label>
    <label class="field"><span>Room</span><select name="room">${roomOptions(d.room)}</select></label></div>
    ${outs ? `<h3>Outputs</h3><div style="overflow-x:auto"><table class="list"><thead><tr><th>#</th><th>Name</th><th>Kind</th><th>Room</th><th>Auto-off s</th><th>Interlock</th><th>Default on</th><th>Hide</th></tr></thead><tbody>${outs}</tbody></table></div>` : ''}
    ${ins ? `<h3>Buttons</h3><div class="field-row">${ins}</div>` : ''}
    <h3>Maintenance</h3><div class="row"><button type="button" data-reboot="${d.id}">Reboot</button>
    <button type="button" data-errors="${d.id}">Error log</button><button type="button" class="danger" data-remove="${d.id}">Remove device</button></div>`,
  async (f) => {
    await api('PATCH', `/devices/${id}`, { name: f.name, room: f.room });
    for (const o of d.outputs) {
      const p = o.port;
      await api('PATCH', `/devices/${id}/outputs/${p}`, {
        name: f[`o${p}_name`], kind: f[`o${p}_kind`], room: f[`o${p}_room`], auto_off_s: Number(f[`o${p}_auto`] || 0),
        interlock_with: Number(f[`o${p}_il`]), default_on: !!f[`o${p}_def`], hidden: !!f[`o${p}_hid`] });
    }
    for (const i of d.inputs) if (f[`i${i.index}`] !== i.name) await api('PATCH', `/devices/${id}/inputs/${i.index}`, { name: f[`i${i.index}`] });
    toast('Saved');
  });
}

function editBinding(b) {
  b = b || { enabled: true, source: { device: '', input: 0, event: 'click' }, target: { device: '', port: 0 }, action: 'toggle', pulse_ms: 1000, led: -1 };
  const srcs = (x) => x.inputs.length > 0, dsts = (x) => x.outputs.length > 0;
  dialog(b.id ? 'Edit binding' : 'New binding', `
    <div class="field-row"><label class="field"><span>Button device</span><select name="sd" id="b-sd" required>${deviceOptions(srcs, b.source.device)}</select></label>
    <label class="field"><span>Button</span><select name="si" id="b-si"></select></label>
    <label class="field"><span>Event</span><select name="ev">${options([['click', 'click'], ['long_press', 'long press'], ['double', 'double click'], ['press', 'press'], ['release', 'release']], b.source.event)}</select></label></div>
    <div class="field-row"><label class="field"><span>Relay device</span><select name="td" id="b-td" required>${deviceOptions(dsts, b.target.device)}</select></label>
    <label class="field"><span>Output</span><select name="tp" id="b-tp"></select></label>
    <label class="field"><span>Action</span><select name="action">${options([['toggle', 'toggle'], ['on', 'on'], ['off', 'off'], ['pulse', 'pulse']], b.action)}</select></label></div>
    <div class="field-row"><label class="field"><span>Pulse ms</span><input name="pulse_ms" type="number" min="50" value="${b.pulse_ms}"></label>
    <label class="field"><span>Status LED on the key (0 = none)</span><input name="led" type="number" min="0" max="16" value="${b.led + 1}"></label>
    <label class="check"><input type="checkbox" name="enabled" ${b.enabled ? 'checked' : ''}> enabled</label></div>`,
  (f) => {
    const body = { enabled: !!f.enabled, source: { device: Number(f.sd), input: Number(f.si), event: f.ev },
      target: { device: Number(f.td), port: Number(f.tp) }, action: f.action, pulse_ms: Number(f.pulse_ms), led: Number(f.led) - 1 };
    return b.id ? api('PUT', '/bindings/' + b.id, body) : api('POST', '/bindings', body);
  });
  const fillIn = () => { const d = dev(Number($('#b-sd').value)); $('#b-si').innerHTML = options((d ? d.inputs : []).map((i) => [i.index, i.name]), b.source.input); };
  const fillOut = () => { const d = dev(Number($('#b-td').value)); $('#b-tp').innerHTML = options((d ? d.outputs : []).map((o) => [o.port, o.name]), b.target.port); };
  $('#b-sd').onchange = fillIn; $('#b-td').onchange = fillOut; fillIn(); fillOut();
}

function editScene(s) {
  s = s || { name: '', actions: [] };
  const rows = [];
  for (const d of S.devices) for (const o of d.outputs) {
    const a = s.actions.find((x) => x.device === d.id && x.port === o.port);
    rows.push(`<tr><td>${esc(d.name)}</td><td>${esc(o.name)}</td><td><select name="a_${d.id}_${o.port}">${options([['', 'unchanged'], ['on', 'on'], ['off', 'off'], ['toggle', 'toggle']], a ? a.state : '')}</select></td></tr>`);
  }
  dialog(s.id ? 'Edit scene' : 'New scene', `<label class="field"><span>Name</span><input name="name" value="${esc(s.name)}" required></label>
    <div style="max-height:50vh;overflow:auto"><table class="list"><thead><tr><th>Device</th><th>Output</th><th>State</th></tr></thead><tbody>${rows.join('')}</tbody></table></div>`,
  (f) => {
    const actions = Object.entries(f).filter(([k, v]) => k.startsWith('a_') && v).map(([k, v]) => { const [, d, p] = k.split('_'); return { device: Number(d), port: Number(p), state: v }; });
    const body = { name: f.name, actions };
    return s.id ? api('PUT', '/scenes/' + s.id, body) : api('POST', '/scenes', body);
  });
}

const AUTO_TEMPLATES = {
  'Motion light at night': { name: 'Hall light on motion at night', trigger: { type: 'sensor', device: 0, sensor: 1, op: '==', value: 1 },
    conditions: [{ type: 'time_between', from: '18:00', to: '06:00' }], actions: [{ type: 'set', device: 0, port: 0, state: 'on' }, { type: 'delay', ms: 120000 }, { type: 'set', device: 0, port: 0, state: 'off' }], cooldown_s: 0 },
  'Daily schedule': { name: 'Garden lights at 19:30', trigger: { type: 'time', at: '19:30', days: [0, 1, 2, 3, 4, 5, 6] }, conditions: [], actions: [{ type: 'set', device: 0, port: 0, state: 'on' }] },
  'Dark outside': { name: 'Porch light when dark', trigger: { type: 'sensor', device: 0, sensor: 0, op: '<', value: 50 }, conditions: [], actions: [{ type: 'set', device: 0, port: 0, state: 'on' }], cooldown_s: 600 },
  'Long press = all off': { name: 'All off from the door', trigger: { type: 'input', device: 0, input: 0, event: 'long_press' }, conditions: [], actions: [{ type: 'scene', scene: 1 }] },
  'Alert when offline': { name: 'Relay panel offline', trigger: { type: 'device_offline', device: 0 }, conditions: [], actions: [{ type: 'notify', message: 'Relay panel is offline' }] },
};
function editAutomation(a) {
  const base = a ? { ...a } : AUTO_TEMPLATES['Daily schedule'];
  delete base.last_fired_ms;
  dialog(a ? 'Edit automation' : 'New automation', `
    ${a ? '' : `<div class="row" style="margin-bottom:10px">${Object.keys(AUTO_TEMPLATES).map((k) => `<button type="button" class="small" data-tpl="${esc(k)}">${esc(k)}</button>`).join('')}</div>`}
    <p class="hint">Device ids are in the Devices tab; ports, sensors and buttons count from 0. Triggers: sensor, time, input, output, device_offline.
    Conditions: sensor, time_between, output. Actions: set, pulse, scene, delay, notify. See docs/05_Automations.md.</p>
    <textarea name="json" id="auto-json" spellcheck="false">${esc(JSON.stringify(base, null, 2))}</textarea>`,
  (f) => {
    let body;
    try { body = JSON.parse(f.json); } catch (e) { throw new Error('Invalid JSON: ' + e.message); }
    return a ? api('PUT', '/automations/' + a.id, body) : api('POST', '/automations', body);
  });
  $$('[data-tpl]').forEach((b) => (b.onclick = () => { $('#auto-json').value = JSON.stringify(AUTO_TEMPLATES[b.dataset.tpl], null, 2); }));
}

function adoptDialog(p) {
  dialog(`Add ${p.type} ${p.serial}`, `<div class="field-row"><label class="field"><span>Name</span><input name="name" value="${esc(p.part_number)}" required></label>
    <label class="field"><span>Room</span><select name="room">${roomOptions('')}</select></label></div>
    <p class="hint">The device's status LED blinks quickly while it waits. Adding it assigns a bus address and stores it in the device.</p>`,
  (f) => api('POST', `/pending/${p.temp_id}/adopt`, { name: f.name, room: f.room }), 'Add');
}

/* ------------------------------------------------------------------ events */
document.addEventListener('click', async (e) => {
  const t = e.target.closest('button, .tile');
  if (!t) return;
  const ds = t.dataset;
  if (t.matches('nav button')) {
    S.tab = ds.tab;
    $$('nav button').forEach((b) => b.classList.toggle('active', b === t));
    $$('.tab').forEach((s) => s.classList.toggle('active', s.id === 'tab-' + S.tab));
    if (S.tab === 'firmware' || S.tab === 'system') refresh();
    if (S.tab === 'system') loadLog();
    return;
  }
  if (t.classList.contains('tile') && ds.dev && !t.classList.contains('offline')) {
    t.classList.add('busy');
    await act(() => api('POST', `/devices/${ds.dev}/outputs/${ds.port}`, { state: 'toggle' }));
    t.classList.remove('busy');
    return;
  }
  if (ds.scene) return act(() => api('POST', `/scenes/${ds.scene}/run`), 'Scene started');
  if (ds.adopt) return adoptDialog(S.pending.find((p) => String(p.temp_id) === ds.adopt));
  if (ds.reject) { await act(() => api('DELETE', '/pending/' + ds.reject)); return refresh(); }
  if (ds.editDev) return editDevice(Number(ds.editDev));
  if (ds.identify) return act(() => api('POST', `/devices/${ds.identify}/identify`), 'Device is blinking');
  if (ds.diag) {
    const r = await act(() => api('GET', `/devices/${ds.diag}/diagnostics`));
    if (r) dialog('Diagnostics', `<pre class="log">${esc(JSON.stringify(r, null, 2))}</pre>`, async () => true, 'Close');
    return;
  }
  if (ds.reboot) return act(() => api('POST', `/devices/${ds.reboot}/reboot`), 'Rebooting');
  if (ds.errors) {
    const r = await act(() => api('GET', `/devices/${ds.errors}/errors`));
    if (r) { $('#dlg').close(); dialog('Device error log', `<pre class="log">${esc(JSON.stringify(r, null, 2))}</pre>`, () => api('DELETE', `/devices/${ds.errors}/errors`), 'Clear log'); }
    return;
  }
  if (ds.remove) {
    if (!confirm('Remove this device? It will be factory-reset and must be added again.')) return;
    $('#dlg').close();
    await act(() => api('DELETE', '/devices/' + ds.remove), 'Device removed');
    return refresh();
  }
  if (t.id === 'add-binding') return editBinding();
  if (ds.editBinding) return editBinding(S.bindings.find((b) => String(b.id) === ds.editBinding));
  if (ds.delBinding) { if (confirm('Delete this binding?')) { await act(() => api('DELETE', '/bindings/' + ds.delBinding)); refresh(); } return; }
  if (t.id === 'add-scene') return editScene();
  if (ds.editScene) return editScene(S.scenes.find((s) => String(s.id) === ds.editScene));
  if (ds.delScene) { if (confirm('Delete this scene?')) { await act(() => api('DELETE', '/scenes/' + ds.delScene)); refresh(); } return; }
  if (t.id === 'add-automation') return editAutomation();
  if (ds.editAuto) return editAutomation(S.automations.find((a) => String(a.id) === ds.editAuto));
  if (ds.toggleAuto) {
    const a = S.automations.find((x) => String(x.id) === ds.toggleAuto);
    const body = { ...a, enabled: !a.enabled };
    delete body.last_fired_ms;
    await act(() => api('PUT', '/automations/' + a.id, body));
    return refresh();
  }
  if (ds.delAuto) { if (confirm('Delete this automation?')) { await act(() => api('DELETE', '/automations/' + ds.delAuto)); refresh(); } return; }
  if (ds.fwUpdate) { await act(() => api('POST', `/devices/${ds.fwUpdate}/firmware`, {}), 'Update started'); return refresh(); }
  if (ds.fwCancel) { await act(() => api('DELETE', `/devices/${ds.fwCancel}/firmware`)); return refresh(); }
  if (t.id === 'fw-check') return act(() => api('POST', '/firmware/check'), 'Checking for updates…');
  if (ds.ack) { await act(() => api('POST', `/faults/${ds.ack}/ack`)); return refresh(); }
  if (t.id === 'ack-all') { await act(() => api('POST', '/faults/ack_all')); return refresh(); }
  if (ds.delRoom) { await act(() => api('DELETE', '/rooms/' + ds.delRoom)); return refresh(); }
  if (t.id === 'log-refresh') return loadLog();
  if (t.id === 'logout') { localStorage.removeItem('domi_token'); S.token = ''; toast('Token removed'); }
});
$('#fw-upload').onchange = async (e) => {
  const f = e.target.files[0];
  if (!f) return;
  await act(async () => api('POST', '/firmware', new Uint8Array(await f.arrayBuffer()), true), 'Firmware uploaded');
  e.target.value = '';
  refresh();
};
$('#room-form').onsubmit = async (e) => {
  e.preventDefault();
  const f = Object.fromEntries(new FormData(e.target));
  await act(() => api('POST', '/rooms', { name: f.name, floor: Number(f.floor || 0) }), 'Room added');
  e.target.reset();
  refresh();
};
$('#fault-all').onchange = refresh;
$('#log-level').onchange = loadLog;

connectEvents();
refresh();
setInterval(refresh, 30000); /* safety net if an event was missed */
