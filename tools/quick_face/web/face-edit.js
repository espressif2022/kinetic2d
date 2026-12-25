async function locateFace(file) {
  const bitmap = await createImageBitmap(file);
  const worker = new Worker('/face-worker.js');
  try {
    return await new Promise(resolve => {
      const finish = value => { clearTimeout(timer); resolve(value); };
      const timer = setTimeout(() => finish(null), 12000);
      worker.onmessage = e => finish(e.data);
      worker.onerror = () => finish(null);
      worker.postMessage(bitmap, [bitmap]);
    });
  } finally {
    worker.terminate();
  }
}

let inspectRegion = [0, 0, 480, 480];
let gesture = null;

function paintSourceAnchors(source, points) {
  const canvas = $('sourceFrame');
  const g = canvas.getContext('2d');
  const [left, top, width, height] = inspectRegion;
  g.clearRect(0, 0, canvas.width, canvas.height);
  g.drawImage(source, ...inspectRegion, 0, 0, canvas.width, canvas.height);
  for (const [index, [x, y]] of points.entries()) {
    g.beginPath();
    g.arc((x - left) * canvas.width / width, (y - top) * canvas.height / height, 4, 0, Math.PI * 2);
    g.strokeStyle = '#18212a';
    g.lineWidth = 4;
    g.stroke();
    g.strokeStyle = index === 2 ? '#ff80bc' : '#4ff4e0';
    g.lineWidth = 2;
    g.stroke();
  }
}

function paintInspection() {
  if (!active || !images.has(active.id)) return;
  const { frames, source } = images.get(active.id);
  const boxes = active.boxes;
  if (boxes) {
    const points = active.anchors;
    const span = Math.max(14, points[1][0] - points[0][0]);
    const side = Math.min(480, Math.ceil(span * 2.65));
    const x = Math.max(0, Math.min(480 - side, Math.round((points[0][0] + points[1][0] - side) / 2)));
    const y = Math.max(0, Math.min(480 - side, Math.round((points[0][1] + points[2][1] - side) / 2)));
    inspectRegion = [x, y, side, side];
  } else {
    inspectRegion = [0, 0, 480, 480];
  }
  const states = [0, 2, 1];
  ['restFrame', 'eyeFrame', 'lipFrame'].forEach((id, i) => {
    const c = $(id);
    const g = c.getContext('2d');
    g.clearRect(0, 0, c.width, c.height);
    g.drawImage(frames[states[i]], ...inspectRegion, 0, 0, c.width, c.height);
  });
  $('sourceInspection').hidden = !source;
  $('inspection').hidden = false;
  $('eyeControls').hidden = !boxes;
  if (!boxes) return;
  if (source) paintSourceAnchors(source, active.anchors);

  const canvas = $('eyeFrame');
  const g = canvas.getContext('2d');
  const scale = canvas.width / inspectRegion[2];
  const idx = +$('eyeSide').value;
  $('undoStroke').disabled = !active.strokes?.length;
  $('hideEye').textContent = active.protect?.[idx] ? '取消该眼保护' : '该眼被遮挡';

  if (gesture?.stroke) {
    g.strokeStyle = '#ea9646';
    g.lineWidth = 5 * scale;
    g.lineCap = 'round';
    g.beginPath();
    for (const [x, y] of gesture.stroke) {
      g.lineTo((x - inspectRegion[0]) * scale, (y - inspectRegion[1]) * scale);
    }
    g.stroke();
    return;
  }
  const box = gesture ? rectFrom(gesture.a, gesture.b) : boxes[idx];
  g.strokeStyle = gesture && gesture.protect ? '#ea9646' : '#008060';
  g.lineWidth = 1.5;
  g.strokeRect(
    (box[0] - inspectRegion[0]) * scale,
    (box[1] - inspectRegion[1]) * scale,
    (box[2] - box[0]) * scale,
    (box[3] - box[1]) * scale
  );
}

function rectFrom(a, b) {
  return [Math.min(a[0], b[0]), Math.min(a[1], b[1]), Math.max(a[0], b[0]), Math.max(a[1], b[1])];
}

function eyePoint(e) {
  const r = e.currentTarget.getBoundingClientRect();
  return [e.clientX - r.left, e.clientY - r.top].map((v, i) =>
    Math.max(0, Math.min(479, Math.round(inspectRegion[i] + v * inspectRegion[2] / (i ? r.height : r.width))))
  );
}

