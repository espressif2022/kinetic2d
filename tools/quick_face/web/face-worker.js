self.exports = {};
importScripts('/mediapipe/vision_bundle.js');

// Search a thumbnail for the foreground character; always run inference on source pixels.
function foregroundCrop(image) {
  const scale = Math.min(1, 384 / Math.max(image.width, image.height));
  const w = Math.max(1, Math.round(image.width * scale));
  const h = Math.max(1, Math.round(image.height * scale));
  const ctx = new OffscreenCanvas(w, h).getContext('2d');
  ctx.drawImage(image, 0, 0, w, h);
  const rgba = ctx.getImageData(0, 0, w, h).data;
  const rows = new Uint32Array(h);
  const cols = new Uint32Array(w);
  let count = 0;
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) {
      if (rgba[4 * (y * w + x) + 3] < 128) continue;
      rows[y]++;
      cols[x]++;
      count++;
    }
  }
  if (count < 128 || count > 0.96 * w * h) return null;

  function bounds(hist) {
    let start = 0;
    let end = hist.length;
    let lo = 0;
    let hi = 0;
    while (lo + hist[start] <= count * 0.003) lo += hist[start++];
    while (hi + hist[end - 1] <= count * 0.003) hi += hist[--end];
    return [start, end];
  }

  const [top, bottom] = bounds(rows);
  const height = bottom - top;
  const [left, right] = bounds(cols);
  if (height < 18 || right - left < 14) return null;

  let cx = (left + right) / 2;
  let cy = (top + bottom) / 2;
  let size = Math.max(height, right - left) * 1.06;
  if (height > 1.35 * (right - left)) {
    const head = new Uint32Array(w);
    for (let y = top; y < top + height * 0.35; y++) {
      for (let x = left; x < right; x++) {
        if (rgba[4 * (y * w + x) + 3] >= 128) head[x]++;
      }
    }
    if (head.reduce((a, b) => a + b, 0) < count * 0.05) return null;
    const [a, b] = bounds(head);
    cx = (a + b) / 2;
    size = Math.max(height * 0.50, (b - a) * 1.1);
    cy = top + height * 0.22;
  }
  const side = Math.round(size / scale);
  return [Math.round(cx / scale - side / 2), Math.round(cy / scale - side / 2), side, side];
}

function facePoints(face, image, [left, top, cropW, cropH]) {
  const scale = Math.min(1, 480 / image.width, 480 / image.height);
  const w = Math.round(image.width * scale);
  const h = Math.round(image.height * scale);
  const pt = i => [
    (left + face[i].x * cropW) * w / image.width + Math.floor((480 - w) / 2),
    (top + face[i].y * cropH) * h / image.height + Math.floor((480 - h) / 2),
  ];
  const mean = arr => [0, 1].map(j => arr.reduce((s, p) => s + p[j], 0) / arr.length);
  const eyes = [[33, 133, 159, 145], [362, 263, 386, 374]]
    .map(ids => mean(ids.map(pt)))
    .sort((a, b) => a[0] - b[0]);
  const mouth = mean([13, 14, 61, 291].map(pt));
  const span = eyes[1][0] - eyes[0][0];
  const points = [...eyes, mouth];
  if (!points.flat().every(v => Number.isFinite(v) && v >= 0 && v <= 479)) return null;
  if (span < 8 || span > 220 || Math.abs(eyes[0][1] - eyes[1][1]) > span * 0.6) return null;
  if (mouth[1] <= Math.max(...eyes.map(p => p[1])) || Math.abs(mouth[0] - mean(eyes)[0]) > span * 0.65) return null;
  return points;
}

self.onmessage = async ({ data: image }) => {
  let detector;
  try {
    const { FilesetResolver, FaceLandmarker } = self.exports;
    detector = await FaceLandmarker.createFromOptions(
      await FilesetResolver.forVisionTasks('/mediapipe'),
      {
        baseOptions: { modelAssetPath: '/mediapipe/face_landmarker.task', delegate: 'CPU' },
        runningMode: 'IMAGE',
        numFaces: 2,
      }
    );
    const faces = detector.detect(image).faceLandmarks;
    if (faces.length > 1) { postMessage({ multiple: true }); return; }
    if (faces.length) {
      const points = facePoints(faces[0], image, [0, 0, image.width, image.height]);
      if (points) { postMessage(points); return; }
    }
    const width = Math.max(1, Math.round(image.width * 0.76));
    const fallback = [Math.round((image.width - width) / 2), 0, width, Math.max(1, Math.round(image.height * 0.55))];
    for (const bounds of [foregroundCrop(image), fallback]) {
      if (!bounds) continue;
      const [x, y, w, h] = bounds;
      const cut = new OffscreenCanvas(w, h);
      const ctx = cut.getContext('2d');
      ctx.fillStyle = '#eeeeee';
      ctx.fillRect(0, 0, w, h);
      ctx.drawImage(image, -x, -y);
      const found = detector.detect(cut).faceLandmarks;
      if (found.length > 1) { postMessage({ multiple: true }); return; }
      if (found.length) {
        const points = facePoints(found[0], image, bounds);
        if (points) { postMessage(points); return; }
      }
    }
    postMessage(null);
  } catch {
    postMessage(null);
  } finally {
    image.close();
    detector?.close();
  }
};
