'use strict';
const $ = id => document.getElementById(id);
let token = /^[0-9a-f]{64}$/.test(location.hash.slice(1)) ? location.hash.slice(1) : '';
try {
  if (token) sessionStorage.setItem('apotheosisToken', token);
  else token = sessionStorage.getItem('apotheosisToken') || '';
} catch (_) {}
if (token) history.replaceState(null, '', location.pathname);

const NAV = {
  overview: { label: '概览', subs: [] },
  session:  { label: '会话', subs: [{ id: 'session', label: '推理启动' }] },
  config:   { label: '配置', subs: [
    { id: 'captureSrc', label: '画面采集' },
    { id: 'target',     label: '目标' },
    { id: 'hardware',   label: '硬件' },
    { id: 'model',      label: 'AI 模型' },
    { id: 'world',      label: '世界模型' },
  ]},
  control:  { label: '控制', subs: [
    { id: 'aim',       label: '瞄准设置' },
    { id: 'ballistic', label: '弹道压枪' },
    { id: 'flash',     label: '自动爆闪' },
    { id: 'crosshair', label: '准星找色' },
    { id: 'laser',     label: '镭射找色' },
    { id: 'fusion',    label: '头身融合' },
    { id: 'macro',     label: '宏编排' },
    { id: 'lua',       label: 'Lua 脚本' },
  ]},
  monitor:  { label: '监控', subs: [
    { id: 'stats',   label: '性能统计' },
    { id: 'logs',    label: '日志' },
    { id: 'capture', label: '自动采集' },
    { id: 'debug',   label: '调试' },
  ]},
  janus:    { label: 'Janus 控制', subs: [{ id: 'janus', label: '设备控制' }] },
};

const aimTabs = ['按键与目标', '瞄点偏移', '瞄准与轨迹', '预测设置', '自动扳机'];
const predScopes = ['1', '2', '3', '4', '6', '8'];

let current = null, selected = '', selectedGroup = '*';
let navGroup = 'control', page = 'aim', tab = '按键与目标';
let pidBank = 'main';      // 'main' | 'secondary' | 'scope'
let predBank = 'main';     // 'main' | 'secondary' | 'scope'
let predMag = '1';         // '1' | '2' | '3' | '4' | '6' | '8'
let trigBank = 'trigger';  // 'trigger' | 'secondaryTrigger'
let busy = false, online = false;
let logLines = [], logLevel = 'all';
let editingLuaId = '';

const changes = new Map();
const controls = new Map();

function message(text, error = false) {
  $('message').textContent = text;
  $('message').classList.toggle('error', error);
}

function status() {
  $('connection').textContent = online ? '已连接 · 局域网' : '未连接';
  $('connection').className = 'status-pill ' + (online ? 'online' : 'offline');
  $('dirty').textContent = changes.size ? `${changes.size} 项未保存` : current ? '已同步' : '等待连接';
  $('apply').disabled = busy || !online || !changes.size;
  $('reload').disabled = busy;
  $('group').disabled = busy;
  $('profileQuick').disabled = busy || !online;
  if (current?.live) {
    const on = current.live.inferenceRunning;
    $('livePill').textContent = `推理：${on ? '运行中' : '未启动'} · ${current.live.model || '—'}`;
    $('livePill').className = on ? 'pill-ok' : 'pill-muted';
  }
}

async function api(path, body) {
  const controller = new AbortController();
  const timeout = setTimeout(() => controller.abort(), 10000);
  try {
    const response = await fetch(path, {
      method: body ? 'POST' : 'GET', cache: 'no-store', signal: controller.signal,
      headers: { Authorization: 'Bearer ' + token, ...(body ? { 'Content-Type': 'application/json' } : {}) },
      ...(body ? { body: JSON.stringify(body) } : {})
    });
    const data = await response.json();
    if (!response.ok) { const e = new Error(data.error || `请求失败 (${response.status})`); e.status = response.status; throw e; }
    return data;
  } finally { clearTimeout(timeout); }
}

async function runAction(payload, okMsg) {
  if (busy) return null;
  if (changes.size && !confirm('此操作会丢弃当前尚未应用的表单修改，继续吗？')) return null;
  busy = true; status();
  try {
    const data = await api('/api/action', payload);
    if (data && data.scopes) {
      current = data;
      changes.clear();
      syncTopProfiles();
      selectors();
      render();
    }
    if (okMsg) message(okMsg);
    return data;
  } catch (e) {
    message(e.message || '操作失败', true);
    return null;
  } finally {
    busy = false; status();
  }
}

function option(select, value, label) {
  const o = document.createElement('option');
  o.value = value; o.textContent = label;
  select.append(o);
}

function syncTopProfiles() {
  const sel = $('profileQuick');
  sel.replaceChildren();
  const list = current?.profiles || [];
  if (!list.length) { option(sel, '', current?.profile || '当前配置'); return; }
  for (const name of list) option(sel, name, `配置：${name}`);
  sel.value = current.activeProfile || list[0];
}

function renderNav() {
  for (const b of $('primaryNav').querySelectorAll('button')) {
    b.setAttribute('aria-current', b.dataset.group === navGroup ? 'true' : 'false');
  }
  const def = NAV[navGroup];
  const hasSide = def.subs.length > 0;
  $('sideNav').hidden = !hasSide;
  $('workspace').classList.toggle('no-side', !hasSide);
  $('sideEyebrow').textContent = def.label;
  $('sections').replaceChildren();
  for (const sub of def.subs) {
    const b = document.createElement('button');
    b.type = 'button';
    b.textContent = sub.label;
    b.setAttribute('aria-current', sub.id === page ? 'page' : 'false');
    b.addEventListener('click', () => {
      if (sub.id === page || !discard()) return;
      page = sub.id;
      $('search').value = '';
      scopeOptions();
      render();
      if (page === 'logs') fetchLogs();
    });
    $('sections').append(b);
  }
}

function isHotkeyScopedPage(p) {
  return ['aim', 'crosshair', 'ballistic'].includes(p);
}

function visibleScopes() {
  if (!current) return [];
  return current.scopes.filter(scope => {
    if (scope.id === 'global') return page !== 'aim';
    if (!isHotkeyScopedPage(page)) return false;
    if (selectedGroup !== '*' && scope.group !== selectedGroup) return false;
    return page === 'aim' || (page === 'crosshair' && (scope.aimSource === 1 || scope.aimSource === 4)) ||
      (page === 'ballistic' && scope.aimSource === 3);
  });
}

