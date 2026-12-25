const $ = id => document.getElementById(id);
const ctx = $('stage').getContext('2d');
const line = $('line');
const projects = new Map();
const images = new Map();

let appConfig = { mediapipe_ready: false, native_renderer: false, clips: ['idle'], demo_levels: [] };
let active = null;
let pending = null;
let epoch = 0;
let lastKey = '';
let dragPointer = null;
let clipStartTime = performance.now();

async function post(op, data) {
  const r = await fetch('/quick/' + op, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify(data || {}),
  });
  if (!r.ok) throw Error(await r.text());
  return r.json();
}

function safeFilename(name) {
  return (name || 'avatar').replace(/[\\/:*?"<>|\x00-\x1f]/g, '_').trim() || 'avatar';
}

function addProject(p, replaceId = null) {
  const select = $('roles');
  if (replaceId && replaceId !== p.id && projects.has(replaceId)) {
    projects.delete(replaceId);
    for (const opt of Array.from(select.options)) {
      if (opt.value === replaceId) {
        opt.remove();
        break;
      }
    }
  }
  if (!projects.has(p.id)) {
    select.add(new Option(`${p.name} (${p.id.slice(0, 6)})`, p.id));
  }
  projects.set(p.id, p);
}

function refresh(p) {
  $('roles').value = p.id;
  $('save').disabled = false;
  $('download').hidden = !p.saved;
  $('download').href = '/quick-files/' + p.id + '/front.ems1';
  $('download').download = safeFilename(p.name) + '_portrait.ems1';
}

async function loadImage(src) {
  const img = new Image();
  img.src = src;
  await img.decode();
  return img;
}

async function selectProject(p, token) {
  if (!images.has(p.id)) {
    const root = '/quick-files/' + p.id + '/';
    const [frames, source] = await Promise.all([
      Promise.all([0, 1, 2, 3].map(i => loadImage(root + i + '.png'))),
      p.boxes ? loadImage(root + 'source.png').catch(() => null) : null,
    ]);
    images.set(p.id, { frames, source });
  }
  if (token !== epoch) return;
  active = p;
  pending = null;
  lastKey = '';
  clipStartTime = performance.now();
  refresh(p);
  $('empty').hidden = true;
  location.hash = p.id;
  paintInspection();
  const kb = p.ems1Bytes ? ` · ${(p.ems1Bytes / 1024).toFixed(1)} KB` : '';
  $('status').textContent = p.method + kb + (p.saved ? ' · 已保存实包' : ' · 预览就绪');
  draw();
}

let rendering = false;
let nextRequest = 0;

function currentTalkLevel(ms) {
  const levels = audioLevels || appConfig.demo_levels;
  if (!levels || !levels.length || line.paused) return 0;
  const idx = Math.floor(ms / 40) % levels.length;
  return levels[idx] || 0;
}

async function drawNative() {
  const token = epoch;
  const role = active;
  if (!role || rendering || performance.now() < nextRequest) return;

  const clip = $('clipSelect').value || 'idle';
  const audioMs = Math.floor(line.currentTime * 1000);
  // Decouple animation clock from the 2.2s demo audio loop so longer clips (e.g. idle
  // blinking at 2650ms) never truncate or skip frames while audio is playing.
  const animMs = Math.floor(performance.now() - clipStartTime);
  const bucket = Math.floor(animMs / 40);
  const talk = currentTalkLevel(audioMs);
  const ptrKey = dragPointer ? `${dragPointer[0]},${dragPointer[1]},1` : '0';
  const key = `${role.id}:${clip}:${bucket}:${talk.toFixed(2)}:${ptrKey}`;
  if (key === lastKey) return;

  rendering = true;
  nextRequest = performance.now() + 40;
  try {
    const res = await fetch('/quick/pose', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        id: role.id,
        clip,
        ms: bucket * 40,
        dt: 40,
        talk,
        pointer: dragPointer,
      }),
    });
    if (!res.ok) throw Error(await res.text());
    const bitmap = await createImageBitmap(await res.blob());
    if (epoch === token && active?.id === role.id) {
      ctx.drawImage(bitmap, 0, 0);
      lastKey = key;
    }
    bitmap.close();
  } catch (e) {
    if (epoch === token) {
      report(e);
      nextRequest = performance.now() + 1000;
    }
  } finally {
    rendering = false;
  }
}

function draw() {
  if (!active || pending) return;
  if (appConfig.native_renderer) {
    drawNative();
    return;
  }
  const ms = Math.floor(line.currentTime * 1000);
  const talk = currentTalkLevel(ms);
  const frameIdx = talk > 0.14 ? 1 : 0;
  const key = `fb:${active.id}:${frameIdx}`;
  if (key === lastKey) return;
  ctx.drawImage(images.get(active.id).frames[frameIdx], 0, 0);
  lastKey = key;
}

function tick() {
  draw();
  requestAnimationFrame(tick);
}

function report(e) {
  $('status').textContent = e && e.message ? e.message : String(e);
}

async function submitImport(q, token) {
  const p = await post('import', q);
  if (token !== epoch) return;
  if (p.needsAnchors) {
    const img = await loadImage(p.image);
    if (token !== epoch) return;
    pending = { q, anchors: [] };
    ctx.clearRect(0, 0, 480, 480);
    ctx.drawImage(img, 0, 0);
    $('empty').hidden = true;
    $('status').textContent = '未识别到可靠双眼，请点击画面左侧眼睛中心。';
    return;
  }
  addProject(p);
  await selectProject(p, token);
  if (token === epoch && line.paused && line.currentTime === 0) {
    line.play().catch(() => {
      $('status').textContent += ' · 点击播放试听口型';
    });
  }
}

