"""Pack upright palm sprites with wrist, index and thumb roots in sheet coordinates."""
from pathlib import Path
import argparse
import json
import struct
import cv2
from registered_art import sprite

def compile_hands(path, *, dependencies=None):
    doc=json.loads(path.read_text())
    src=(path.parent/doc['sheet']).resolve()
    if not src.is_relative_to(path.parent.resolve()):
        raise ValueError('Sheet must reside under the manifest directory')
    if dependencies is not None:
        dependencies.add(path.resolve())
        dependencies.add(src)
    image=cv2.imread(str(src),cv2.IMREAD_UNCHANGED)
    if image is None or image.ndim!=3 or image.shape[2]!=4 or image.dtype.name!='uint8':
        raise ValueError('Expected transparent RGBA8 atlas')
    poses=doc['poses']
    height=poses['open'][1][1]-poses['open'][0][1]
    if height<1:
        raise ValueError('Expected fingers above wrist')
    mirror = doc.get('mirror', False)
    length = doc.get('open_height', 32)
    if type(mirror) is not bool or type(length) not in (float, int) or not 2 <= length <= 64:
        raise ValueError('Expected boolean mirror and open_height in [2, 64]')
    scale = length/height
    data=bytearray(b'HND1')
    for name in ('open','half','fist','point','peace'):
        rect,anchor,index,thumb=poses[name]
        (im,_),pivot,axis=sprite(image,dict(rect=rect,anchor=anchor,end=index,scale=[scale]*2,mirror=mirror))
        if not all(rect[0]<=x<rect[2] and rect[1]<=y<rect[3] for x,y in (anchor,index,thumb)):
            raise ValueError(f'{name}: landmarks outside sprite')
        h,w=im.shape[:2]
        if not (2<=w<=64 and 2<=h<=64 and axis[1]<0):
            raise ValueError(f'{name}: invalid sprite size or index root')
        data.extend(struct.pack('<HH6f',w,h,*pivot,*axis,(thumb[0]-anchor[0])*(-scale if mirror else scale),(thumb[1]-anchor[1])*scale))
        data.extend(im.tobytes())
    return bytes(data)

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument('manifest',type=Path)
    ap.add_argument('output',type=Path)
    args=ap.parse_args()
    args.output.write_bytes(compile_hands(args.manifest))