function selectors() {
  if (!current) return;
  const group = $('group').value || '*';
  $('group').replaceChildren(); option($('group'), '*', '全部分组');
  for (const name of [...new Set(current.scopes.filter(s => s.id !== 'global').map(s => s.group))]) {
    option($('group'), name, name || '未命名分组');
  }
  $('group').value = [...$('group').options].some(o => o.value === group) ? group : '*';
  selectedGroup = $('group').value;
  scopeOptions();
}

function renderHotkeyList() {
  const list = $('hotkeyList');
  list.replaceChildren();
  const scopes = visibleScopes();
  for (const s of scopes) {
    const btn = document.createElement('button');
    btn.type = 'button';
    btn.className = 'hk-item' + (s.id === selected ? ' active' : '');
    const head = document.createElement('div');
    head.className = 'hk-item-head';
    const dot = document.createElement('span');
    dot.className = 'hk-dot' + ((s.id === 'global' || s.hotkeyEnabled) ? ' on' : '');
    const name = document.createElement('span');
    name.textContent = s.id === 'global'
      ? (page === 'crosshair' ? '全局默认准星找色' : '全局默认压枪与联动')
      : s.name;
    head.append(dot, name);
    const sub = document.createElement('div');
    sub.className = 'hk-item-sub';
    sub.textContent = s.id === 'global'
      ? '全局生效'
      : `${s.group || '默认'} · ${(s.keys && s.keys.length) ? s.keys.join(' + ') : '未绑定按键'}`;
    btn.append(head, sub);
    btn.addEventListener('click', () => {
      if (s.id === selected || !discard()) return;
      selected = s.id;
      renderHotkeyList();
      render();
    });
    list.append(btn);
  }
  $('hotkeyOps').hidden = !(page === 'aim');
}

function scopeOptions() {
  if (!current) return;
  const scopes = visibleScopes();
  if (!scopes.some(s => s.id === selected)) {
    selected = scopes.find(s => s.id !== 'global')?.id || scopes[0]?.id || '';
  }
  renderHotkeyList();
}

function numeric(v) { return Number(Number(v).toPrecision(7)); }

function onPage(field, scope) {
  const key = field.key;
  if (page === 'session') return key.startsWith('session.');
  if (page === 'captureSrc') return key.startsWith('captureSrc.');
  if (page === 'hardware') return key.startsWith('hw.');
  if (page === 'model') return key.startsWith('model.');
  if (page === 'world') return key.startsWith('world.');
  if (page === 'fusion') return key.startsWith('fusion.');
  if (page === 'ballistic') return key.startsWith('ballistic.');
  if (page === 'flash') return key.startsWith('flash.');
  if (page === 'crosshair') return key.startsWith('crosshair.') || key.startsWith('color.');
  if (page === 'laser') return key.startsWith('laser');
  if (page === 'macro') return key === 'monitor.macroEnabled' || key === 'monitor.macroPrograms' || key.startsWith('macro.');
  if (page === 'lua') return key === 'monitor.luaEnabled' || key.startsWith('lua.');
  if (page === 'stats') return key === 'diskLogs' || key.startsWith('monitor.show');
  if (page === 'capture') return key.startsWith('capture.');
  if (page === 'debug') return key.startsWith('debug.');
  if (page === 'janus') return key.startsWith('janus.');
  if (page === 'target') {
    return key === 'activeGroup' || key === 'confidence' || key === 'nms' ||
      key.startsWith('small.') || key.startsWith('target.') || key.startsWith('classFilter.') || key.startsWith('optics.');
  }
  if (page !== 'aim') return false;
  if (key === 'crosshair' || key === 'laser' || /^(crosshair[.]|ballistic[.])/.test(key)) return false;
  if (key === 'blockHotkey' || key === 'blockSecondKeyOnly') {
    const eligible = scope.hotkeyEnabled && scope.assignedKeys >= (scope.chord ? 2 : 1);
    if (!eligible || (key === 'blockSecondKeyOnly' &&
      (!scope.chord || !scope.fields.find(f => f.key === 'blockHotkey')?.value))) return false;
  }
  if (/^(aimSource$|anchor[.]|class[.])/.test(key)) return tab === '瞄点偏移';
  if (key.includes('.prediction.')) {
    if (tab !== '预测设置') return false;
    if (!key.startsWith(predBank + '.prediction.')) return false;
    const m = key.match(/^(main|secondary|scope)\.prediction\.[^_]+_(\d+)$/);
    if (m && predMag !== m[2]) return false;
    return true;
  }
  if (/^(trigger[.]|secondaryTrigger[.]|triggerClass[.])/.test(key)) {
    if (tab !== '自动扳机') return false;
    if (key.startsWith('triggerClass.')) return true;
    return key.startsWith(trigBank + '.');
  }
  if (/^(main|secondary|scope|path)[.]/.test(key)) {
    if (tab !== '瞄准与轨迹') return false;
    if (key.startsWith('path.')) return true;
    return key.startsWith(pidBank + '.');
  }
  return tab === '按键与目标';
}

// Group desktop AimSettingsPage "按键与目标" into exact desktop cards!
function desktopSectionName(f) {
  if (page === 'aim' && tab === '按键与目标') {
    const k = f.key;
    if (['hotkeyName', 'hotkeyGroup', 'hotkeyEnabled', 'keysChord', 'primarySelectKey', 'secondarySelectKey',
         'activationKey', 'blockHotkey', 'blockSecondKeyOnly', 'enabled'].includes(k)) return '触发按键与启用';
    if (k.startsWith('dynamic.')) return '动态 FOV';
    if (['fovX', 'fovY', 'aimDelayMs', 'targetSwitchDelayMs', 'autoFlash', 'headBodyFusion'].includes(k)) return '视野 FOV 与时机';
    return '轴弱化与屏蔽';
  }
  if (page === 'aim' && tab === '瞄准与轨迹' && !f.key.startsWith('path.')) return '瞄准控制器';
  if (page === 'aim' && tab === '预测设置') return '预测参数';
  if (page === 'aim' && tab === '自动扳机' && !f.key.startsWith('triggerClass.')) {
    if (f.section.includes('瞬拉') || f.section.includes('陀螺仪')) return f.section;
    return '自动扳机流程';
  }
  return f.section;
}

