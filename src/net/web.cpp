#include "web.h"

#include "net/mqtt_bus.h"
#include "net/ota.h"
#include "platform/display.h"
#include "apps/presence/presence.h"
#include "data/glyphs.h"
#include "data/noto.h"

#include <Arduino.h>
#include <ArduinoJson.h>
#include <AsyncJson.h>
#include <ESPAsyncWebServer.h>
#include <ESPmDNS.h>
#include <Update.h>

namespace web {

static AsyncWebServer   s_server(80);
static AsyncEventSource s_events("/api/events");
static bool             s_started = false;

// Single-page UI. The Phosphor and Noto Emoji webfonts render the icon
// preview tiles on the phone with the same line art the device bakes from
// the canonical SVG / font sources.
static const char INDEX_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>presence-dial</title>
<link rel="stylesheet" href="https://unpkg.com/@phosphor-icons/web@2/src/regular/style.css">
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Noto+Emoji:wght@400;500&display=swap">
<style>
  :root {
    --bg: #0a0a0c; --card: #15151a; --card-border: #25252d;
    --input: #1c1c22; --text: #f0f0f2; --muted: #888893; --accent: #4a9eff;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font: 15px/1.5 -apple-system, BlinkMacSystemFont, "SF Pro Display", "Inter", system-ui, sans-serif;
    background: var(--bg); color: var(--text);
    min-height: 100vh;
    padding: 22px 14px 40px;
    max-width: 600px; margin: 0 auto;
    -webkit-font-smoothing: antialiased;
  }
  h1 { font-size: 22px; font-weight: 600; text-align: center; letter-spacing: -.4px; }
  .sub { font-size: 13px; color: var(--muted); text-align: center; margin-top: 4px; font-variant: small-caps; letter-spacing: 1px; }
  .preview-wrap { display: flex; justify-content: center; padding: 32px 0 20px; }
  .preview-disc {
    width: 240px; height: 240px; max-width: 100%;
    border-radius: 50%;
    background: #000;
    box-shadow: 0 12px 32px rgba(0,0,0,.6), inset 0 0 24px rgba(255,255,255,.025);
    overflow: hidden;
  }
  .preview-disc svg { width: 100%; height: 100%; display: block; }
  .arc-track { fill: none; stroke: #1d1825; stroke-width: 12; stroke-linecap: round; }
  .arc-heat  { fill: none; stroke-width: 12; stroke-linecap: round; transition: stroke 250ms; }
  .arc-tick  { fill: #322846; }
  #preview-status { transition: fill 200ms, opacity 600ms; }
  .noto-em { font-family: 'Noto Emoji', sans-serif; line-height: 1; display: inline-block; }
  .card {
    background: var(--card); border: 1px solid var(--card-border);
    border-radius: 14px; padding: 14px; margin-top: 16px;
  }
  .card-label { font-size: 11px; color: var(--muted); text-transform: uppercase; letter-spacing: 1px; margin-bottom: 10px; font-weight: 600; }
  .full-width-btn { width: 100%; margin-top: 10px; }
  .activity-row {
    display: flex; gap: 14px; align-items: center;
  }
  .activity-row .preview {
    width: 64px; height: 64px;
    background: #000; border-radius: 50%;
    display: flex; align-items: center; justify-content: center;
    flex-shrink: 0;
  }
  .activity-row .preview .ph,
  .activity-row .preview .noto-em { font-size: 42px; }
  .activity-row .meta { flex: 1; min-width: 0; }
  .activity-row .name {
    font-family: ui-monospace, SFMono-Regular, monospace;
    font-size: 13px; word-break: break-all;
  }
  .activity-row .hint { font-size: 11px; color: var(--muted); margin-top: 4px; }
  .activity-row .edit-btn {
    padding: 9px 14px; font: inherit; font-size: 13px;
    background: var(--input); color: var(--text);
    border: 1px solid var(--card-border); border-radius: 8px;
    cursor: pointer; flex-shrink: 0;
  }
  .activity-row .edit-btn:hover { border-color: var(--accent); }
  .slots { display: grid; grid-template-columns: repeat(3, 1fr); gap: 10px; margin-top: 6px; }
  .slot {
    background: var(--input); border: 1px solid var(--card-border);
    border-radius: 14px; padding: 12px 8px; text-align: center;
    cursor: pointer; transition: border-color 100ms, transform 80ms;
  }
  .slot:hover { border-color: var(--accent); }
  .slot:active { transform: scale(.96); }
  .slot .preview {
    width: 64px; height: 64px;
    background: #000; border-radius: 50%;
    margin: 0 auto 8px;
    display: flex; align-items: center; justify-content: center;
  }
  .slot .ph,
  .slot .noto-em { font-size: 40px; line-height: 1; }
  .slot .name {
    font-size: 11px; color: var(--muted);
    font-family: ui-monospace, SFMono-Regular, monospace;
    overflow: hidden; text-overflow: ellipsis; white-space: nowrap;
  }
  .slot .idx { font-size: 10px; color: #555; margin-top: 2px; }
  .setting-row {
    display: flex; align-items: center; gap: 12px;
    padding: 6px 0; flex-wrap: wrap;
  }
  .setting-row label { flex: 1; font-size: 14px; color: var(--text); }
  .setting-row input[type=range] { width: 160px; max-width: 60%; }
  .setting-row input[type=color] { flex-shrink: 0; }
  /* Tag next to each setting label so users know which settings propagate
     to the partner over MQTT and which stay on this device. */
  .scope {
    font-size: 9px; font-weight: 600; letter-spacing: .5px;
    padding: 2px 7px; border-radius: 10px;
    margin-left: 8px; vertical-align: 2px;
    text-transform: uppercase;
  }
  .scope.shared { background: #1e3a5f; color: #9cc8ff; }
  .scope.local  { background: #2a2530; color: var(--muted); }
  .kv-list { display: flex; flex-direction: column; }
  .kv-list .kv { display: flex; justify-content: space-between; padding: 5px 0; font-size: 13px; }
  .kv-list .k { color: var(--muted); }
  .kv-list .v { font-family: ui-monospace, SFMono-Regular, monospace; color: var(--text); font-variant-numeric: tabular-nums; }
  .ota-row { display: flex; gap: 10px; align-items: center; }
  .ota-row input[type=file] {
    flex: 1; min-width: 0;
    padding: 10px; font-size: 13px;
    color: var(--text);
    background: var(--input);
    border: 1px solid var(--card-border);
    border-radius: 8px;
  }
  .ota-row input[type=file]::-webkit-file-upload-button {
    background: var(--card-border); color: var(--text);
    border: none; border-radius: 6px; padding: 6px 10px; cursor: pointer;
    margin-right: 8px;
  }
  .ota-progress { display: flex; align-items: center; gap: 10px; margin-top: 10px; }
  .ota-progress progress { flex: 1; height: 14px; }
  .ota-progress span { font-family: ui-monospace,SFMono-Regular,monospace; font-size: 12px; min-width: 42px; text-align: right; color: var(--muted); }
  .ota-hint { font-size: 11px; color: var(--muted); margin-top: 8px; line-height: 1.4; }
  .modal {
    position: fixed; inset: 0;
    background: rgba(0,0,0,.85);
    display: none; align-items: flex-start; justify-content: center;
    padding: 20px 12px; overflow-y: auto; z-index: 100;
  }
  .modal.open { display: flex; }
  .modal-inner {
    background: var(--card); border: 1px solid var(--card-border);
    border-radius: 14px; padding: 16px;
    max-width: 540px; width: 100%;
  }
  .modal h2 { font-size: 18px; font-weight: 600; margin-bottom: 12px; }
  .preview-row {
    display: flex; align-items: center; gap: 14px;
    padding: 8px 0 14px;
    border-bottom: 1px solid var(--card-border); margin-bottom: 12px;
  }
  .preview-row .preview {
    width: 64px; height: 64px;
    background: #000; border-radius: 50%;
    display: flex; align-items: center; justify-content: center;
    flex-shrink: 0;
  }
  .preview-row .preview .ph,
  .preview-row .preview .noto-em { font-size: 42px; }
  .preview-meta { flex: 1; min-width: 0; }
  .preview-meta .name { font-family: ui-monospace; font-size: 13px; word-break: break-all; }
  .preview-meta .field-label { font-size: 11px; color: var(--muted); text-transform: uppercase; letter-spacing: .8px; margin-top: 4px; }
  input[type=color] {
    width: 44px; height: 36px; padding: 2px;
    background: var(--input); border: 1px solid var(--card-border);
    border-radius: 8px; cursor: pointer; flex-shrink: 0;
  }
  .picker-tabs {
    display: flex; gap: 4px;
    margin-bottom: 8px;
    padding: 3px;
    background: var(--input);
    border: 1px solid var(--card-border);
    border-radius: 8px;
  }
  .picker-tab {
    flex: 1;
    padding: 7px 6px;
    text-align: center;
    font: inherit; font-size: 12px; font-weight: 500;
    color: var(--muted);
    background: transparent;
    border: none; border-radius: 6px;
    cursor: pointer;
    transition: background 100ms, color 100ms;
  }
  .picker-tab.active { background: var(--card); color: var(--text); }
  .picker-tab .count { color: var(--muted); margin-left: 4px; font-variant-numeric: tabular-nums; }
  input[type=search] {
    width: 100%; padding: 10px 12px;
    font: inherit; color: var(--text);
    background: var(--input); border: 1px solid var(--card-border);
    border-radius: 8px; margin-bottom: 8px;
  }
  input[type=search]:focus { outline: none; border-color: var(--accent); }
  .picker-grid {
    display: grid; grid-template-columns: repeat(auto-fill, minmax(44px, 1fr));
    gap: 2px; height: 280px; overflow-y: auto; padding: 6px;
    background: var(--input); border: 1px solid var(--card-border);
    border-radius: 8px;
  }
  .picker-grid button {
    background: none; border: none; aspect-ratio: 1;
    border-radius: 6px; cursor: pointer;
    transition: background 60ms, transform 60ms;
    display: flex; align-items: center; justify-content: center;
    color: inherit;
  }
  .picker-grid button:hover { background: #2a2a32; }
  .picker-grid button:active { transform: scale(.92); }
  .picker-grid button.selected { background: #1e3a5f; box-shadow: inset 0 0 0 2px var(--accent); }
  .picker-grid button .ph { font-size: 26px; }
  .picker-grid button.noto .noto-em { font-size: 24px; }
  .actions { display: flex; gap: 8px; margin-top: 14px; justify-content: flex-end; }
  button.action {
    padding: 10px 18px; font: inherit; font-weight: 500;
    border: none; border-radius: 8px; cursor: pointer;
    transition: background 80ms;
  }
  button.action.primary { background: var(--accent); color: white; }
  button.action.primary:hover { background: #5fadff; }
  button.action.primary:disabled { background: #25252d; color: #555; cursor: not-allowed; }
  button.action.secondary { background: var(--input); color: var(--text); }
  button.action.secondary:hover { background: #25252d; }
  .status { margin-top: 22px; text-align: center; font-size: 12px; color: var(--muted); min-height: 18px; }
  .status.ok  { color: #4ade80; }
  .status.err { color: #f87171; }
</style>
</head>
<body>
<h1>presence-dial</h1>
<div class="sub">paired dial · web ui</div>

<div class="preview-wrap">
  <div class="preview-disc">
    <svg id="preview" viewBox="0 0 240 240" xmlns="http://www.w3.org/2000/svg">
      <path id="track-outer" class="arc-track" />
      <path id="track-inner" class="arc-track" />
      <g id="ticks"></g>
      <path id="heat-outer"  class="arc-heat" />
      <path id="heat-inner"  class="arc-heat" />
      <foreignObject x="80" y="80" width="80" height="80">
        <div xmlns="http://www.w3.org/1999/xhtml" id="preview-icon-wrap"
             style="width:80px;height:80px;display:flex;align-items:center;justify-content:center;"></div>
      </foreignObject>
      <circle id="preview-status" cx="120" cy="221" r="6" fill="#888" />
    </svg>
  </div>
</div>

<div class="card">
  <div class="card-label">My activity</div>
  <div class="activity-row">
    <div class="preview" id="myActPreview"></div>
    <div class="meta">
      <div class="name" id="myActName">—</div>
      <div class="hint">Your partner sees this in the centre of their dial.</div>
    </div>
    <button id="editActBtn" class="edit-btn">Edit</button>
  </div>
</div>

<div class="card">
  <div class="card-label">Palette (radial picker) <span class="scope shared">shared</span></div>
  <div id="slots" class="slots"></div>
</div>

<div class="card">
  <div class="card-label">Settings</div>
  <div class="setting-row">
    <label for="setBarsLow">Bar low colour <span class="scope shared">shared</span></label>
    <input id="setBarsLow" type="color" value="#37196e">
  </div>
  <div class="setting-row">
    <label for="setBarsHigh">Bar high colour <span class="scope shared">shared</span></label>
    <input id="setBarsHigh" type="color" value="#fa5055">
  </div>
  <div class="setting-row">
    <label for="setThresh">Mutual-high threshold: <span id="setThreshLabel">80</span>% <span class="scope shared">shared</span></label>
    <input id="setThresh" type="range" min="20" max="100" value="80">
  </div>
  <div class="setting-row">
    <label for="setBrightness">Brightness: <span id="setBrightnessLabel">100</span>% <span class="scope local">local</span></label>
    <input id="setBrightness" type="range" min="5" max="100" value="100">
  </div>
  <button id="settingsSaveBtn" class="action primary full-width-btn">Save</button>
</div>

<div class="card">
  <div class="card-label">System</div>
  <div class="kv-list">
    <div class="kv"><span class="k">device</span><span id="sysDid" class="v">—</span></div>
    <div class="kv"><span class="k">uptime</span><span id="sysUptime" class="v">—</span></div>
    <div class="kv"><span class="k">free heap</span><span id="sysHeap" class="v">—</span></div>
    <div class="kv"><span class="k">free psram</span><span id="sysPsram" class="v">—</span></div>
    <div class="kv"><span class="k">wifi rssi</span><span id="sysRssi" class="v">—</span></div>
    <div class="kv"><span class="k">mqtt</span><span id="sysMqtt" class="v">—</span></div>
    <div class="kv"><span class="k">partner seen</span><span id="sysPartner" class="v">—</span></div>
  </div>
</div>

<div class="card">
  <div class="card-label">Screenshot</div>
  <div style="text-align:center;">
    <img id="screenshotImg" alt="Tap capture to grab the device screen"
         style="width:240px;height:240px;max-width:100%;border-radius:50%;background:#000;margin:8px auto 12px;display:block;object-fit:cover;">
  </div>
  <button id="screenshotBtn" class="action primary full-width-btn">Capture</button>
</div>

<div class="card">
  <div class="card-label">Firmware update</div>
  <div class="ota-row">
    <input id="otaFile" type="file" accept=".bin">
    <button id="otaUploadBtn" class="action primary">Upload</button>
  </div>
  <div id="otaProgress" class="ota-progress" style="display:none;">
    <progress id="otaBar" value="0" max="100"></progress>
    <span id="otaPercent">0%</span>
  </div>
  <div class="ota-hint">
    Build locally with <code>pio run -e dial</code>, then pick
    <code>.pio/build/dial/firmware.bin</code> and upload. The device
    reboots into the new image when the transfer succeeds.
  </div>
</div>

<div id="status" class="status">loading…</div>

<div id="modal" class="modal" onclick="if(event.target===this) closeModal()">
  <div class="modal-inner">
    <h2 id="modalTitle">Edit slot</h2>
    <div class="preview-row">
      <div class="preview"><span id="previewIcon"></span></div>
      <div class="preview-meta">
        <div id="previewName" class="name">—</div>
        <div class="field-label">colour</div>
      </div>
      <input id="color" type="color" value="#ffffff">
    </div>
    <div class="picker-tabs">
      <button type="button" class="picker-tab active" data-set="phos">Phosphor <span class="count" id="phosCount"></span></button>
      <button type="button" class="picker-tab"        data-set="noto">Noto <span class="count" id="notoCount"></span></button>
    </div>
    <input id="search" type="search" placeholder="Search icons…" autocomplete="off">
    <div id="pickerGrid" class="picker-grid"></div>
    <div class="actions">
      <button class="action secondary" onclick="closeModal()">Cancel</button>
      <button id="saveBtn" class="action primary" onclick="saveModal()">Save</button>
    </div>
  </div>
</div>

<script>
const $ = id => document.getElementById(id);

// Local state. slots[] is the palette; myActivity is my outgoing tag the
// partner will see at the centre of their dial. allGlyphs/allNoto cache the
// baked icon name lists so the picker modal can search them.
let slots      = [];
let myActivity = { set: 'phos', name: 'coffee', fg: 0 };
let allGlyphs  = [];
let allNoto    = [];

// Modal state. modalMode toggles between editing one of the 9 slots
// (saveModal posts to /api/slots) and editing my activity (posts to
// /api/activity).
let modalMode = 'slot';
let editIdx   = 0;
let pickedSet  = 'phos';
let pickedName = '';
let pickedFg   = '#ffffff';

function fg565toHex(v) {
  const r = ((v >> 11) & 0x1F) << 3;
  const g = ((v >>  5) & 0x3F) << 2;
  const b = ( v        & 0x1F) << 3;
  return '#' + [r, g, b].map(x => x.toString(16).padStart(2, '0')).join('');
}
function hexToFg565(h) {
  const r = parseInt(h.slice(1, 3), 16);
  const g = parseInt(h.slice(3, 5), 16);
  const b = parseInt(h.slice(5, 7), 16);
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
function setStatus(msg, cls) {
  $('status').textContent = msg || '';
  $('status').className = 'status' + (cls ? ' ' + cls : '');
}
function escapeHtml(s) {
  return String(s).replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

// Renders an icon inline using the right font for the given set. Phosphor
// uses the webfont CSS class; Noto uses the codepoint hex and we convert to
// the actual emoji character via String.fromCodePoint.
function iconHtml(set, name, color) {
  if (!name) return '';
  const c = color || 'currentColor';
  if (set === 'noto') {
    const cp = parseInt(name, 16);
    if (!Number.isFinite(cp)) return '';
    return '<span class="noto-em" style="color:' + c + '">' + String.fromCodePoint(cp) + '</span>';
  }
  return '<i class="ph ph-' + name + '" style="color:' + c + '"></i>';
}

async function load() {
  setStatus('loading…');
  try {
    const [s, a, g, n] = await Promise.all([
      fetch('/api/slots').then(r => r.json()),
      fetch('/api/activity').then(r => r.json()),
      fetch('/api/glyphs').then(r => r.json()),
      fetch('/api/noto-glyphs').then(r => r.json()),
    ]);
    slots = s; myActivity = a; allGlyphs = g; allNoto = n;
    $('phosCount').textContent = '· ' + allGlyphs.length;
    $('notoCount').textContent = '· ' + allNoto.length;
    renderSlots();
    renderMyActivity();
    setStatus((allGlyphs.length + allNoto.length) + ' icons available');
  } catch (e) {
    setStatus('load error: ' + e.message, 'err');
  }
}

function renderMyActivity() {
  const color = fg565toHex(myActivity.fg);
  $('myActPreview').innerHTML = iconHtml(myActivity.set || 'phos', myActivity.name, color);
  $('myActName').textContent = (myActivity.set || 'phos') + ' · ' + myActivity.name;
}

function renderSlots() {
  const root = $('slots');
  root.innerHTML = '';
  slots.forEach((s, i) => {
    const card = document.createElement('div');
    card.className = 'slot';
    card.onclick = () => openSlotModal(i);
    const color = fg565toHex(s.fg);
    const set   = s.set || 'phos';
    card.innerHTML =
      '<div class="preview">' + iconHtml(set, s.name, color) + '</div>' +
      '<div class="name">' + escapeHtml(s.name) + '</div>' +
      '<div class="idx">slot ' + i + '</div>';
    root.appendChild(card);
  });
}

// ---- Picker modal ----
function openSlotModal(i) {
  modalMode = 'slot';
  editIdx = i;
  const s = slots[i];
  pickedSet  = s.set || 'phos';
  pickedName = s.name;
  pickedFg   = fg565toHex(s.fg);
  $('modalTitle').textContent = 'Edit slot ' + i;
  $('color').value = pickedFg;
  selectPickerTab(pickedSet);
  $('search').value = '';
  updatePreview();
  renderPicker();
  $('modal').classList.add('open');
}
function openActivityModal() {
  modalMode = 'activity';
  pickedSet  = myActivity.set || 'phos';
  pickedName = myActivity.name;
  pickedFg   = fg565toHex(myActivity.fg);
  $('modalTitle').textContent = 'Edit my activity';
  $('color').value = pickedFg;
  selectPickerTab(pickedSet);
  $('search').value = '';
  updatePreview();
  renderPicker();
  $('modal').classList.add('open');
}
function closeModal() { $('modal').classList.remove('open'); }

function updatePreview() {
  $('previewIcon').innerHTML = iconHtml(pickedSet, pickedName, pickedFg);
  let label = pickedName || '—';
  if (pickedSet === 'noto' && pickedName) {
    const hit = allNoto.find(p => p[0] === pickedName);
    if (hit && hit[1]) label = pickedName + ' · ' + hit[1];
  }
  $('previewName').textContent = label;
}

function selectPickerTab(set) {
  if (set !== pickedSet) {
    pickedSet = set;
    pickedName = '';
    updatePreview();
  }
  document.querySelectorAll('.picker-tab').forEach(t =>
    t.classList.toggle('active', t.dataset.set === set));
  renderPicker();
}
document.querySelectorAll('.picker-tab').forEach(t => {
  t.addEventListener('click', () => selectPickerTab(t.dataset.set));
});

function renderPicker() {
  const q = $('search').value.toLowerCase().trim();
  const grid = $('pickerGrid');
  grid.innerHTML = '';
  const limit = 400;
  let filtered;
  if (pickedSet === 'noto') {
    const qCp = (q.length === 1 || q.length === 2)
                  ? q.codePointAt(0).toString(16)
                  : null;
    filtered = !q
      ? allNoto
      : allNoto.filter(p => p[0].includes(q) || p[1].includes(q) || (qCp && p[0] === qCp));
    const visible = filtered.slice(0, limit);
    for (const [cp, name] of visible) {
      const b = document.createElement('button');
      b.type = 'button';
      b.className = 'noto';
      b.title = name ? (cp + ' · ' + name) : cp;
      b.dataset.cp = cp;
      b.innerHTML = iconHtml('noto', cp, '');
      if (cp === pickedName) b.classList.add('selected');
      b.onclick = () => {
        pickedName = cp;
        for (const c of grid.children) c.classList.toggle('selected', c.dataset.cp === cp);
        updatePreview();
      };
      grid.appendChild(b);
    }
  } else {
    filtered = !q ? allGlyphs : allGlyphs.filter(n => n.includes(q));
    const visible = filtered.slice(0, limit);
    for (const n of visible) {
      const b = document.createElement('button');
      b.type = 'button';
      b.title = n;
      b.dataset.cp = n;
      b.innerHTML = iconHtml('phos', n, '');
      if (n === pickedName) b.classList.add('selected');
      b.onclick = () => {
        pickedName = n;
        for (const c of grid.children) c.classList.toggle('selected', c.dataset.cp === n);
        updatePreview();
      };
      grid.appendChild(b);
    }
  }
  if (filtered.length > limit) {
    const more = document.createElement('div');
    more.style.cssText = 'grid-column:1/-1;padding:8px;text-align:center;font-size:11px;color:#555;';
    more.textContent = '+ ' + (filtered.length - limit) + ' more — refine search to see all';
    grid.appendChild(more);
  }
}
$('search').addEventListener('input', renderPicker);
$('color').addEventListener('input', e => { pickedFg = e.target.value; updatePreview(); });

async function saveModal() {
  if (!pickedName) { setStatus('pick an icon', 'err'); return; }
  const btn = $('saveBtn');
  btn.disabled = true;
  setStatus('saving…');
  try {
    if (modalMode === 'activity') {
      const body = { set: pickedSet, name: pickedName, fg: hexToFg565(pickedFg) };
      const r = await fetch('/api/activity', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify(body),
      });
      const j = await r.json();
      if (r.ok && j.ok) {
        myActivity = body;
        renderMyActivity();
        closeModal();
        setStatus('activity sent ✓', 'ok');
      } else {
        setStatus('save failed: ' + (j.error || r.status), 'err');
      }
    } else {
      // Re-emit the full 9-slot array; backend validates each entry.
      const newSlots = slots.map((s, i) =>
        i === editIdx
          ? { set: pickedSet, name: pickedName, fg: hexToFg565(pickedFg) }
          : { set: (s.set || 'phos'), name: s.name, fg: s.fg }
      );
      const r = await fetch('/api/slots', {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify(newSlots),
      });
      const j = await r.json();
      if (r.ok && j.ok) {
        slots = newSlots;
        renderSlots();
        closeModal();
        setStatus('saved ✓', 'ok');
      } else {
        setStatus('save failed: ' + (j.error || r.status), 'err');
      }
    }
  } catch (e) {
    setStatus('save error: ' + e.message, 'err');
  }
  btn.disabled = false;
}
$('editActBtn').addEventListener('click', openActivityModal);

// ---- Settings ----
$('setThresh').addEventListener('input', e => {
  $('setThreshLabel').textContent = e.target.value;
});
$('setBrightness').addEventListener('input', e => {
  $('setBrightnessLabel').textContent = e.target.value;
});
async function loadSettings() {
  try {
    const r = await fetch('/api/settings');
    if (!r.ok) return;
    const s = await r.json();
    $('setBarsLow').value  = fg565toHex(s.bars_low);
    $('setBarsHigh').value = fg565toHex(s.bars_high);
    // Live-preview gradient endpoints — without this, heatLow/heatHigh
    // stayed at their hardcoded JS defaults and the preview's ramp
    // didn't match whatever the device actually had until the user
    // touched a colour picker (which fires the input event).
    heatLow  = hexToRgb($('setBarsLow').value);
    heatHigh = hexToRgb($('setBarsHigh').value);
    $('setThresh').value   = s.mutual;
    $('setThreshLabel').textContent = s.mutual;
    if (typeof s.brightness === 'number') {
      $('setBrightness').value = s.brightness;
      $('setBrightnessLabel').textContent = s.brightness;
    }
  } catch (_) {}
}
$('settingsSaveBtn').addEventListener('click', async () => {
  const btn = $('settingsSaveBtn');
  btn.disabled = true;
  const body = {
    bars_low:   hexToFg565($('setBarsLow').value),
    bars_high:  hexToFg565($('setBarsHigh').value),
    mutual:     parseInt($('setThresh').value, 10),
    brightness: parseInt($('setBrightness').value, 10),
  };
  try {
    const r = await fetch('/api/settings', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify(body),
    });
    const j = await r.json();
    if (r.ok && j.ok) setStatus('settings saved ✓', 'ok');
    else              setStatus('settings failed: ' + (j.error || r.status), 'err');
  } catch (e) {
    setStatus('settings error: ' + e.message, 'err');
  }
  btn.disabled = false;
});

load();
loadSettings();

// ---- Live preview (SVG mirror of the on-device dial) ----
const TAU            = 2 * Math.PI;
const ARC_START      = Math.PI / 2 + 0.3 * Math.PI;
const ARC_FULL_SWEEP = 0.7 * TAU;
const STATUS_FILL = { green: '#50c864', orange: '#f59628', red: '#e63c32' };

function arcPath(value, radius) {
  const cx = 120, cy = 120;
  const v = Math.max(0, Math.min(100, value));
  const sweep = ARC_FULL_SWEEP * (v / 100);
  const startA = ARC_START;
  const endA   = startA + Math.max(0.001, sweep);
  const sx = cx + Math.cos(startA) * radius;
  const sy = cy + Math.sin(startA) * radius;
  const ex = cx + Math.cos(endA)   * radius;
  const ey = cy + Math.sin(endA)   * radius;
  const large = sweep > Math.PI ? 1 : 0;
  return `M ${sx.toFixed(2)} ${sy.toFixed(2)} A ${radius} ${radius} 0 ${large} 1 ${ex.toFixed(2)} ${ey.toFixed(2)}`;
}

// Heat ramp uses the user's configured low/high colours, lerped in
// 8-bit RGB. We don't honour the on-device piecewise 6-stop ramp because
// the settings page exposes only the two endpoints; this matches the new
// presence-dial heat_color() which is also a straight two-stop lerp.
let heatLow = [55, 25, 110], heatHigh = [250, 80, 85];
function heatColor(v) {
  v = Math.max(0, Math.min(100, v));
  const t = v / 100;
  const r = Math.round(heatLow[0] + (heatHigh[0] - heatLow[0]) * t);
  const g = Math.round(heatLow[1] + (heatHigh[1] - heatLow[1]) * t);
  const b = Math.round(heatLow[2] + (heatHigh[2] - heatLow[2]) * t);
  return `rgb(${r},${g},${b})`;
}
function hexToRgb(h) {
  return [parseInt(h.slice(1,3),16), parseInt(h.slice(3,5),16), parseInt(h.slice(5,7),16)];
}
$('setBarsLow').addEventListener('input', e => { heatLow = hexToRgb(e.target.value); });
$('setBarsHigh').addEventListener('input', e => { heatHigh = hexToRgb(e.target.value); });

// Draw the 25/50/75 % tick dots on both track rings so the preview matches
// the on-device reference posts the spec calls out (§4.2).
function drawTicks() {
  const g = $('ticks');
  g.innerHTML = '';
  const cx = 120, cy = 120;
  for (const r of [113, 90]) {
    for (const f of [0.25, 0.5, 0.75]) {
      const a = ARC_START + ARC_FULL_SWEEP * f;
      const x = cx + Math.cos(a) * r;
      const y = cy + Math.sin(a) * r;
      const el = document.createElementNS('http://www.w3.org/2000/svg', 'circle');
      el.setAttribute('cx', x.toFixed(1));
      el.setAttribute('cy', y.toFixed(1));
      el.setAttribute('r',  '2.4');
      el.setAttribute('class', 'arc-tick');
      g.appendChild(el);
    }
  }
}
let previewTracksDrawn = false;
function renderPreview(state) {
  if (!previewTracksDrawn) {
    $('track-outer').setAttribute('d', arcPath(100, 113));
    $('track-inner').setAttribute('d', arcPath(100,  90));
    drawTicks();
    previewTracksDrawn = true;
  }
  const partnerV = state.partner_value ?? 0;
  const meV      = state.me_value ?? 0;
  $('heat-outer').setAttribute('d', arcPath(partnerV, 113));
  $('heat-outer').setAttribute('stroke', heatColor(partnerV));
  $('heat-inner').setAttribute('d', arcPath(meV, 90));
  $('heat-inner').setAttribute('stroke', heatColor(meV));

  // Centre = partner's activity, only once they've broadcast something.
  const wrap = $('preview-icon-wrap');
  if (state.partner_seen && state.partner_activity && state.partner_activity.name) {
    const pa = state.partner_activity;
    wrap.innerHTML =
      '<div style="font-size:70px;line-height:1;color:' + fg565toHex(pa.fg) + ';">' +
      iconHtml(pa.set || 'phos', pa.name, fg565toHex(pa.fg)) +
      '</div>';
  } else {
    wrap.innerHTML = '';
  }

  const status = $('preview-status');
  status.setAttribute('fill', STATUS_FILL[state.status] || '#888');
  status.style.opacity = state.status === 'green' ? '0.45' : '1';
}

// Capture mode for tools/capture_screenshots.py — skip SSE so headless Chrome
// can fire `load` and the virtual-time-budget timer can elapse normally.
// (Otherwise the SSE keep-alive holds the response open forever.) The static
// sample state below paints a representative-looking dial for the docs shot.
const captureMode = new URLSearchParams(window.location.search).get('capture') === '1';
let es = null;
if (!captureMode) {
  es = new EventSource('/api/events');
  es.addEventListener('state', e => {
    try { renderPreview(JSON.parse(e.data)); } catch (_) {}
  });
} else {
  const paintSample = () => {
    if (!slots || slots.length === 0) { setTimeout(paintSample, 100); return; }
    renderPreview({
      me_value: 80,
      partner_value: 60,
      my_activity: myActivity,
      partner_activity: slots[4] || myActivity,
      partner_seen: true,
      status: 'green',
    });
  };
  setTimeout(paintSample, 200);
}

// ---- Screenshot ----
$('screenshotBtn').addEventListener('click', () => {
  $('screenshotImg').src = '/api/screenshot.bmp?t=' + Date.now();
});

// ---- OTA ----
$('otaUploadBtn').addEventListener('click', () => {
  const file = $('otaFile').files[0];
  if (!file) { setStatus('Pick a .bin file first', 'err'); return; }
  if (!confirm('Upload ' + file.name + ' (' + Math.round(file.size/1024) + ' KB) and reboot?')) return;
  const btn = $('otaUploadBtn');
  btn.disabled = true;
  $('otaProgress').style.display = '';
  $('otaBar').value = 0;
  $('otaPercent').textContent = '0%';
  setStatus('uploading…');

  const form = new FormData();
  form.append('firmware', file, file.name);
  const xhr = new XMLHttpRequest();
  xhr.upload.addEventListener('progress', e => {
    if (!e.lengthComputable) return;
    const pct = Math.floor(e.loaded * 100 / e.total);
    $('otaBar').value = pct;
    $('otaPercent').textContent = pct + '%';
  });
  xhr.addEventListener('load', () => {
    if (xhr.status === 200) {
      setStatus('uploaded ✓ — device rebooting', 'ok');
    } else {
      try {
        const j = JSON.parse(xhr.responseText);
        setStatus('upload failed: ' + (j.error || xhr.status), 'err');
      } catch (_) {
        setStatus('upload failed: HTTP ' + xhr.status, 'err');
      }
      btn.disabled = false;
    }
  });
  xhr.addEventListener('error', () => {
    setStatus('upload network error', 'err');
    btn.disabled = false;
  });
  xhr.open('POST', '/api/ota');
  xhr.send(form);
});

// ---- System info polling ----
function fmtUptime(s) {
  s = Math.floor(s);
  const d = Math.floor(s / 86400); s -= d * 86400;
  const h = Math.floor(s / 3600);  s -= h * 3600;
  const m = Math.floor(s / 60);    s -= m * 60;
  if (d > 0) return d + 'd ' + h + 'h';
  if (h > 0) return h + 'h ' + m + 'm';
  if (m > 0) return m + 'm ' + s + 's';
  return s + 's';
}
async function loadSystem() {
  try {
    const r = await fetch('/api/heartbeat', {cache: 'no-store'});
    if (!r.ok) return;
    const h = await r.json();
    $('sysDid').textContent     = h.did || '—';
    $('sysUptime').textContent  = fmtUptime(h.uptime_s || 0);
    $('sysHeap').textContent    = Math.round((h.free_heap  || 0) / 1024) + ' KB';
    $('sysPsram').textContent   = Math.round((h.free_psram || 0) / 1024) + ' KB';
    $('sysRssi').textContent    = (h.rssi || 0) + ' dBm';
    $('sysMqtt').textContent    = h.mqtt ? 'connected' : 'down';
    $('sysPartner').textContent = h.partner_seen ? 'yes' : 'no';
  } catch (_) {}
}
setInterval(loadSystem, 10000);
loadSystem();
</script>
</body>
</html>
)HTML";

// Hidden /msg page — not linked from the main UI. Type the URL to find
// it. Minimal: short text input + effect selector + send button. POSTs
// to /api/msg which validates and publishes over MQTT (non-retained).
static const char MSG_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>presence-dial · msg</title>
<style>
  :root {
    --bg: #0a0a0c; --card: #15151a; --card-border: #25252d;
    --input: #1c1c22; --text: #f0f0f2; --muted: #888893; --accent: #4a9eff;
  }
  * { box-sizing: border-box; margin: 0; padding: 0; }
  body {
    font: 15px/1.5 -apple-system, BlinkMacSystemFont, "SF Pro Display", "Inter", system-ui, sans-serif;
    background: var(--bg); color: var(--text);
    min-height: 100vh;
    display: flex; align-items: center; justify-content: center;
    padding: 22px 14px;
    -webkit-font-smoothing: antialiased;
  }
  .card {
    background: var(--card); border: 1px solid var(--card-border);
    border-radius: 14px; padding: 24px;
    max-width: 380px; width: 100%;
  }
  h1 { font-size: 18px; font-weight: 600; margin-bottom: 4px; }
  .sub { font-size: 12px; color: var(--muted); margin-bottom: 18px; font-variant: small-caps; letter-spacing: 1px; }
  label { display: block; font-size: 12px; color: var(--muted); text-transform: uppercase; letter-spacing: 1px; margin-bottom: 6px; margin-top: 14px; font-weight: 600; }
  input[type=text], select {
    width: 100%;
    padding: 10px 12px; font: inherit; color: var(--text);
    background: var(--input); border: 1px solid var(--card-border);
    border-radius: 8px;
    appearance: none; -webkit-appearance: none;
  }
  input[type=text]:focus, select:focus { outline: none; border-color: var(--accent); }
  .counter { font-size: 11px; color: var(--muted); text-align: right; margin-top: 4px; font-family: ui-monospace, monospace; }
  button {
    width: 100%;
    margin-top: 18px;
    padding: 12px 18px; font: inherit; font-weight: 500;
    background: var(--accent); color: white;
    border: none; border-radius: 8px; cursor: pointer;
    transition: background 80ms;
  }
  button:hover { background: #5fadff; }
  button:disabled { background: #25252d; color: #555; cursor: not-allowed; }
  .status { margin-top: 14px; text-align: center; font-size: 12px; color: var(--muted); min-height: 18px; }
  .status.ok  { color: #4ade80; }
  .status.err { color: #f87171; }
</style>
</head>
<body>
<div class="card">
  <h1>send a message</h1>
  <div class="sub">appears full-screen on partner's dial</div>

  <label for="text">message</label>
  <input id="text" type="text" maxlength="24" placeholder="hi" autocomplete="off" autofocus>
  <div class="counter"><span id="count">0</span> / 24</div>

  <label for="effect">effect</label>
  <select id="effect">
    <option value="pulse">pulse — breathing ring</option>
    <option value="sparkle">sparkle — twinkling dots</option>
    <option value="ripple">ripple — expanding rings</option>
  </select>

  <button id="send">send</button>
  <div id="status" class="status"></div>
</div>
<script>
const $ = id => document.getElementById(id);
$('text').addEventListener('input', e => {
  $('count').textContent = e.target.value.length;
});
function setStatus(msg, cls) {
  $('status').textContent = msg || '';
  $('status').className = 'status' + (cls ? ' ' + cls : '');
}
$('send').addEventListener('click', async () => {
  const text = $('text').value.trim();
  if (!text) { setStatus('type something first', 'err'); return; }
  $('send').disabled = true;
  setStatus('sending…');
  try {
    const r = await fetch('/api/msg', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({ text, effect: $('effect').value }),
    });
    const j = await r.json();
    if (r.ok && j.ok) {
      setStatus('sent ✓', 'ok');
      $('text').value = '';
      $('count').textContent = '0';
    } else {
      setStatus('failed: ' + (j.error || r.status), 'err');
    }
  } catch (e) {
    setStatus('network error: ' + e.message, 'err');
  }
  $('send').disabled = false;
});
$('text').addEventListener('keydown', e => {
  if (e.key === 'Enter') $('send').click();
});
</script>
</body>
</html>
)HTML";

void register_mdns_services() {
  MDNS.addService("http", "tcp", 80);
}

void begin(const char* hostname) {
  if (s_started) return;

  s_server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    AsyncWebServerResponse* res = req->beginResponse_P(200, "text/html", INDEX_HTML);
    res->addHeader("Cache-Control", "no-cache");
    req->send(res);
  });

  // Hidden / unlinked — type the URL directly to find it. Sends a short
  // message + effect that appears full-screen on partner's dial.
  s_server.on("/msg", HTTP_GET, [](AsyncWebServerRequest* req) {
    AsyncWebServerResponse* res = req->beginResponse_P(200, "text/html", MSG_HTML);
    res->addHeader("Cache-Control", "no-cache");
    req->send(res);
  });

  s_server.addHandler(new AsyncCallbackJsonWebHandler(
    "/api/msg",
    [](AsyncWebServerRequest* req, JsonVariant& json) {
      String body;
      serializeJson(json, body);
      if (presence::send_message_json(body)) {
        req->send(200, "application/json", "{\"ok\":true}");
      } else {
        req->send(400, "application/json", "{\"error\":\"invalid message payload\"}");
      }
    }));

  s_server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest* req) {
    JsonDocument doc;
    doc["mqtt_connected"] = mqtt_bus::is_connected();
    doc["free_heap"]      = (uint32_t)ESP.getFreeHeap();
    String body;
    serializeJson(doc, body);
    req->send(200, "application/json", body);
  });

  s_server.on("/api/slots", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", presence::slots_json());
  });

  s_server.on("/api/activity", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", presence::activity_json());
  });

  // Stream the entire Phosphor glyph name list as a JSON array (~25 KB).
  // Phone caches it across visits; the device builds it in PSRAM each call.
  s_server.on("/api/glyphs", HTTP_GET, [](AsyncWebServerRequest* req) {
    String body;
    body.reserve(glyphs::COUNT * 18);
    body = "[";
    for (int i = 0; i < glyphs::COUNT; i++) {
      if (i > 0) body += ",";
      body += "\"";
      body += glyphs::NAMES[i];
      body += "\"";
    }
    body += "]";
    AsyncWebServerResponse* res = req->beginResponse(200, "application/json", body);
    res->addHeader("Cache-Control", "max-age=86400");
    req->send(res);
  });

  // Noto: array of [codepoint_hex, unicode_name] pairs. Browser converts
  // the codepoint to its emoji char at render time.
  s_server.on("/api/noto-glyphs", HTTP_GET, [](AsyncWebServerRequest* req) {
    String body;
    body.reserve(noto::COUNT * 36);
    body = "[";
    for (int i = 0; i < noto::COUNT; i++) {
      if (i > 0) body += ",";
      body += "[\"";
      body += noto::CODEPOINTS[i];
      body += "\",\"";
      body += noto::NAMES[i];
      body += "\"]";
    }
    body += "]";
    AsyncWebServerResponse* res = req->beginResponse(200, "application/json", body);
    res->addHeader("Cache-Control", "max-age=86400");
    req->send(res);
  });

  s_server.addHandler(new AsyncCallbackJsonWebHandler(
    "/api/slots",
    [](AsyncWebServerRequest* req, JsonVariant& json) {
      String body;
      serializeJson(json, body);
      if (presence::apply_slots_json(body)) {
        req->send(200, "application/json", "{\"ok\":true}");
      } else {
        req->send(400, "application/json", "{\"error\":\"invalid slots payload\"}");
      }
    }));

  s_server.addHandler(new AsyncCallbackJsonWebHandler(
    "/api/activity",
    [](AsyncWebServerRequest* req, JsonVariant& json) {
      String body;
      serializeJson(json, body);
      if (presence::apply_activity_json(body)) {
        req->send(200, "application/json", "{\"ok\":true}");
      } else {
        req->send(400, "application/json", "{\"error\":\"invalid activity payload\"}");
      }
    }));

  s_server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send(200, "application/json", presence::settings_json());
  });

  s_server.addHandler(new AsyncCallbackJsonWebHandler(
    "/api/settings",
    [](AsyncWebServerRequest* req, JsonVariant& json) {
      String body;
      serializeJson(json, body);
      if (presence::apply_settings_json(body)) {
        req->send(200, "application/json", "{\"ok\":true}");
      } else {
        req->send(400, "application/json", "{\"error\":\"invalid settings payload\"}");
      }
    }));

  s_server.on("/api/heartbeat", HTTP_GET, [](AsyncWebServerRequest* req) {
    AsyncWebServerResponse* res = req->beginResponse(200, "application/json",
                                                     presence::heartbeat_json());
    res->addHeader("Cache-Control", "no-store");
    req->send(res);
  });

  // Synthetic boot scene mirroring main.cpp's boot_ui — lets us capture the
  // boot screen without timing a real power-cycle. Caller pauses tick() and
  // paints; tick() stays paused until the response disconnects.
  auto render_boot_scene = []() {
    Arduino_Canvas* c = display::canvas();
    if (!c) return;
    c->fillScreen(0x0000);
    c->setFont(NULL);
    c->setTextSize(2);
    c->setTextColor(0xFFFF);
    c->setCursor(48, 28);
    c->print("presence");
    c->setTextSize(1);
    c->setTextColor(0x8C71);
    c->setCursor(100, 50);
    c->print("booting");

    static const char* const STEPS[] = {
      "display + touch", "preferences", "wifi",
      "ntp", "ota listener", "mqtt", "web ui"
    };
    constexpr int N = (int)(sizeof(STEPS) / sizeof(STEPS[0]));
    int y = 78;
    for (int i = 0; i < N; i++) {
      const bool running = (i == N - 1);
      c->setTextColor(running ? 0xFFFF : 0x6EBF);
      c->setCursor(46, y);
      c->print(running ? ">" : "v");
      c->setCursor(60, y);
      c->print(STEPS[i]);
      y += 12;
    }
    constexpr float prog = 0.85f;
    constexpr int cx = 120, cy = 120;
    const float r = 117.0f, two_pi = 6.28318530718f, start = -1.5707963f;
    const int n = (int)(two_pi * r * prog);
    for (int i = 0; i <= n; i++) {
      const float t = (float)i / (float)n;
      const float a = start + t * two_pi * prog;
      const int px = cx + (int)(cosf(a) * r);
      const int py = cy + (int)(sinf(a) * r);
      c->fillCircle(px, py, 2, 0x4A9F);
    }
  };

  s_server.on("/api/debug/screenshot.bmp", HTTP_GET, [render_boot_scene](AsyncWebServerRequest* req) {
    String scene;
    if (req->hasParam("scene")) scene = req->getParam("scene")->value();
    if (scene == "boot") {
      presence::set_paused(true);
      delay(50);
      render_boot_scene();
    }
    AsyncWebServerResponse* res = req->beginChunkedResponse(
      "image/bmp",
      [](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
        const int W = display::framebuffer_w();
        const int H = display::framebuffer_h();
        constexpr int HDR = 54;
        const int data_size = W * H * 3;
        const int file_size = HDR + data_size;
        if (index >= (size_t)file_size) return 0;
        uint8_t hdr[HDR] = {0};
        hdr[0] = 'B'; hdr[1] = 'M';
        const uint32_t fs = (uint32_t)file_size, off = HDR, infosz = 40, ds = (uint32_t)data_size;
        const int32_t w = W, h_neg = -H;
        const uint16_t planes = 1, bpp = 24;
        memcpy(hdr +  2, &fs,     4);
        memcpy(hdr + 10, &off,    4);
        memcpy(hdr + 14, &infosz, 4);
        memcpy(hdr + 18, &w,      4);
        memcpy(hdr + 22, &h_neg,  4);
        memcpy(hdr + 26, &planes, 2);
        memcpy(hdr + 28, &bpp,    2);
        memcpy(hdr + 34, &ds,     4);
        size_t total = 0;
        if (index < (size_t)HDR) {
          const size_t avail = (size_t)HDR - index;
          const size_t copy  = (avail < maxLen) ? avail : maxLen;
          memcpy(buf, hdr + index, copy);
          total = copy; index += copy;
          if (total >= maxLen) return total;
        }
        const uint16_t* fb = display::framebuffer();
        if (!fb) return total;
        while (total < maxLen && index < (size_t)file_size) {
          const size_t pixel_byte = index - HDR;
          const size_t pix_idx    = pixel_byte / 3;
          const size_t channel    = pixel_byte % 3;
          const uint16_t p = fb[pix_idx];
          uint8_t v;
          if      (channel == 0) v = (uint8_t)((p & 0x1F) << 3);
          else if (channel == 1) v = (uint8_t)(((p >> 5) & 0x3F) << 2);
          else                   v = (uint8_t)((p >> 11) << 3);
          buf[total++] = v;
          index++;
        }
        return total;
      });
    res->addHeader("Cache-Control", "no-store");
    req->onDisconnect([]() {
      if (presence::is_paused()) presence::set_paused(false);
    });
    req->send(res);
  });

  // Live screenshot of the device framebuffer as a 24-bit BMP. Streamed in
  // chunks; RGB565 → BGR converted on the fly. May tear under animation —
  // acceptable for a debug capture.
  s_server.on("/api/screenshot.bmp", HTTP_GET, [](AsyncWebServerRequest* req) {
    AsyncWebServerResponse* res = req->beginChunkedResponse(
      "image/bmp",
      [](uint8_t* buf, size_t maxLen, size_t index) -> size_t {
        const int W = display::framebuffer_w();
        const int H = display::framebuffer_h();
        constexpr int HDR = 54;
        const int row_bytes = W * 3;
        const int data_size = row_bytes * H;
        const int file_size = HDR + data_size;
        if (index >= (size_t)file_size) return 0;

        uint8_t hdr[HDR] = {0};
        hdr[0] = 'B'; hdr[1] = 'M';
        const uint32_t fs = (uint32_t)file_size;
        const uint32_t off = (uint32_t)HDR;
        const uint32_t infosz = 40;
        const int32_t  w = W;
        const int32_t  h_neg = -H;
        const uint16_t planes = 1, bpp = 24;
        const uint32_t ds = (uint32_t)data_size;
        memcpy(hdr +  2, &fs,     4);
        memcpy(hdr + 10, &off,    4);
        memcpy(hdr + 14, &infosz, 4);
        memcpy(hdr + 18, &w,      4);
        memcpy(hdr + 22, &h_neg,  4);
        memcpy(hdr + 26, &planes, 2);
        memcpy(hdr + 28, &bpp,    2);
        memcpy(hdr + 34, &ds,     4);

        size_t total = 0;
        if (index < (size_t)HDR) {
          const size_t avail = (size_t)HDR - index;
          const size_t copy  = (avail < maxLen) ? avail : maxLen;
          memcpy(buf, hdr + index, copy);
          total = copy;
          index += copy;
          if (total >= maxLen) return total;
        }
        const uint16_t* fb = display::framebuffer();
        if (!fb) return total;
        while (total < maxLen && index < (size_t)file_size) {
          const size_t pixel_byte = index - HDR;
          const size_t pix_idx    = pixel_byte / 3;
          const size_t channel    = pixel_byte % 3;
          const uint16_t p = fb[pix_idx];
          uint8_t v;
          if      (channel == 0) v = (uint8_t)((p & 0x1F) << 3);
          else if (channel == 1) v = (uint8_t)(((p >> 5) & 0x3F) << 2);
          else                   v = (uint8_t)((p >> 11) << 3);
          buf[total++] = v;
          index++;
        }
        return total;
      });
    res->addHeader("Cache-Control", "no-store");
    req->send(res);
  });

  // OTA upload (multipart). Final-response lambda fires after the upload
  // chunk lambda has streamed the body; we trigger ESP.restart() so the
  // new image takes effect.
  s_server.on(
    "/api/ota", HTTP_POST,
    [](AsyncWebServerRequest* req) {
      const bool ok = !Update.hasError();
      req->send(ok ? 200 : 400, "application/json",
                ok ? "{\"ok\":true,\"reboot\":true}"
                   : "{\"error\":\"update failed\"}");
      if (ok) {
        ota::web_upload_finished(true, nullptr);
        Serial.println("[ota] upload OK; rebooting in 800 ms");
        Serial.flush();
        delay(800);
        ESP.restart();
      } else {
        ota::web_upload_finished(false, "update failed");
      }
    },
    [](AsyncWebServerRequest* req, String filename, size_t index,
       uint8_t* data, size_t len, bool final) {
      if (index == 0) {
        Serial.printf("[ota] upload start: %s\n", filename.c_str());
        ota::web_upload_started(filename.c_str());
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
          Update.printError(Serial);
        }
      }
      if (!Update.hasError()) {
        if (Update.write(data, len) != len) {
          Update.printError(Serial);
        } else {
          ota::web_upload_progress((uint32_t)(index + len),
                                   (uint32_t)req->contentLength());
        }
      }
      if (final) {
        if (Update.end(true)) {
          Serial.printf("[ota] complete, %u bytes total\n",
                        (unsigned)(index + len));
        } else {
          Update.printError(Serial);
        }
      }
    });

  s_server.addHandler(&s_events);

  s_server.onNotFound([](AsyncWebServerRequest* req) {
    req->send(404, "text/plain", "not found");
  });

  s_server.begin();
  register_mdns_services();

  s_started = true;
  Serial.printf("[web] listening as http://%s.local/\n", hostname);
}

// Pace-keeper for live-preview pushes — returns true at most every 100 ms
// so callers can early-out before bothering to serialise state.
bool should_push_state() {
  static uint32_t last_ms = 0;
  const uint32_t now = millis();
  if (now - last_ms < 100) return false;
  last_ms = now;
  return true;
}

void push_state(const String& json) {
  s_events.send(json.c_str(), "state", millis());
}

}  // namespace web
