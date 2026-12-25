# MediaPipe Face Landmarker (Optional Local Assets)

`tools/quick_face/` can run completely offline without MediaPipe (using the built-in
NumPy eye-pair detector and 3-point manual click UI). If you want browser-side automatic
468-point facial landmark detection, run:

```bash
python3 tools/quick_face/fetch_mediapipe.py
```

This downloads and SHA-256-verifies the pinned `@mediapipe/tasks-vision@0.10.21` WASM
runtime and `face_landmarker.task` (float16 v1, ~23 MB total) into this directory:

- `vision_bundle.js`
- `vision_wasm_internal.js`
- `vision_wasm_internal.wasm`
- `vision_wasm_nosimd_internal.js`
- `vision_wasm_nosimd_internal.wasm`
- `face_landmarker.task`

## Provenance & Telemetry Policy

- Model source: `https://storage.googleapis.com/mediapipe-models/face_landmarker/face_landmarker/float16/1/face_landmarker.task`
- Runtime package: `@mediapipe/tasks-vision@0.10.21`
- License: Apache License, Version 2.0 (see [LICENSE](LICENSE)).
- **Pinned at `0.10.21`**: Do not upgrade to `1.0.1+` without auditing for external
  telemetry/metrics reporting. All runtime assets are served locally from `/mediapipe/`
  with zero outbound requests at runtime.