// Pair X/Y or min/max adjacent fields side-by-side just like desktop FormKit!
function canPair(a, b) {
  if (!a || !b || a.type !== 'number' || b.type !== 'number') return false;
  const ak = a.key, bk = b.key;
  if (ak.endsWith('X') && bk === ak.slice(0, -1) + 'Y') return true;
  if (ak.endsWith('.min') && bk === ak.slice(0, -4) + '.max') return true;
  if (ak.includes('.x_') && bk === ak.replace('.x_', '.y_')) return true;
  if (ak.includes('.near_size_') && bk === ak.replace('.near_size_', '.far_size_')) return true;
  if (ak === 'weakY.top' && bk === 'weakY.bottom') return true;
  if (ak === 'weakX.left' && bk === 'weakX.right') return true;
  return false;
}

function buildFieldRow(f) {
  const row = document.createElement('div');
  row.className = 'field';
  row.dataset.search = (f.label + ' ' + f.section + ' ' + f.key).toLowerCase();
  const label = document.createElement('label');
  label.className = 'field-label';
  label.textContent = f.label;
  const id = 'field-' + controls.size;
  label.htmlFor = id;
  row.append(label);

  let input, initial = f.value;
  if (f.type === 'boolean') {
    const line = document.createElement('div');
    line.className = 'toggle-line';
    input = document.createElement('input');
    input.type = 'checkbox';
    input.checked = f.value;
    line.append(input, label);
    row.append(line);
    row.classList.add('boolean');
  } else if (f.type === 'choice') {
    input = document.createElement('select');
    for (const [i, v] of f.options.entries()) option(input, v, f.optionLabels?.[i] || v || '默认');
    if (!f.options.includes(f.value)) option(input, f.value, f.value || '默认');
    input.value = f.value;
    row.append(input);
  } else if (f.type === 'text') {
    input = document.createElement('input');
    input.type = 'text';
    input.value = f.value || '';
    if (f.maxLength) input.maxLength = f.maxLength;
    row.append(input);
  } else {
    const box = document.createElement('div');
    box.className = 'number-box';
    input = document.createElement('input');
    input.type = 'number';
    input.min = f.min; input.max = f.max;
    input.step = f.integer ? '1' : 'any';
    input.inputMode = 'decimal';
    initial = numeric(f.value);
    input.value = initial;
    box.append(input);
    for (const [symbol, sign] of [['−', -1], ['+', 1]]) {
      const button = document.createElement('button');
      button.type = 'button'; button.textContent = symbol;
      button.addEventListener('click', () => {
        if (busy || input.disabled) return;
        const val = input.value === '' ? initial : Number(input.value);
        input.value = Number(Math.min(f.max, Math.max(f.min, val + sign * f.step)).toFixed(7));
        input.dispatchEvent(new Event('input'));
      });
      box.append(button);
    }
    row.append(box);
    const hint = document.createElement('span');
    hint.className = 'range-hint';
    hint.textContent = `${f.min} ~ ${f.max} · 步长 ${f.step}`;
    row.append(hint);
  }
  input.id = id;
  input.disabled = !!f.disabled;
  row.classList.toggle('disabled', !!f.disabled);
  const update = () => {
    const value = f.type === 'boolean' ? input.checked
      : (f.type === 'choice' || f.type === 'text') ? input.value
      : input.value === '' ? null : Number(input.value);
    if (value === initial) changes.delete(f.key); else changes.set(f.key, value);
    row.classList.toggle('changed', changes.has(f.key));
    $('saveHint').textContent = '点击右上角“应用并保存”生效';
    status();
  };
  input.addEventListener((f.type === 'number' || f.type === 'text') ? 'input' : 'change', update);
  controls.set(f.key, { input, row });
  return row;
}

function makeBankPills(items, activeVal, onChange) {
  const wrap = document.createElement('div');
  wrap.className = 'bank-pills';
  for (const [val, text] of items) {
    const b = document.createElement('button');
    b.type = 'button'; b.textContent = text;
    if (val === activeVal) b.className = 'active';
    b.addEventListener('click', () => {
      if (val !== activeVal && discard()) { onChange(val); render(); }
    });
    wrap.append(b);
  }
  return wrap;
}

function renderInlineKeyStrip(card, scope) {
  const strip = document.createElement('div');
  strip.className = 'key-strip';
  const lbl = document.createElement('span');
  lbl.className = 'field-label'; lbl.textContent = '绑定按键：';
  strip.append(lbl);
  const keys = scope.keys || [];
  if (!keys.length) {
    const sp = document.createElement('span'); sp.className = 'pill-muted'; sp.textContent = '未绑定';
    strip.append(sp);
  }
  for (const k of keys) {
    const chip = document.createElement('span'); chip.className = 'chip'; chip.textContent = k;
    const x = document.createElement('button'); x.type = 'button'; x.textContent = '×';
    x.addEventListener('click', () => runAction({ action: 'hotkey.setKeys', index: scope.index, keys: keys.filter(v => v !== k) }, `已移除按键 ${k}`));
    chip.append(x); strip.append(chip);
  }
  const picker = document.createElement('select');
  picker.className = 'mini';
  option(picker, '', '+ 选择按键');
  for (const k of (current.availableKeys || [])) if (k) option(picker, k, k);
  picker.addEventListener('change', () => {
    const k = picker.value;
    if (!k) return;
    runAction({ action: 'hotkey.setKeys', index: scope.index, keys: [...new Set([...keys, k])] }, `已添加按键 ${k}`);
  });
  strip.append(picker);
  card.append(strip);
}

