"""Experimental VRM 0.x/1.0 T-pose -> editable RIG2. CPU-only, skinned triangles."""
import argparse
from functools import lru_cache
import hashlib
import json
import math
from pathlib import Path
import struct
import tempfile

import cv2
import numpy as np

if __package__:
    from .registered_art import compile_sheet
else:
    from registered_art import compile_sheet


def require(ok, message):
    if not ok:
        raise ValueError(message)


def item(seq, index):
    require(type(index) is int and 0 <= index < len(seq), f'Invalid glTF index {index}')
    return seq[index]


class Model:
    def __init__(self, path):
        require(path.stat().st_size <= 128 << 20, 'VRM exceeds prototype limit')
        data = path.read_bytes()
        require(data[:12] == struct.pack('<4sII', b'glTF', 2, len(data)), 'Expected GLB 2')
        n, tag = struct.unpack_from('<I4s', data, 12)
        require(tag == b'JSON' and n < 16 << 20, 'Invalid JSON chunk')
        doc = self.doc = json.loads(data[20:20+n])
        size, tag = struct.unpack_from('<I4s', data, 20+n)
        self.bin = memoryview(data)[28+n:]
        require(tag == b'BIN\0' and size == len(self.bin) and len(doc['buffers']) == 1
                and 'uri' not in doc['buffers'][0], 'Expected one embedded buffer')
        extensions = doc.get('extensions', {})
        legacy = 'VRMC_vrm' not in extensions
        vrm = extensions.get('VRM' if legacy else 'VRMC_vrm', {})
        bones = vrm.get('humanoid', {}).get('humanBones')
        if legacy:
            require(isinstance(bones, list) and vrm.get('specVersion', '0.0').startswith('0.'),
                    'Expected VRM 0.x or 1.0')
            self.bones = {v['bone']: v['node'] for v in bones}
        else:
            require(vrm.get('specVersion') == '1.0', 'Expected VRM 1.0')
            self.bones = {k: v['node'] for k, v in bones.items()}
        self.provenance = dict(sha256=hashlib.sha256(data).hexdigest(), meta=vrm['meta'])
        self.has_skirt = False
        self.parents = {}
        self.world = {}
        for i, node in enumerate(doc['nodes']):
            for child in node.get('children', []):
                require(child not in self.parents, 'Multiple parents')
                self.parents[child] = i
        for i in range(len(doc['nodes'])):
            self.transform(i, set())
        if legacy:
            # VRM 0.x faces -Z. Rotate the bound skeleton and skin together.
            for matrix in self.world.values():
                matrix[[0, 2]] *= -1

    def transform(self, i, seen):
        if i in self.world:
            return self.world[i]
        require(i not in seen and len(seen) < 128, 'Invalid node hierarchy')
        node = item(self.doc['nodes'], i)
        if 'matrix' in node:
            m = np.array(node['matrix'], float).reshape(4, 4).T
        else:
            x, y, z, w = node.get('rotation', [0, 0, 0, 1])
            m = np.eye(4)
            m[:3, :3] = np.array([
                [1-2*(y*y+z*z), 2*(x*y-z*w), 2*(x*z+y*w)],
                [2*(x*y+z*w), 1-2*(x*x+z*z), 2*(y*z-x*w)],
                [2*(x*z-y*w), 2*(y*z+x*w), 1-2*(x*x+y*y)]
            ]) * node.get('scale', [1, 1, 1])
            m[:3, 3] = node.get('translation', [0, 0, 0])
        if i in self.parents:
            m = self.transform(self.parents[i], seen | {i}) @ m
        self.world[i] = m
        return m

    def read(self, index, kind):
        a = item(self.doc['accessors'], index)
        require(a['type'] == kind and 'sparse' not in a, f'Expected dense {kind}')
        v = item(self.doc['bufferViews'], a['bufferView'])
        dtype = np.dtype({5121:'u1', 5123:'<u2', 5125:'<u4', 5126:'<f4'}[a['componentType']])
        width = dict(SCALAR=1, VEC2=2, VEC3=3, VEC4=4, MAT4=16)[kind]
        count = a['count']
        step = v.get('byteStride', dtype.itemsize * width)
        require(a.get("byteOffset", 0) >= 0, "Negative accessor offset")
        offset = v.get('byteOffset', 0)
        size = v['byteLength']
        require(v['buffer'] == 0 and offset >= 0 and 0 < size <= len(self.bin)-offset
                and 0 < count <= 600000 and step >= width*dtype.itemsize, 'Invalid accessor bounds')
        return np.ndarray((count, width), dtype, self.bin[offset:offset+size],
                          offset=a.get('byteOffset', 0), strides=(step, dtype.itemsize))

    @lru_cache(maxsize=4)
    def texture(self, index):
        tex = item(self.doc['textures'], index)
        image = item(self.doc['images'], tex['source'])
        require(image.get('mimeType') in ('image/png', 'image/jpeg') and 'bufferView' in image,
                'Only embedded PNG/JPEG textures supported')
        view = item(self.doc['bufferViews'], image['bufferView'])
        start = view.get('byteOffset', 0)
        end = start + view['byteLength']
        require(view['buffer'] == 0 and 0 <= start < end <= len(self.bin), 'Invalid image bounds')
        pixels = cv2.imdecode(np.frombuffer(self.bin[start:end], np.uint8), cv2.IMREAD_UNCHANGED)
        require(pixels is not None and pixels.ndim == 3 and pixels.dtype == np.uint8 and max(pixels.shape[:2]) <= 4096, 'Invalid or oversized texture')
        return pixels

    def geometry(self, mapping):
        # Non-humanoid joints inherit the nearest mapped ancestor.
        slots = {self.bones[name]: slot for name, slot in mapping.items()}
        groups = {}
        total = 0
        for node in self.doc['nodes']:
            if 'mesh' not in node:
                continue
            require('skin' in node, 'Rigid attachments are not supported yet')
            skin = item(self.doc['skins'], node['skin'])
            joints = skin['joints']
            require(0 < len(joints) <= 1024, 'Invalid joint count')
            matrices = np.stack([self.world[j] for j in joints])
            if 'inverseBindMatrices' in skin:
                inv = self.read(skin['inverseBindMatrices'], 'MAT4')
                require(len(inv) == len(joints), 'Bind count mismatch')
                matrices = matrices @ inv.reshape(-1, 4, 4).transpose(0, 2, 1)
            names = []
            skirt_joints = []
            for j in joints:
                skirt = False
                while j not in slots and j in self.parents:
                    label = self.doc['nodes'][j].get('name', '').casefold()
                    skirt |= 'skirt' in label or 'スカート' in label
                    j = self.parents[j]
                skirt_joints.append(skirt)
                # VRoid skirt chains can descend from a thigh. Avoid tearing the
                # dress into two limb strips. The compiler splits it at the waist.
                names.append('body' if skirt else slots.get(j, 'body'))
            for prim in item(self.doc['meshes'], node['mesh'])['primitives']:
                require(prim.get('mode', 4) == 4, 'Expected triangle mesh')
                attr = prim['attributes']
                require('JOINTS_1' not in attr, 'Only four weights per vertex supported')
                pos = self.read(attr['POSITION'], 'VEC3')
                ids = self.read(attr['JOINTS_0'], 'VEC4')
                w = self.read(attr['WEIGHTS_0'], 'VEC4').astype(float)
                tri = (self.read(prim['indices'], 'SCALAR') if 'indices' in prim
                       else np.arange(len(pos))).reshape(-1, 3)
                total += len(tri)
                require(total <= 200000 and len(pos) == len(ids) == len(w)
                        and ids.dtype.kind == 'u' and ids.max() < len(joints)
                        and tri.dtype.kind in 'ui' and tri.max() < len(pos)
                        and np.all(w >= 0) and np.all(w.sum(1) > 0), 'Invalid mesh or weights')
                w /= w.sum(1, keepdims=True)
                xyz = np.zeros_like(pos, dtype=float)
                for k in range(4):
                    mat = matrices[ids[:, k], :3]
                    xyz += (np.einsum('nij,nj->ni', mat[:, :, :3], pos) + mat[:, :, 3]) * w[:, k:k+1]
                require(np.isfinite(xyz).all(), 'Nonfinite vertices')
                mat = item(self.doc['materials'], prim['material']) if 'material' in prim else {}
                pbr = mat.get('pbrMetallicRoughness', {})
                mode = mat.get('alphaMode', 'OPAQUE')
                require('COLOR_0' not in attr and mode in ('OPAQUE', 'MASK', 'BLEND'),
                        'Unsupported material mode or vertex colors')
                cutoff = mat.get('alphaCutoff', .5) if mode == 'MASK' else .35
                # Approximate translucent strands as cutouts at supersampled resolution.
                alpha = pbr.get('baseColorFactor', [1]*4)[3]
                if mode != 'OPAQUE' and alpha < cutoff:
                    continue
                rgb = np.asarray(pbr.get('baseColorFactor', [1]*4)[:3])
                color = (np.clip(rgb[::-1], 0, 1)**(1/2.2)*255).round().astype('u1')
                texture = uv = None
                if 'baseColorTexture' in pbr:
                    ref = pbr['baseColorTexture']
                    require(ref.get('texCoord', 0) == 0 and not ref.get('extensions'),
                            'Expected untransformed TEXCOORD_0')
                    uv = self.read(attr['TEXCOORD_0'], 'VEC2')
                    require(uv.dtype.kind == 'f' and len(uv) == len(pos) and np.isfinite(uv).all(),
                            'Expected float texture coordinates')
                    texture = self.texture(ref['index'])
                    if mode == 'OPAQUE':
                        texture = texture[:, :, :3]
                    elif texture.shape[2] == 4:
                        texture = texture.copy()
                        texture[:, :, 3] = (texture[:, :, 3]*alpha >= cutoff*255)*255
                if any(skirt_joints) and (np.asarray(skirt_joints)[ids] & (w > 0))[tri].any():
                    self.has_skirt = True
                labels = np.asarray(names)[ids]
                keys = sorted(set(names))
                scores = np.stack([(w*(labels == key)).sum(1)[tri].sum(1) for key in keys])
                dominant = scores.argmax(0)
                # Twist/aim helper bones often parent sleeves to the chest.
                # Recover their arm assignment in bind space, retaining a seam overlap.
                masks = {key: dominant == i for i, key in enumerate(keys)}
                if 'body' in masks:
                    points = xyz[tri]
                    for side, sign in [('left', 1), ('right', -1)]:
                        shoulder = self.world[self.bones[side+'UpperArm']][:3, 3]
                        elbow = self.world[self.bones[side+'LowerArm']][:3, 3]
                        length = np.linalg.norm(elbow-shoulder)
                        delta = points - shoulder
                        arm = (np.abs(delta[:, :, 1:]).mean(1).max(1) < .55*length)
                        edge = delta[:, :, 0]*sign
                        sleeve = masks['body'] & arm & (edge.max(1) > -.08*length)
                        if sleeve.any():
                            key = side[0]+'_upper'
                            masks[key] = masks.get(key, False) | sleeve
                            masks['body'] &= ~(sleeve & (edge.min(1) > .06*length))
                for key, mask in masks.items():
                    indices = tri[mask]
                    if len(indices):
                        coords = None if uv is None else uv[indices]
                        groups.setdefault(key, []).append((xyz[indices], color, texture, coords))
        return groups