$('eyeSide').onchange = paintInspection;
$('eyeFrame').onpointerdown = e => {
  if (!active?.boxes) return;
  const p = eyePoint(e);
  gesture = { a: p, b: p, protect: $('protect').checked, id: active.id, eye: +$('eyeSide').value };
  if ($('brush').checked) gesture.stroke = [p];
  e.target.setPointerCapture(e.pointerId);
  paintInspection();
};
$('eyeFrame').onpointermove = e => {
  if (!gesture) return;
  gesture.b = eyePoint(e);
  if (gesture.stroke?.length < 1024) gesture.stroke.push(gesture.b);
  paintInspection();
};
$('eyeFrame').onpointercancel = () => { gesture = null; paintInspection(); };
$('eyeFrame').onpointerup = async e => {
  if (!gesture) return;
  const edit = gesture;
  const box = rectFrom(edit.a, eyePoint(e));
  gesture = null;
  if (edit.id !== active?.id) return;
  if (edit.stroke) return reviseFace({ id: edit.id, stroke: edit.stroke });
  if (box[2] - box[0] < 2 || box[3] - box[1] < 2) { paintInspection(); return; }
  await reviseFace({ id: edit.id, eye: edit.eye, protect: edit.protect, box });
};

$('sourceFrame').onclick = $('restFrame').onclick = e => {
  if (active?.boxes) reviseFace({ id: active.id, mouth: eyePoint(e) });
};
$('undoStroke').onclick = () => reviseFace({ id: active.id, stroke: null });
$('hideEye').onclick = () => {
  const eye = +$('eyeSide').value;
  reviseFace({ id: active.id, eye, hide: !active.protect?.[eye] });
};

async function reviseFace(change) {
  const token = ++epoch;
  $('save').disabled = true;
  try {
    const p = await post('eye', change);
    if (token === epoch) {
      addProject(p, change.id);
      await selectProject(p, token);
    }
  } catch (err) {
    if (token === epoch) {
      refresh(active);
      paintInspection();
      report(err);
    }
  }
}

let audioLevels = null;
let audioRevision = 0;

$('speechFile').onchange = async e => {
  const file = e.target.files[0];
  if (!file) return;
  const revision = ++audioRevision;
  const context = new AudioContext();
  try {
    const decoded = await context.decodeAudioData(await file.arrayBuffer());
    const samples = decoded.getChannelData(0);
    const step = Math.max(1, Math.round(decoded.sampleRate * 0.04));
    const rms = [];
    let peak = 0;
    for (let i = 0; i < samples.length; i += step) {
      const end = Math.min(i + step, samples.length);
      let energy = 0;
      for (let j = i; j < end; j++) energy += samples[j] * samples[j];
      const v = Math.sqrt(energy / (end - i));
      peak = Math.max(peak, v);
      rms.push(v);
    }
    if (revision !== audioRevision) return;
    audioLevels = rms.map(v => Math.max(0, Math.min(1, (v / Math.max(0.001, peak) - 0.035) / 0.72)));
    const previous = line.src;
    line.src = URL.createObjectURL(file);
    URL.revokeObjectURL(previous);
    lastKey = '';
    await line.play();
  } catch (err) {
    report(err);
  } finally {
    await context.close();
    e.target.value = '';
  }
};

$('crop').onclick = async () => {
  const p = active;
  const slot = $('region').value;
  const box = slot === 'mouth' ? p.mouthBox : p.boxes[Number(slot)];
  if (!box) { report(Error('请先在原画点击嘴中心')); return; }
  const [x, y, r, b] = box;
  const c = document.createElement('canvas');
  c.width = r - x + 1;
  c.height = b - y + 1;
  const src = await loadImage('/quick-files/' + p.id + '/source.png');
  c.getContext('2d').drawImage(src, -x, -y);
  const a = document.createElement('a');
  a.download = (p.name || 'avatar') + '-' + slot + '.png';
  a.href = c.toDataURL();
  a.click();
};

$('retouch').onchange = e => {
  const file = e.target.files[0];
  const id = active.id;
  const slot = $('region').value;
  e.target.value = '';
  if (!file) return;
  if (file.size > 350000) { report(Error('局部 PNG 请控制在 350 KB 内')); return; }
  const reader = new FileReader();
  reader.onload = () => {
    if (active?.id === id) reviseFace({ id, slot, png: reader.result.split(',')[1] });
  };
  reader.readAsDataURL(file);
};

$('clearPatch').onclick = () => reviseFace({ id: active.id, slot: $('region').value, png: null });