function renderSegmentedBallisticCard(host, scope) {
  if (!scope || !scope.id.startsWith('hotkey:')) return;
  const meta = current?.ballisticMeta?.[scope.id];
  if (!meta) return;

  const card = document.createElement('section');
  card.className = 'card';
  const head = document.createElement('div');
  head.className = 'card-head';
  const h3 = document.createElement('h3');
  h3.textContent = `分段弹道快速调参 · ${meta.planName || '新建分段方案'}`;
  const acts = document.createElement('div');
  acts.className = 'card-actions';

  const ffSel = document.createElement('select');
  ffSel.className = 'mini';
  const ffNames = ['默认档 FF', '第二套 FF', '开镜档 FF'];
  for (let i = 0; i < 3; ++i) {
    const fx = Number(meta.ffX?.[i] ?? 0.91).toFixed(2);
    const fy = Number(meta.ffY?.[i] ?? 0.91).toFixed(2);
    option(ffSel, String(i), `${ffNames[i]} (${fx}/${fy})`);
  }
  let lastBank = 0;
  const btnScaleFf = document.createElement('button');
  btnScaleFf.type = 'button'; btnScaleFf.className = 'mini'; btnScaleFf.textContent = '按 FF 换算';
  acts.append(ffSel, btnScaleFf);
  head.append(h3, acts);
  card.append(head);

  const grid = document.createElement('div');
  grid.className = 'grid';

  const topBar = document.createElement('div');
  topBar.className = 'tab-toolbar';
  const nameIn = document.createElement('input');
  nameIn.type = 'text'; nameIn.placeholder = '方案名称';
  nameIn.value = meta.planName || `${scope.name} 分段弹道`;
  nameIn.style.width = '180px';
  const scaleIn = document.createElement('input');
  scaleIn.type = 'number'; scaleIn.min = 20; scaleIn.max = 300; scaleIn.step = 5; scaleIn.value = 100;
  scaleIn.style.width = '78px'; scaleIn.title = '整体倍率 %';
  const scaleLbl = document.createElement('span'); scaleLbl.className = 'field-label'; scaleLbl.textContent = '整体倍率(%)';
  const stepIn = document.createElement('input');
  stepIn.type = 'number'; stepIn.min = 1; stepIn.max = 100; stepIn.step = 1; stepIn.value = 8;
  stepIn.style.width = '68px';
  const stepLbl = document.createElement('span'); stepLbl.className = 'field-label'; stepLbl.textContent = '步长(ms)';
  topBar.append(nameIn, scaleLbl, scaleIn, stepLbl, stepIn);
  grid.append(topBar);

  const tuner = document.createElement('div');
  tuner.className = 'seg-tuner';
  const left = document.createElement('div');
  const segLabels = ['1·起步段', '2·前中段', '3·中后段', '4·尾段'];
  const segInputs = [];
  const segs = meta.segments || [{ durationMs: 300, dx: 0, dy: 2.5 }, { durationMs: 500, dx: 0, dy: 2.0 }, { durationMs: 700, dx: 0, dy: 1.8 }, { durationMs: 1000, dx: 0, dy: 1.5 }];

  const svg = document.createElementNS('http://www.w3.org/2000/svg', 'svg');
  svg.setAttribute('class', 'seg-svg');
  svg.setAttribute('viewBox', '0 0 320 220');

  function drawPreview() {
    const sc = Math.max(0.1, Number(scaleIn.value || 100) / 100);
    const st = Math.max(5, Number(stepIn.value || 20));
    const pts = [[0, 0]];
    let cx = 0, cy = 0;
    for (const s of segInputs) {
      const n = Math.max(1, Math.round(Number(s.dur.value || 0) / st));
      cx += Number(s.dx.value || 0) * sc * n;
      cy += Number(s.dy.value || 0) * sc * n;
      pts.push([cx, cy]);
    }
    let minX = -20, maxX = 20, minY = 0, maxY = 40;
    for (const [x, y] of pts) {
      minX = Math.min(minX, x); maxX = Math.max(maxX, x);
      minY = Math.min(minY, y); maxY = Math.max(maxY, y);
    }
    const spanX = Math.max(40, maxX - minX);
    const spanY = Math.max(40, maxY - minY);
    const mapX = x => 30 + ((x - minX) / spanX) * 260;
    const mapY = y => 20 + ((y - minY) / spanY) * 180;
    const d = pts.map(([x, y], i) => `${i ? 'L' : 'M'}${mapX(x).toFixed(1)},${mapY(y).toFixed(1)}`).join(' ');
    svg.replaceChildren();
    const path = document.createElementNS('http://www.w3.org/2000/svg', 'path');
    path.setAttribute('d', d); path.setAttribute('fill', 'none');
    path.setAttribute('stroke', '#d5b56b'); path.setAttribute('stroke-width', '2.4');
    svg.append(path);
    for (const [x, y] of pts) {
      const c = document.createElementNS('http://www.w3.org/2000/svg', 'circle');
      c.setAttribute('cx', mapX(x).toFixed(1)); c.setAttribute('cy', mapY(y).toFixed(1));
      c.setAttribute('r', '3.5'); c.setAttribute('fill', '#f0ede6');
      svg.append(c);
    }
  }

  for (let i = 0; i < 4; ++i) {
    const row = document.createElement('div');
    row.className = 'seg-row';
    const lbl = document.createElement('label'); lbl.textContent = segLabels[i];
    const dur = document.createElement('input'); dur.type = 'number'; dur.min = 0; dur.max = 10000; dur.step = 50; dur.value = segs[i]?.durationMs ?? 500; dur.title = '持续时长 ms';
    const dy = document.createElement('input'); dy.type = 'number'; dy.min = -30; dy.max = 60; dy.step = 0.2; dy.value = segs[i]?.dy ?? 2.0; dy.title = '下压 Y (counts/步)';
    const dx = document.createElement('input'); dx.type = 'number'; dx.min = -30; dx.max = 30; dx.step = 0.2; dx.value = segs[i]?.dx ?? 0; dx.title = '左右 X (counts/步)';
    for (const inp of [dur, dy, dx]) inp.addEventListener('input', drawPreview);
    row.append(lbl, dur, dy, dx);
    left.append(row);
    segInputs.push({ dur, dx, dy });
  }
  scaleIn.addEventListener('input', drawPreview);
  stepIn.addEventListener('input', drawPreview);

  btnScaleFf.addEventListener('click', () => {
    const b = Number(ffSel.value);
    const fx0 = Number(meta.ffX?.[lastBank] ?? 0.91), fx1 = Number(meta.ffX?.[b] ?? 0.91);
    const fy0 = Number(meta.ffY?.[lastBank] ?? 0.91), fy1 = Number(meta.ffY?.[b] ?? 0.91);
    const rx = (fx0 > 0.01 && fx1 > 0.01) ? fx0 / fx1 : 1;
    const ry = (fy0 > 0.01 && fy1 > 0.01) ? fy0 / fy1 : 1;
    for (const s of segInputs) {
      s.dx.value = (Number(s.dx.value || 0) * rx).toFixed(2);
      s.dy.value = (Number(s.dy.value || 0) * ry).toFixed(2);
    }
    lastBank = b;
    drawPreview();
  });

  const btnRow = document.createElement('div');
  btnRow.className = 'tab-toolbar';
  btnRow.style.marginTop = '10px';
  const collectPayload = overwrite => ({
    action: 'ballistic.saveSegments',
    hotkeyIndex: scope.index,
    name: nameIn.value,
    stepMs: Number(stepIn.value || 20),
    scale: Number(scaleIn.value || 100) / 100,
    overwrite,
    segments: segInputs.map(s => ({ durationMs: Number(s.dur.value || 0), dx: Number(s.dx.value || 0), dy: Number(s.dy.value || 0) }))
  });
  const btnOver = document.createElement('button');
  btnOver.type = 'button'; btnOver.className = 'primary mini'; btnOver.textContent = '覆盖当前方案并立即生效';
  btnOver.addEventListener('click', () => runAction(collectPayload(true), '已更新并激活分段弹道'));
  const btnNew = document.createElement('button');
  btnNew.type = 'button'; btnNew.className = 'mini'; btnNew.textContent = '另存为新方案';
  btnNew.addEventListener('click', () => runAction(collectPayload(false), '已保存并激活新分段弹道'));
  btnRow.append(btnOver, btnNew);
  left.append(btnRow);

  tuner.append(left, svg);
  grid.append(tuner);
  card.append(grid);
  host.append(card);
  drawPreview();
}

