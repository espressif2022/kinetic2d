"""Versioned Quick Face calibration. Geometry is always in 480px stage space."""
import math

SCHEMA = 'kinetic2d.quick-face/1'
FIELDS = ('name', 'anchors', 'boxes', 'protect', 'strokes', 'retouch')
# default, minimum, maximum
LID = {
    'blend': (.28, .01, 1), 'shade': (.04, 0, 1),
    'hair_top': (1., -1, 1), 'hair_curve': (0., -1, 1),
    'lash_start': (.14, 0, .49), 'lash_end': (.86, .51, 1),
    'lash_width': (.14, .01, .5), 'center': (.56, 0, 1), 'dip': (.18, 0, .5),
}
MOTION = {'breath': (None, 0, 1), 'head_y_gain': (1., 0, 5), 'roll_gain': (1., 0, 5)}


def number(value, key, low, high):
    if type(value) not in (int, float) or not math.isfinite(value) or not low <= value <= high:
        raise ValueError(f'{key}: expected number in [{low}, {high}]')
    return value


def settings(recipe):
    if not isinstance(recipe, dict) or recipe.get('schema', SCHEMA) != SCHEMA:
        raise ValueError(f'Expected {SCHEMA}')
    if 'name' in recipe and not isinstance(recipe['name'], str):
        raise ValueError('Expected a name string')
    unknown = recipe.keys() - set(FIELDS) - MOTION.keys() - {'schema', 'lid', 'lean'}
    if unknown:
        raise ValueError(f'Unknown recipe fields: {sorted(unknown)}')
    lid, lean = recipe.get('lid', {}), recipe.get('lean', {})
    if not isinstance(lid, dict) or lid.keys() - LID.keys() or not isinstance(lean, dict):
        raise ValueError('Invalid lid or lean fields')
    result = {'schema': SCHEMA, 'lid': {}, 'lean': {}}
    for key, (default, low, high) in LID.items():
        result['lid'][key] = number(lid.get(key, default), key, low, high)
    for key, (default, low, high) in MOTION.items():
        if key in recipe or default is not None:
            result[key] = number(recipe.get(key, default), key, low, high)
    for clip, value in lean.items():
        result['lean'][clip] = number(value, clip, -1, 1)
    return result


def apply_motion(scene, cfg):
    bindings = scene['node_bindings']
    if 'breath' in cfg:
        next(b for b in bindings if b['channel'] == 'breath')['scale'] = cfg['breath']
    lean = cfg['lean']
    unknown = lean.keys() - {a['id'] for a in scene['actions']}
    if unknown:
        raise ValueError(f'Unknown lean actions: {sorted(unknown)}')
    if lean and not scene['portrait_mouth'].get('torso'):
        bindings.append(dict(node='stage', attr='rot', channel='body_lean', scale=1, bias=0))
    for action in scene['actions']:
        for track in action['tracks']:
            gain = cfg.get(track['channel'] + '_gain', 1)
            if gain != 1:
                for key in track['keys']:
                    key[1] *= gain
        if action['id'] in lean:
            action['tracks'] = [track for track in action['tracks'] if track['channel'] != 'body_lean']
            t = action['duration_ms']
            amount = lean[action['id']]
            action['tracks'].append(dict(channel='body_lean', interpolation='smooth', keys=[
                [0, 0], [round(t * .26), amount], [round(t * .72), -amount], [t, 0]]))
