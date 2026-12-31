#!/usr/bin/env python3
"""
Renders the saved views (cameras.json) into src/images/<game>/, 605x348.

usage: make_pictures.py            render and save them all
       make_pictures.py --check    only compare them with the pictures there are
"""
from world import *
from PIL import Image

check='--check' in sys.argv;bad=n=0
for g,maps in load_cameras().items():
    G=Game(g)
    for i,c in maps.items():
        im,_=Level(G,int(i),c.get('items',True),c.get('balls',False),c.get('sky'),c.get('lifts')).render(c['x'],c['y'],c['z'],c['poly'],c['yaw'],c['pitch'],c['fov'],ss=4,tilt=c.get('tilt',False))
        im=tone(im,c)
        p=picture_path(g,c['name']);n+=1
        if check:   # (a few levels off 255: rounding, when the compiler or the code changes)
            d=np.abs(np.asarray(Image.open(p).convert('RGB')).astype(int)-im).max()
            if d>4:bad+=1;print(g,c['name'],'differs by up to',d)
        else:Image.fromarray(im).save(p,optimize=True)
print(n,'pictures,',f'{bad} differ' if check else 'saved')