function renderOverview() {
  const cv = $('customView');
  cv.replaceChildren();
  const pad = document.createElement('div'); pad.className = 'custom-pad';
  const wrap = document.createElement('div'); wrap.className = 'custom-inner';
  const live = current.live || {};

  const hero = document.createElement('div'); hero.className = 'hero-card';
  const heroText = document.createElement('div');
  const hTitle = document.createElement('div'); hTitle.className = 'hero-title';
  hTitle.textContent = `Apotheosis · ${live.inferenceRunning ? '推理运行中' : '待机中'}`;
  const hSub = document.createElement('div'); hSub.className = 'hero-sub';
  hSub.textContent = `当前配置：${current.profile || '—'} · 生效分组：${live.activeGroup || '默认'} · 控制设备：${live.inputMethod || '—'} · 采集：${live.captureSource || '—'}`;
  heroText.append(hTitle, hSub);
  hero.append(heroText);
  wrap.append(hero);

  const metrics = document.createElement('div'); metrics.className = 'metric-grid';
  for (const [k, v, ok] of [
    ['推理引擎', live.inferenceRunning ? '运行中' : '未启动', live.inferenceRunning],
    ['AI 模型', live.model || '未选择', false],
    ['热键配置', `${live.hotkeyCount ?? 0} 套`, false],
    ['弹道压枪', live.recoilEnabled ? '已启用' : '已关闭', live.recoilEnabled],
    ['自动爆闪', live.flashEnabled ? '已启用' : '已关闭', live.flashEnabled],
    ['世界模型', live.worldEnabled ? '已启用' : '已关闭', live.worldEnabled],
  ]) {
    const mc = document.createElement('div'); mc.className = 'metric-card';
    const ml = document.createElement('div'); ml.className = 'metric-label'; ml.textContent = k;
    const mv = document.createElement('div'); mv.className = 'metric-val' + (ok ? ' ok' : ''); mv.textContent = v;
    mc.append(ml, mv); metrics.append(mc);
  }
  wrap.append(metrics);

  const pCard = document.createElement('section'); pCard.className = 'card';
  const pHead = document.createElement('div'); pHead.className = 'card-head';
  const pH3 = document.createElement('h3'); pH3.textContent = '配置文件管理';
  pHead.append(pH3); pCard.append(pHead);
  const pBody = document.createElement('div'); pBody.className = 'grid';
  const pRow = document.createElement('div'); pRow.className = 'tab-toolbar';
  const pSel = document.createElement('select');
  for (const n of (current.profiles || [])) option(pSel, n, n);
  pSel.value = current.activeProfile || '';
  const btnSwitch = document.createElement('button'); btnSwitch.type = 'button'; btnSwitch.className = 'primary'; btnSwitch.textContent = '切换配置';
  btnSwitch.addEventListener('click', () => { if (pSel.value) runAction({ action: 'profile.switch', name: pSel.value }, `已切换到：${pSel.value}`); });
  const btnSaveAs = document.createElement('button'); btnSaveAs.type = 'button'; btnSaveAs.textContent = '另存为新配置';
  btnSaveAs.addEventListener('click', () => {
    const name = prompt('请输入新配置文件名称：');
    if (name && name.trim()) runAction({ action: 'profile.saveAs', name: name.trim() }, `已另存为：${name.trim()}`);
  });
  const btnDel = document.createElement('button'); btnDel.type = 'button'; btnDel.className = 'danger'; btnDel.textContent = '删除所选';
  btnDel.addEventListener('click', () => {
    if (pSel.value && confirm(`确定删除配置文件「${pSel.value}」吗？`)) runAction({ action: 'profile.delete', name: pSel.value }, `已删除：${pSel.value}`);
  });
  pRow.append(pSel, btnSwitch, btnSaveAs, btnDel);
  pBody.append(pRow); pCard.append(pBody); wrap.append(pCard);

  pad.append(wrap); cv.append(pad);
}

async function fetchLogs() {
  try {
    const data = await api('/api/logs');
    logLines = data.lines || [];
    if (page === 'logs') renderLogsView();
  } catch (_) {}
}

