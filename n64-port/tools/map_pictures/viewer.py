#!/usr/bin/env python3
"""
Fly around a map in the web browser and take its picture. Start it with
map-viewer.bat in the project folder, or: python3 viewer.py [port]

"Use as map picture" writes src/images/<game>/<map>.png and remembers the view
in cameras.json; "Save a copy" writes to map-screenshots/ (not in git).
"""
from world import *
from PIL import Image
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from urllib.parse import urlparse,parse_qs
import io,threading,time

PORT=int(sys.argv[1]) if len(sys.argv)>1 else 8664
SHOTS=ROOT+'map-screenshots/'
NAMES={'m2':'Marathon 2','inf':'Marathon Infinity','m1':'Marathon 1'}
# how a new view starts: the zoom, tilt and colours measured from the Thunderdome picture
NEW=dict(fov=57,tilt=True,bright=1.35,colour=1.15)
# cameras worked out from pictures (Thunderdome: 20 corners, to about 2 pixels)
MATCHED={('m2',28):dict(x=-12268,y=2555,z=5829,poly=11,yaw=-1.2,pitch=-15.45,**NEW)}
games,levels,lock={},{},threading.Lock()

def game(g):
    if g not in NAMES:raise ValueError('no such game')
    with lock:
        if g not in games:games[g]=Game(g)
        return games[g]
def saved(g,i,what):return load_cameras().get(g,{}).get(str(i),{}).get(what)   # (what the saved view has besides the camera)
def level(g,i,items,balls):
    G=game(g);sky,lifts=saved(g,i,'sky'),saved(g,i,'lifts');k=(g,i,items,balls,str(sky),str(lifts))
    with lock:
        if k not in levels:
            if len(levels)>12:levels.clear()
            levels[k]=Level(G,i,items,balls,sky,lifts)
        return levels[k]

def starts(g,i):
    L=level(g,i,True,False);o=[]
    c=load_cameras().get(g,{}).get(str(i))
    if c:o.append(dict(c,label='saved view'))
    if (g,i) in MATCHED:o.append(dict(MATCHED[g,i],label='same view as your picture'))
    for ty,ix,fa,pi,x,y,z,fl in L.obj:
        if ty==3 and 0<=pi<L.n:o.append(dict(x=x,y=y,z=L.P[pi].fh+614,poly=pi,yaw=fa*360/512,pitch=0,label='player start',**NEW))
    if not o:
        k=next(k for k in range(L.n) if L.P[k].ch-L.P[k].fh>700);v=L.ep[list(L.P[k].ep[:L.P[k].n])].mean(0)
        o.append(dict(x=float(v[0]),y=float(v[1]),z=L.P[k].fh+614,poly=k,yaw=0,pitch=0,label='first room',**NEW))
    return o

def view(q):
    f=lambda k,d=0.:float(q.get(k,d))
    g,i=q['g'],int(q['i']);items,balls,tilt,first=(q.get(k,d)=='1' for k,d in(('items','1'),('balls','0'),('tilt','0'),('first','0')))
    L=level(g,i,items,balls);k=int(q['poly'])
    clip=q.get('clip')=='1'   # (fly through walls: -1 is outside the map)
    if not -1<=k<L.n:raise ValueError('no such place')
    x,y,z=f('x'),f('y'),f('z');lim=lambda v:max(-4000.,min(4000.,v))
    dx,dy,dz=lim(f('dx')),lim(f('dy')),lim(f('dz'))
    if clip:
        x,y,z=(max(-60000.,min(60000.,v)) for v in(x+dx,y+dy,z+dz));k=L.room_at(x,y,z,k)
    elif k>=0:x,y,z,k=L.move(x,y,z,k,dx,dy,dz)
    c=dict(name=dict((n,m) for n,m,_ in game(g).names())[i],x=float(x),y=float(y),z=float(z),poly=k,yaw=f('yaw')%360,pitch=max(-60,min(60,f('pitch'))),fov=max(30,min(120,f('fov',85))),tilt=tilt)
    if not first:c.update(bright=max(.2,min(4,f('bright',1))),colour=max(0,min(3,f('colour',1))))
    for w in('sky','lifts'):
        if saved(g,i,w):c[w]=saved(g,i,w)
    if not items:c['items']=False
    if balls:c['balls']=True
    return L,c,(lambda im:tone(im,c))