async function upload(f) {
  if (!f) return;
  if (f.size > 16 * 1024 * 1024) throw Error('图片超过 16 MiB');
  const token = ++epoch;
  active = null;
  pending = null;
  dragPointer = null;
  $('inspection').hidden = true;
  lastKey = '';
  $('save').disabled = true;
  $('download').hidden = true;
  $('empty').hidden = true;
  ctx.clearRect(0, 0, 480, 480);
  $('status').textContent = '正在从立绘生成 EMS1 实包…';

  const reader = new FileReader();
  const data = await new Promise((resolve, reject) => {
    reader.onload = () => resolve(reader.result);
    reader.onerror = reject;
    reader.readAsDataURL(f);
  });
  if (token !== epoch) return;

  const anchors = appConfig.mediapipe_ready
    ? await locateFace(f).catch(() => null)
    : null;
  if (token !== epoch) return;
  if (anchors?.multiple) throw Error('检测到多张脸，请裁出单个角色再导入。');

  await submitImport({
    image: data.split(',')[1],
    name: f.name.replace(/\.[^.]+$/, ''),
    anchors,
    method: anchors ? 'MediaPipe 眼嘴定位' : '后端自动/三点定位',
  }, token);
}

function stageCoords(e) {
  const r = $('stage').getBoundingClientRect();
  return [
    Math.max(0, Math.min(479, Math.round((e.clientX - r.left) * 479 / r.width))),
    Math.max(0, Math.min(479, Math.round((e.clientY - r.top) * 479 / r.height))),
  ];
}

$('stage').onclick = async e => {
  if (!pending) return;
  const [x, y] = stageCoords(e);
  pending.anchors.push([x, y]);
  ctx.fillStyle = '#189461';
  ctx.fillRect(x - 3, y - 3, 7, 7);
  if (pending.anchors.length < 3) {
    $('status').textContent = pending.anchors.length === 1 ? '请点击画面右侧眼睛中心' : '请点击嘴中心';
    return;
  }
  const q = { ...pending.q, anchors: pending.anchors, method: '手动三点定位' };
  pending = null;
  submitImport(q, epoch).catch(report);
};

// Interactive 2.5D drag-to-look preview on the 480x480 stage.
$('stage').onpointerdown = e => {
  if (pending || !active || !appConfig.native_renderer) return;
  const [x, y] = stageCoords(e);
  dragPointer = [x, y, true];
  e.target.setPointerCapture(e.pointerId);
};
$('stage').onpointermove = e => {
  if (!dragPointer) return;
  const [x, y] = stageCoords(e);
  dragPointer = [x, y, true];
};
$('stage').onpointerup = $('stage').onpointercancel = () => {
  dragPointer = null;
};

$('roles').onchange = () => {
  const p = projects.get($('roles').value);
  if (p) {
    pending = null;
    selectProject(p, ++epoch).catch(report);
  }
};
$('clipSelect').onchange = () => {
  clipStartTime = performance.now();
  lastKey = '';
};
$('file').onchange = e => {
  upload(e.target.files[0]).catch(report);
  e.target.value = '';
};
$('drop').ondragover = e => { e.preventDefault(); $('drop').classList.add('over'); };
$('drop').ondragleave = () => $('drop').classList.remove('over');
$('drop').ondrop = e => {
  e.preventDefault();
  $('drop').classList.remove('over');
  upload(e.dataTransfer.files[0]).catch(report);
};

$('save').onclick = async () => {
  const p = active;
  const token = epoch;
  $('save').disabled = true;
  try {
    const saved = await post('save', { id: p.id });
    addProject(saved);
    if (token === epoch) {
      active = saved;
      refresh(saved);
      $('status').textContent = '已从源工程重编并校验通过，可下载 EMS1 或使用 register_avatar.py 烧录到设备。';
    }
  } catch (e) {
    if (token === epoch) {
      report(e);
      $('save').disabled = false;
    }
  }
};

async function start() {
  const token = epoch;
  const initial = location.hash.slice(1);
  appConfig = await fetch('/api/config').then(r => r.json());

  const badge = $('mpBadge');
  if (appConfig.mediapipe_ready) {
    badge.textContent = 'MediaPipe 本地就绪';
    badge.classList.add('ok');
  } else {
    badge.textContent = '离线模式（NumPy + 三点定位）';
    badge.title = '可选运行 python3 tools/quick_face/fetch_mediapipe.py 启用浏览器 468 点人脸定位';
  }

  const clipLabels = {
    idle: 'idle · 待机', speak: 'speak · 说话', listen: 'listen · 倾听',
    wave: 'wave · 打招呼', happy: 'happy · 开心笑', wink: 'wink · 俏皮眨眼',
    sparkle: 'sparkle · 星星眼', shy: 'shy · 害羞脸红', think: 'think · 思考',
    surprise: 'surprise · 惊讶', angry: 'angry · 生气', sad: 'sad · 泪眼难过',
    cry: 'cry · 委屈掉泪', nod: 'nod · 点头', shake: 'shake · 摇头', sleepy: 'sleepy · 犯困',
  };
  const clipSel = $('clipSelect');
  clipSel.innerHTML = '';
  for (const name of (appConfig.clips || ['idle'])) {
    clipSel.add(new Option(clipLabels[name] || name, name));
  }

  const audio = await fetch('/quick-line.wav');
  if (!audio.ok) throw Error('试听台词加载失败');
  line.src = URL.createObjectURL(await audio.blob());

  const list = await post('list', {});
  list.forEach(addProject);
  const p = projects.get(initial) || list[0];
  if (p && token === epoch) await selectProject(p, token);
}

window.addEventListener('DOMContentLoaded', () => {
  start().catch(report);
  tick();
});