function renderLogsView() {
  const cv = $('customView'); cv.replaceChildren();
  const pad = document.createElement('div'); pad.className = 'custom-pad';
  const wrap = document.createElement('div'); wrap.className = 'custom-inner';
  const bar = document.createElement('div'); bar.className = 'tab-toolbar';
  const lvl = document.createElement('select');
  for (const [v, t] of [['all', '全部级别'], ['info', '仅信息'], ['warn', '仅警告'], ['error', '仅错误']]) option(lvl, v, t);
  lvl.value = logLevel; lvl.addEventListener('change', () => { logLevel = lvl.value; renderLogsView(); });
  const btnRef = document.createElement('button'); btnRef.type = 'button'; btnRef.textContent = '刷新日志';
  btnRef.addEventListener('click', fetchLogs);
  const btnClr = document.createElement('button'); btnClr.type = 'button'; btnClr.className = 'danger'; btnClr.textContent = '清空日志';
  btnClr.addEventListener('click', async () => { await runAction({ action: 'logs.clear' }, '已清空日志'); fetchLogs(); });
  const filtered = logLines.filter(line => {
    if (logLevel === 'all') return true;
    const low = line.toLowerCase();
    if (logLevel === 'error') return low.includes('error') || low.includes('err') || low.includes('失败');
    if (logLevel === 'warn') return low.includes('warn') || low.includes('警告');
    return !low.includes('error') && !low.includes('warn');
  });
  const btnCpy = document.createElement('button'); btnCpy.type = 'button'; btnCpy.textContent = '复制全部';
  btnCpy.addEventListener('click', () => { navigator.clipboard?.writeText(filtered.join('\n')); message('已复制到剪贴板'); });
  bar.append(lvl, btnRef, btnCpy, btnClr);
  const box = document.createElement('pre'); box.className = 'log-box';
  box.textContent = filtered.join('\n') || '暂无日志输出。';
  wrap.append(bar, box); pad.append(wrap); cv.append(pad);
  box.scrollTop = box.scrollHeight;
}

function renderLuaEditor(container) {
  const scripts = current.luaScripts || [];
  if (!scripts.some(s => s.id === editingLuaId)) editingLuaId = scripts[0]?.id || '';
  const active = scripts.find(s => s.id === editingLuaId);
  const card = document.createElement('section'); card.className = 'card';
  const head = document.createElement('div'); head.className = 'card-head';
  const h3 = document.createElement('h3'); h3.textContent = 'Lua 脚本编辑器';
  const acts = document.createElement('div'); acts.className = 'card-actions';
  const sel = document.createElement('select'); sel.className = 'mini';
  option(sel, '', '— 新建脚本 —');
  for (const s of scripts) option(sel, s.id, s.name || s.id);
  sel.value = editingLuaId; sel.addEventListener('change', () => { editingLuaId = sel.value; render(); });
  acts.append(sel); head.append(h3, acts); card.append(head);
  const body = document.createElement('div'); body.className = 'grid';
  const nameInput = document.createElement('input');
  nameInput.type = 'text'; nameInput.placeholder = '脚本名称'; nameInput.value = active?.name || '';
  const area = document.createElement('textarea');
  area.className = 'lua-editor'; area.placeholder = '-- 在此编写 Lua 脚本'; area.value = active?.source || '';
  const row = document.createElement('div'); row.className = 'tab-toolbar';
  const btnSave = document.createElement('button'); btnSave.type = 'button'; btnSave.className = 'primary'; btnSave.textContent = '保存并设为当前脚本';
  btnSave.addEventListener('click', () => runAction({ action: 'lua.save', id: editingLuaId, name: nameInput.value, source: area.value, activate: true }, 'Lua 脚本已保存'));
  const btnDel = document.createElement('button'); btnDel.type = 'button'; btnDel.className = 'danger'; btnDel.textContent = '删除脚本'; btnDel.disabled = !editingLuaId;
  btnDel.addEventListener('click', () => { if (editingLuaId && confirm('确定删除此脚本？')) { const id = editingLuaId; editingLuaId = ''; runAction({ action: 'lua.delete', id }, '已删除脚本'); } });
  row.append(btnSave, btnDel); body.append(nameInput, area, row); card.append(body); container.append(card);
}

function renderTabToolbar(scope) {
  const bar = $('tabToolbar');
  bar.replaceChildren(); bar.hidden = true;
  if (!scope) return;
  const addBtn = (text, cls, fn) => {
    bar.hidden = false;
    const b = document.createElement('button'); b.type = 'button'; b.className = 'mini ' + cls; b.textContent = text;
    b.addEventListener('click', fn); bar.append(b);
  };
  if (page === 'aim' && tab === '瞄点偏移' && scope.id.startsWith('hotkey:')) {
    addBtn('+ 添加瞄准类别', 'primary', () => {
      const cid = prompt('请输入类别 ID（数字，如 0=头 1=身）：', '0');
      if (cid !== null && /^\d+$/.test(cid.trim())) runAction({ action: 'aimClass.add', hotkeyIndex: scope.index, classId: Number(cid.trim()) }, `已添加类别 ${cid.trim()}`);
    });
  } else if (page === 'aim' && tab === '自动扳机' && scope.id.startsWith('hotkey:')) {
    addBtn('+ 添加扳机类别', 'primary', () => {
      const cid = prompt('请输入扳机类别 ID（数字）：', '0');
      if (cid !== null && /^\d+$/.test(cid.trim())) runAction({ action: 'triggerClass.add', hotkeyIndex: scope.index, classId: Number(cid.trim()) }, `已添加扳机类别 ${cid.trim()}`);
    });
  } else if (page === 'flash') {
    addBtn('+ 添加类别爆闪规则', 'primary', () => {
      const cid = prompt('请输入类别 ID（数字）：', '0');
      if (cid !== null && /^\d+$/.test(cid.trim())) runAction({ action: 'flashRule.add', classId: Number(cid.trim()) }, `已添加类别 ${cid.trim()} 规则`);
    });
  } else if (page === 'crosshair') {
    addBtn('+ 添加找色颜色档', 'primary', () => {
      const name = prompt('请输入颜色名称：', 'Custom');
      if (name !== null) {
        const isHk = scope.id.startsWith('hotkey:');
        runAction({ action: 'color.add', target: isHk ? 'hotkey' : 'global', hotkeyIndex: isHk ? scope.index : -1, name }, '已添加颜色档');
      }
    });
  } else if (page === 'laser') {
    addBtn('+ 添加镭射颜色档', 'primary', () => {
      const name = prompt('请输入镭射颜色名称：', 'Laser');
      if (name !== null) runAction({ action: 'color.add', target: 'laser', name }, '已添加镭射颜色档');
    });
  }
}