def draw(L,c,ss):return L.render(c['x'],c['y'],c['z'],c['poly'],c['yaw'],c['pitch'],c['fov'],ss=ss,tilt=c['tilt'])

class H(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(s,*a):pass
    def out(s,code,kind,body,**h):
        s.send_response(code);s.send_header('Content-Type',kind);s.send_header('Content-Length',str(len(body)));s.send_header('Cache-Control','no-store')
        for k,v in h.items():s.send_header(k.replace('_','-'),v)
        s.end_headers();s.wfile.write(body)
    def js(s,o,code=200):s.out(code,'application/json',json.dumps(o).encode())
    def ok(s):   # only this page may talk to it, not other web sites
        return s.headers.get('Host','') in(f'localhost:{PORT}',f'127.0.0.1:{PORT}')
    def do_GET(s):s.go(False)
    def do_POST(s):s.go(True)
    def go(s,post):
        try:
            if not s.ok():return s.js({'error':'wrong address'},403)
            n=int(s.headers.get('Content-Length') or 0)
            if n:s.rfile.read(n)
            u=urlparse(s.path);q={k:v[0] for k,v in parse_qs(u.query).items()}
            if u.path=='/':return s.out(200,'text/html; charset=utf-8',open(HERE+'/viewer.html','rb').read())
            if u.path=='/maps':
                return s.js([dict(g=g,game=t,maps=[dict(i=i,name=n,multi=is_multiplayer(f)) for i,n,f in game(g).names()]) for g,t in NAMES.items()])
            if u.path=='/starts':return s.js(starts(q['g'],int(q['i'])))
            if u.path=='/picture':   # the map's picture as it is now, to compare with
                p=picture_path(q['g'],dict((n,m) for n,m,_ in game(q['g']).names())[int(q['i'])])
                return s.out(200,'image/png',open(p,'rb').read()) if os.path.exists(p) else s.js({'error':'no picture yet'},404)
            if u.path=='/frame':
                L,c,t=view(q);im,o=draw(L,c,1);b=io.BytesIO();Image.fromarray(t(im)).save(b,'JPEG',quality=90)
                c=dict(c,item=round(L.biggest_item(o,c['fov'])*100));return s.out(200,'image/jpeg',b.getvalue(),X_View=json.dumps(c))
            if u.path=='/save' and post and s.headers.get('X-Viewer')=='1':
                L,c,t=view(q);im=Image.fromarray(t(draw(L,c,4)[0]));g=q['g'];p=picture_path(g,c['name'])
                if q.get('to')=='map':
                    with lock:
                        im.save(p,optimize=True)
                        a=load_cameras();a.setdefault(g,{})[q['i']]=c
                        with open(CAMERAS+'.new','w',encoding='utf-8',newline='\n') as f:json.dump(a,f,indent=1,ensure_ascii=False)
                        os.replace(CAMERAS+'.new',CAMERAS)
                else:
                    os.makedirs(SHOTS,exist_ok=True);p=SHOTS+g+' '+os.path.basename(p)[:-4]+time.strftime(' %Y-%m-%d %H.%M.%S')+'.png';im.save(p,optimize=True)
                print('saved',p[len(ROOT):],flush=True);return s.js({'saved':p[len(ROOT):]})
            s.js({'error':'not found'},404)
        except (BrokenPipeError,ConnectionResetError):pass
        except Exception as e:s.js({'error':f'{type(e).__name__}: {e}'},400)

if __name__=='__main__':
    ThreadingHTTPServer.allow_reuse_address=True
    try:srv=ThreadingHTTPServer(('127.0.0.1',PORT),H)
    except OSError:sys.exit(f'Port {PORT} is busy: the map viewer is probably already open.')
    print(f'Map viewer: http://localhost:{PORT}\nClose this window (or press Ctrl+C) to stop it.',flush=True)
    try:srv.serve_forever()
    except KeyboardInterrupt:pass