def render(groups, origin, yaw, scale, roll=0):
    """Orthographic projection with a per-pixel depth test and 2x supersampling."""
    c, s = math.cos(yaw), math.sin(yaw)
    a, b = math.cos(roll), math.sin(roll)
    basis = np.array([[c, 0, s], [0, -1, 0], [-s, 0, c]]) @ np.array(
        [[a, -b, 0], [b, a, 0], [0, 0, 1]])
    faces = np.vstack([f for f, *_ in groups])
    pixels = (faces-origin) @ basis.T * (2*scale)
    lo = np.floor(pixels[:, :, :2].min((0, 1))) - 2
    size = np.ceil(pixels[:, :, :2].max((0, 1))) - lo + 3
    require(np.all(size <= 960), 'Projected sprite exceeds 480 px')
    width, height = size.astype(int)
    pixels[:, :, :2] -= lo
    image = np.zeros((height, width, 4), np.uint8)
    depth = np.full((height, width), -np.inf)
    surfaces = ((color, tex, None if uv is None else uv[k])
                for f, color, tex, uv in groups for k in range(len(f)))
    for tri, (color, texture, uv) in zip(pixels, surfaces):
        p, q, r = tri
        u, v = q-p, r-p
        det = u[0]*v[1] - u[1]*v[0]
        if abs(det) < 1e-7:
            continue
        x, y = tri[:, :2].min(0).astype(int)
        right, bottom = tri[:, :2].max(0).astype(int)+1
        yy, xx = np.ogrid[y:bottom, x:right]
        i = ((xx-p[0])*v[1] - (yy-p[1])*v[0])/det
        j = ((yy-p[1])*u[0] - (xx-p[0])*u[1])/det
        z = p[2] + i*u[2] + j*v[2]
        buf = depth[y:bottom, x:right]
        mask = (i >= -1e-6) & (j >= -1e-6) & (i+j <= 1.000001) & (z > buf)
        if not mask.any():
            continue
        dst = image[y:bottom, x:right]
        if texture is None:
            dst[mask] = (*color, 255)
        else:
            coords = uv[0] + i[mask, None]*(uv[1]-uv[0]) + j[mask, None]*(uv[2]-uv[0])
            tx, ty = ((coords % 1) * texture.shape[1::-1]).astype(int).T
            if texture.shape[2] == 4:
                visible = texture[ty, tx, 3] != 0
                mask[mask] = visible
                ty, tx = ty[visible], tx[visible]
            dst[mask, :3] = texture[ty, tx, :3] * (color/255)
            dst[mask, 3] = 255
        buf[mask] = z[mask]
    return image, -lo