function render() {
  if (!current) return;
  renderNav();
  controls.clear();
  $('cards').replaceChildren();
  $('tabs').replaceChildren();
  $('inlineWidgetHost').replaceChildren();

  $('profile').textContent = current.profile || '当前配置';
  $('activeGroup').textContent = '生效分组：' + (current.activeGroup || '默认');

  const isCustomOnly = (navGroup === 'overview' || page === 'logs');
  $('customView').hidden = !isCustomOnly;
  $('settingsView').hidden = isCustomOnly;
  if (navGroup === 'overview') { renderOverview(); status(); return; }
  if (page === 'logs') { renderLogsView(); status(); return; }

  const showPanel = isHotkeyScopedPage(page);
  $('hotkeyPanel').hidden = !showPanel;
  $('settingsView').classList.toggle('no-panel', !showPanel);
  if (showPanel) renderHotkeyList();

  $('tabs').hidden = page !== 'aim';
  if (page === 'aim') {
    for (const label of aimTabs) {
      const button = document.createElement('button');
      button.type = 'button'; button.textContent = label;
      button.setAttribute('aria-pressed', String(label === tab));
      button.addEventListener('click', () => { if (label !== tab && discard()) { tab = label; render(); } });
      $('tabs').append(button);
    }
  }

  const scope = current.scopes.find(s => s.id === selected);
  renderTabToolbar(scope);
  if (page === 'ballistic' && scope?.id.startsWith('hotkey:')) {
    renderSegmentedBallisticCard($('inlineWidgetHost'), scope);
  }
  $('empty').textContent = scope ? '没有匹配的参数。' : '请在「瞄准设置 → 瞄点偏移」为热键选择此瞄准方式。';

  // Bucket fields into ordered desktop sections
  const sectionOrder = [];
  const sectionFields = new Map();
  for (const f of scope?.fields || []) {
    if (!onPage(f, scope)) continue;
    const secName = desktopSectionName(f);
    if (!sectionFields.has(secName)) { sectionFields.set(secName, []); sectionOrder.push(secName); }
    sectionFields.get(secName).push(f);
  }

  for (const secName of sectionOrder) {
    const flist = sectionFields.get(secName);
    const firstKey = flist[0]?.key || '';
    const card = document.createElement('section'); card.className = 'card';
    const head = document.createElement('div'); head.className = 'card-head';
    const title = document.createElement('h3'); title.textContent = secName;
    const cardActs = document.createElement('div'); cardActs.className = 'card-actions';

    // Desktop 3-bank switcher inside 瞄准控制器
    if (page === 'aim' && tab === '瞄准与轨迹' && secName === '瞄准控制器') {
      cardActs.append(makeBankPills([['main', '默认参数'], ['secondary', '第二套参数'], ['scope', '开镜参数']], pidBank, v => { pidBank = v; }));
    }
    // Desktop 3-bank + single magnification dropdown inside 预测设置
    if (page === 'aim' && tab === '预测设置' && secName === '预测参数') {
      cardActs.append(makeBankPills([['main', '默认'], ['secondary', '第二套'], ['scope', '开镜']], predBank, v => { predBank = v; }));
      const sel = document.createElement('select'); sel.className = 'mini';
      for (const m of predScopes) option(sel, m, `${m} 倍镜`);
      sel.value = predMag;
      sel.addEventListener('change', () => { predMag = sel.value; render(); });
      cardActs.append(sel);
    }
    // Desktop 2-bank switcher inside 自动扳机流程
    if (page === 'aim' && tab === '自动扳机' && secName === '自动扳机流程') {
      cardActs.append(makeBankPills([['trigger', '主扳机'], ['secondaryTrigger', '第二套扳机']], trigBank, v => { trigBank = v; }));
    }

    // Per-class / rule / color card actions
    const clsMatch = firstKey.match(/^class\.(\d+)\./);
    if (clsMatch && scope.id.startsWith('hotkey:')) {
      const ci = Number(clsMatch[1]);
      const up = document.createElement('button'); up.type = 'button'; up.className = 'mini'; up.textContent = '↑'; up.disabled = ci === 0;
      up.addEventListener('click', () => runAction({ action: 'aimClass.move', hotkeyIndex: scope.index, classIndex: ci, delta: -1 }, '已上移优先级'));
      const dn = document.createElement('button'); dn.type = 'button'; dn.className = 'mini'; dn.textContent = '↓'; dn.disabled = ci >= (scope.aimClassCount - 1);
      dn.addEventListener('click', () => runAction({ action: 'aimClass.move', hotkeyIndex: scope.index, classIndex: ci, delta: 1 }, '已下移优先级'));
      const del = document.createElement('button'); del.type = 'button'; del.className = 'mini danger'; del.textContent = '删除';
      del.addEventListener('click', () => runAction({ action: 'aimClass.delete', hotkeyIndex: scope.index, classIndex: ci }, '已删除类别'));
      cardActs.append(up, dn, del);
    }
    const tcMatch = firstKey.match(/^triggerClass\.(\d+)\./);
    if (tcMatch && scope.id.startsWith('hotkey:')) {
      const ci = Number(tcMatch[1]);
      const del = document.createElement('button'); del.type = 'button'; del.className = 'mini danger'; del.textContent = '删除';
      del.addEventListener('click', () => runAction({ action: 'triggerClass.delete', hotkeyIndex: scope.index, classIndex: ci }, '已删除扳机类别'));
      cardActs.append(del);
    }
    const flMatch = firstKey.match(/^flash\.class\.(\d+)\./);
    if (flMatch) {
      const cid = Number(flMatch[1]);
      const del = document.createElement('button'); del.type = 'button'; del.className = 'mini danger'; del.textContent = '删除';
      del.addEventListener('click', () => runAction({ action: 'flashRule.delete', classId: cid }, `已删除类别 ${cid} 规则`));
      cardActs.append(del);
    }
    const colMatch = firstKey.match(/^(crosshair\.color|color|laserColor)\.(\d+)\./);
    if (colMatch) {
      const kind = colMatch[1] === 'laserColor' ? 'laser' : (colMatch[1] === 'color' ? 'global' : 'hotkey');
      const ci = Number(colMatch[2]);
      const del = document.createElement('button'); del.type = 'button'; del.className = 'mini danger'; del.textContent = '删除';
      del.addEventListener('click', () => runAction({ action: 'color.delete', target: kind, hotkeyIndex: scope.index ?? -1, colorIndex: ci }, '已删除颜色档'));
      cardActs.append(del);
    }

    head.append(title, cardActs);
    card.append(head);

    // Inline bound-key chips inside 触发按键与启用 card!
    if (page === 'aim' && tab === '按键与目标' && secName === '触发按键与启用' && scope.id.startsWith('hotkey:')) {
      renderInlineKeyStrip(card, scope);
    }

    const grid = document.createElement('div');
    grid.className = 'grid';
    for (let i = 0; i < flist.length; ++i) {
      if (i + 1 < flist.length && canPair(flist[i], flist[i + 1])) {
        const pair = document.createElement('div');
        pair.className = 'pair-row';
        pair.append(buildFieldRow(flist[i]), buildFieldRow(flist[i + 1]));
        grid.append(pair);
        ++i;
      } else {
        grid.append(buildFieldRow(flist[i]));
      }
    }
    card.append(grid);
    $('cards').append(card);
  }

  if (page === 'lua') renderLuaEditor($('cards'));
  filter();
  status();
}

function discard() {
  if (busy || (changes.size && !confirm('切换会丢弃尚未应用的修改，继续吗？'))) return false;
  changes.clear(); message(''); return true;
}

for (const button of $('primaryNav').querySelectorAll('button')) {
  button.addEventListener('click', () => {
    if (!current || navGroup === button.dataset.group || !discard()) return;
    navGroup = button.dataset.group;
    const subs = NAV[navGroup].subs;
    page = subs.length ? subs[0].id : 'overview';
    $('search').value = '';
    scopeOptions();
    render();
    if (page === 'logs') fetchLogs();
  });
}

function filter() {
  const query = $('search').value.trim().toLowerCase();
  let count = $('inlineWidgetHost').children.length;
  for (const card of $('cards').children) {
    const rows = card.querySelectorAll('.field');
    if (!rows.length) { count++; continue; }
    let visible = false;
    for (const row of rows) {
      row.hidden = !row.dataset.search.includes(query);
      visible ||= !row.hidden;
    }
    card.hidden = !visible;
    if (visible) count++;
  }
  $('empty').hidden = count !== 0;
}

async function load(manual = false) {
  if (busy) return;
  if (manual && changes.size && !confirm('重新读取将丢弃网页上尚未应用的修改，继续吗？')) return;
  if (!manual && (changes.size || $('form').contains(document.activeElement) || $('inlineWidgetHost').contains(document.activeElement))) return;
  busy = true; status();
  if (manual) $('form').inert = true;
  try {
    const data = await api('/api/state'); online = true;
    if (!manual && (changes.size || $('form').contains(document.activeElement) || $('inlineWidgetHost').contains(document.activeElement))) return;
    if (!current || data.revision !== current.revision || manual) {
      current = data; changes.clear(); syncTopProfiles(); selectors(); render();
    } else {
      current.live = data.live;
      if (navGroup === 'overview') renderOverview();
    }
    if (manual) message('已读取本机最新参数。');
    else if ($('message').classList.contains('error')) message('连接已恢复。');
  } catch (e) {
    online = false;
    message(e.message === 'Failed to fetch' || e.name === 'AbortError'
      ? '连接失败，请确认服务已开启、两台电脑在同一局域网，且防火墙允许访问。' : e.message, true);
  } finally { busy = false; if (manual) $('form').inert = false; status(); }
}

$('apply').addEventListener('click', async () => {
  if (busy || !changes.size) return;
  for (const key of changes.keys()) {
    const { input, row } = controls.get(key);
    if (changes.get(key) === null || !input.checkValidity()) {
      $('search').value = ''; filter(); row.scrollIntoView({ block: 'center' }); input.focus();
      message('请填写有效数值，并保持在标注范围内。', true); return;
    }
  }
  busy = true; status(); $('form').inert = true;
  try {
    const data = await api('/api/apply', { scope: selected, revision: current.revision, changes: Object.fromEntries(changes) });
    current = data; online = true; changes.clear(); syncTopProfiles(); selectors(); render();
    message('已应用并保存，本机参数已同步。');
    $('saveHint').textContent = '最近保存：' + new Date().toLocaleTimeString();
  } catch (e) {
    if (e.status === 401) online = false;
    message(e.status ? e.message : '连接中断，保存结果尚未确认。请重新读取本机参数后再继续。', true);
  } finally { busy = false; $('form').inert = false; status(); }
});

$('reload').addEventListener('click', () => load(true));
$('profileQuick').addEventListener('change', () => {
  const name = $('profileQuick').value;
  if (name && name !== current?.activeProfile) runAction({ action: 'profile.switch', name }, `已切换到配置：${name}`);
});
$('btnAddHotkey').addEventListener('click', () => {
  const name = prompt('新热键名称：', `Aim ${current?.scopes?.length || 1}`);
  if (name !== null) runAction({ action: 'hotkey.add', name: name.trim(), group: selectedGroup === '*' ? '' : selectedGroup }, '已新增热键');
});
$('btnDupHotkey').addEventListener('click', () => {
  const scope = current?.scopes.find(s => s.id === selected);
  if (scope?.id.startsWith('hotkey:')) runAction({ action: 'hotkey.duplicate', index: scope.index }, '已复制热键');
});
$('btnDelHotkey').addEventListener('click', () => {
  const scope = current?.scopes.find(s => s.id === selected);
  if (scope?.id.startsWith('hotkey:') && confirm(`确定删除热键「${scope.name}」吗？`)) {
    runAction({ action: 'hotkey.delete', index: scope.index }, '已删除热键');
  }
});
$('group').addEventListener('change', () => {
  if (changes.size && !confirm('切换分组会丢弃尚未应用的修改，继续吗？')) { $('group').value = selectedGroup; return; }
  selectedGroup = $('group').value; scopeOptions(); changes.clear(); message(''); render();
});
$('search').addEventListener('input', filter);
$('form').addEventListener('submit', event => event.preventDefault());
window.addEventListener('beforeunload', event => { if (changes.size) { event.preventDefault(); event.returnValue = ''; } });

if (!token) {
  message('请使用 Apotheosis「局域网调参」页面复制的完整地址打开。', true);
  status();
} else {
  load();
  setInterval(() => {
    if (document.hidden) return;
    if (page === 'logs') fetchLogs();
    else load();
  }, 2500);
}