def bake(model, folder):
    joints = {k: model.world[i][:3, 3] for k, i in model.bones.items()}
    slots = {'head': 'head', 'hips': 'body'}
    ends = {}
    for side in ('left', 'right'):
        for names, parts in [(('UpperArm','LowerArm','Hand'), ('upper','forearm','hand')),
                             (('UpperLeg','LowerLeg','Foot'), ('thigh','shin','shoe'))]:
            for name, part in zip(names, parts):
                slots[side+name] = side[0]+'_'+part
            for start, end in zip(names, names[1:]):
                ends[side+start] = side+end
    require(slots.keys() <= joints.keys(), f'Missing bones: {slots.keys()-joints.keys()}')
    for side in ('left', 'right'):
        arm = joints[side+'Hand'] - joints[side+'UpperArm']
        require(abs(arm[0]) > .95*np.linalg.norm(arm), 'Expected horizontal T-pose arms')
    require(joints['leftUpperArm'][0] > joints['rightUpperArm'][0], 'Expected +Z front, left at +X')
    groups = model.geometry(slots)
    require(set(slots.values()) <= groups.keys(), f'Missing geometry: {set(slots.values())-groups.keys()}')
    top = max(f[:, :, 1].max() for group in groups.values() for f, *_ in group)
    floor = min(f[:, :, 1].min() for group in groups.values() for f, *_ in group)
    require(top > floor, 'Empty height')
    scale = 366/(top-floor)
    waist = joints.get('spine', joints['hips'])

    def at(y):
        return 48 + (top-y)*scale

    def length(name):
        return float(np.mean([np.linalg.norm(joints[s+name]-joints[ends[s+name]])
                              for s in ('left','right')])*scale)

    def span(name):
        return abs(joints['left'+name][0]-joints['right'+name][0])*scale/2

    shoulder = span('UpperArm')
    sy = at(joints['leftUpperArm'][1])
    ey = sy + length('UpperArm')
    thigh, shin = length('UpperLeg'), length('LowerLeg')
    leg_start = (waist[1]-joints['leftUpperLeg'][1])*scale
    profile = dict(axis=240, waist=at(waist[1]), neck_pivot=at(joints['head'][1]),
                   shoulder_y=sy, shoulder=shoulder, elbow_x=shoulder, elbow_y=ey,
                   wrist_x=shoulder, wrist_y=ey+length('LowerArm'), front_limit=shoulder,
                   profile_limit=shoulder*.4, leg_spacing=span('UpperLeg'), leg_start=leg_start,
                   thigh_length=thigh, shin_length=shin, ankle_height=thigh+shin,
                   head_seat=0, collar_depth=10, minimum_projection=.32)
    parts, views, defaults = {}, {}, {}
    for k in range(16):
        key = str(k)
        view = views[key] = {'slots': {}}
        tiles = []
        offset = 0
        for name, slot in slots.items():
            shared = slot not in ('head', 'body', 'l_shoe', 'r_shoe')
            if shared and k:
                continue
            origin = waist if slot == 'body' else joints[name]
            arm = slot.split('_')[-1] in ('upper','forearm','hand')
            roll = (-1 if name.startswith('left') else 1)*math.pi/2 if arm else 0
            yaw = k*math.pi/8
            if slot.endswith('_hand'):
                # Present the palm instead of the thin edge of a T-pose hand.
                yaw = math.pi/2 if name.startswith('left') else -math.pi/2
            tile, pivot = render(groups[slot], origin, yaw, scale, roll)
            if slot.endswith('_upper'):
                # Trim excess sleeve triangles across the shoulder seam to a round cap.
                y, x = np.ogrid[:len(tile), :tile.shape[1]]
                radius = .64*length('UpperArm')
                dy = np.minimum(y-pivot[1]-radius*.42, 0)
                tile[(x-pivot[0])**2 + dy**2 > radius**2] = 0
            if slot.endswith(('_hand', '_forearm', '_shin')):
                # Extend the cut back over the adjacent bone for the rotating joint.
                n = max(2, int(.09*length('LowerArm')))
                row = int(max(0, pivot[1])) + (1 if slot.endswith('_hand') else n)
                if row < len(tile):
                    tile = np.pad(tile, ((n, 0), (0, 0), (0, 0)))
                    tile[:row+n] = tile[row+n]
                    pivot[1] += n
            if slot.endswith('_thigh'):
                # Leave enough matching pixels on both sides of the knee for
                # the compiler's +/-4 px continuous-strip crossfade.
                knee = int(round(pivot[1] + 2*scale*(origin[1]-joints[ends[name]][1])))
                start = min(knee-6, len(tile)-1)
                if start >= 0 and tile[start, :, 3].any():
                    tile = np.pad(tile, ((0, max(0, knee+10-len(tile))), (0, 0), (0, 0)))
                    tile[start:knee+10] = tile[start].copy()
            h, w = tile.shape[:2]
            if slot == 'head' and h-pivot[1] > 44:
                # Long hair below the jaw follows the skull but draws behind the torso.
                split = int(pivot[1]+12)
                lock = tile[split-6:].copy()
                # A small chin overlap must not become part of the moving hair.
                lock[:12, max(0, int(pivot[0])-18):int(pivot[0])+18] = 0
                if lock[:, :, 3].any():
                    ref = f'hair_{key}'
                    view['slots']['hair'] = ref
                    view['covers_arms'] = 4 < k < 12
                    parts[ref] = dict(sheet=f'view_{key}.png', rect=[offset, 0, offset+w, len(lock)],
                                      anchor=[offset+pivot[0], pivot[1]-split+6], scale=[.5, .5])
                    tiles.append(lock)
                    offset += w
                    tile = tile[:split]
                    h = split
            pivot[0] += offset
            ref = f'{slot}_{key}'
            spec = parts[ref] = dict(sheet=f'view_{key}.png', rect=[offset, 0, offset+w, h],
                                     anchor=pivot.tolist(), scale=[.5, .5])
            if name in ends:
                # Keep the projected joint offset. The strip compiler straightens
                # each segment about this axis, including inward-sloping knees.
                dx, dy, _ = joints[ends[name]] - origin
                a, b = math.cos(roll), math.sin(roll)
                vector = np.array([a*dx-b*dy, -b*dx-a*dy])
                spec['end'] = (pivot + 2*scale*vector).tolist()
            elif arm:
                spec['end'] = (pivot + [0, max(2, h-pivot[1])]).tolist()
            (defaults if shared else view['slots'])[slot] = ref
            tiles.append(tile)
            offset += w
        sheet = np.zeros((max(t.shape[0] for t in tiles), offset, 4), np.uint8)
        x = 0
        for tile in tiles:
            h, w = tile.shape[:2]
            sheet[:h, x:x+w] = tile
            x += w
        require(cv2.imwrite(str(folder/f'view_{key}.png'), sheet), 'PNG write failed')
    manifest = dict(schema='rig2.registered_art/1', profile=profile, directions=list(views),
                    views=views, defaults=defaults, parts=parts, waist_split=model.has_skirt, fold_elbows=True)
    path = folder/'manifest.json'
    path.write_text(json.dumps(manifest, indent=2, allow_nan=False))
    (folder/'avatar.rig2').write_bytes(compile_sheet(path))
    (folder/'vrm-source.json').write_text(json.dumps(model.provenance, ensure_ascii=False, indent=2))


def convert(source, output):
    if output.exists():
        raise FileExistsError(output)
    model = Model(source)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        bake(model, Path(tmp))
        Path(tmp).rename(output)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    try:
        convert(args.source, args.output)
    except (ValueError, KeyError, TypeError, OSError, struct.error, IndexError, cv2.error) as exc:
        parser.error(str(exc))
