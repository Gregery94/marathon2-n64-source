#!/usr/bin/env python3
"""
Change Survival's waves for Marathon 2 and Infinity in the web browser. Start it
with wave-editor.bat in the project folder, or: python3 wave_editor.py [port]

It reads and writes src/survival_waves_m2.h and survival_waves_inf.h: the next
build has the changes.
"""
import sys
PORT=int(sys.argv[1]) if len(sys.argv)>1 else 8666
sys.argv=sys.argv[:1]   # (the SMG editor, imported for its monster table, reads its own port there)
from smg_editor import monster_table
from world import *
from PIL import Image
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from urllib.parse import urlparse,parse_qs
import io,threading

DIR=os.environ.get('WAVES') or ROOT+'n64-port/src/'
GAMES={'m2':'Marathon 2','inf':'Marathon Infinity'}
ROUNDS=30;MOST=16   # (MOST: MAX_ALIVE, survival_n64.cpp)
lock=threading.Lock();SH={g:Shapes(g) for g in GAMES};MON=monster_table();pics={}
NUM={}   # the aliens' numbers: monsters.h's list, in order
_t=open(ROOT+'alephone-master/Source_Files/GameWorld/monsters.h',encoding='utf-8',errors='replace').read()
_t=_t[_t.rindex('{',0,_t.index('_monster_marine,'))+1:];_t=re.sub(r'//[^\n]*|/\*.*?\*/','',_t[:_t.index('}')],flags=re.S)
for _i,_n in enumerate(re.findall(r'\w+',_t)):NUM[_n]=_i
# those Survival can use, and which game has their pictures
KINDS=[('_monster_tiny_fighter','Fighter, half size'),('_monster_fighter_minor','Fighter'),('_monster_fighter_major','Fighter, strong'),('_monster_fighter_minor_projectile','Fighter, shoots'),
    ('_monster_fighter_major_projectile','Fighter, shoots, strong'),('_monster_trooper_minor','Trooper'),('_monster_trooper_major','Trooper, strong'),
    ('_monster_compiler_minor',"S'pht"),('_monster_compiler_major',"S'pht, strong"),('_monster_compiler_minor_invisible',"S'pht, invisible"),('_monster_compiler_major_invisible',"S'pht, invisible, strong"),
    ('_monster_defender_minor',"S'pht'Kr"),('_monster_defender_major',"S'pht'Kr, strong"),('_monster_enforcer_minor','Enforcer'),('_monster_enforcer_major','Enforcer, strong'),
    ('_monster_hunter_minor','Hunter'),('_monster_hunter_major','Hunter, strong'),('_monster_mother_of_all_hunters','Hunter, giant'),
    ('_monster_cyborg_minor','Cyborg'),('_monster_cyborg_major','Cyborg, strong'),('_monster_cyborg_flame_minor','Cyborg, flames'),('_monster_cyborg_flame_major','Cyborg, flames, strong'),('_monster_mother_of_all_cyborgs','Cyborg, giant'),
    ('_monster_hummer_minor','Drone'),('_monster_hummer_major','Drone, strong'),('_monster_hummer_big_minor','Drone, big'),('_monster_hummer_big_major','Drone, big, strong'),
    ('_monster_tiny_yeti',"F'lickta, half size"),('_monster_sewage_yeti',"F'lickta, sewage"),('_monster_water_yeti',"F'lickta, water"),('_monster_lava_yeti',"F'lickta, lava"),
    ('_monster_juggernaut_minor','Juggernaut'),('_monster_juggernaut_major','Juggernaut, strong'),('_civilian_assimilated','Exploding BOB'),('_civilian_fusion_assimilated','Exploding vacuum BOB')]
HEALTH=[('_i_energy_powerup','1x health'),('_i_double_energy_powerup','2x health'),('_i_triple_energy_powerup','3x health')]

def picture(g,kind):
    """an alien from the front, standing still; None if the game has no picture of it"""
    if (g,kind) not in pics:
        m=MON[NUM[kind]]
        try:
            b=SH[g].coll(m['coll']);n,o=u('>hi',b,14)
            if m['shape']>=n:raise ValueError
            o=u('>i',b,o+4*m['shape'])[0]   # (its first view is the front one: get_object_shape_and_transfer_mode, map.cpp)
            fl,_,bi,w=SH[g].low(m['coll'],u('>h',b,o+88)[0]);px,col=SH[g].bitmap(m['coll'],bi,m['clut'],False);px=(px.transpose(1,0,2) if col else px).copy()
            if fl&0x8000:px=px[:,::-1]
            im=Image.fromarray(np.ascontiguousarray(px).astype('u1'));k=min(72/im.width,72/im.height)*(1/3 if 'tiny' in kind else 1);im=im.resize((max(1,round(im.width*k)),max(1,round(im.height*k))),Image.LANCZOS)
            f=io.BytesIO();im.save(f,'PNG');pics[g,kind]=f.getvalue()
        except Exception:pics[g,kind]=None
    return pics[g,kind]
def path(g):return DIR+'survival_waves_'+g+'.h'
def read(g):
    o=dict(first=15,every=60,rounds=[]);r={}
    for l in open(path(g),encoding='utf-8'):
        if m:=re.match(r'TIMES\((\d+), (\d+)\)',l):o['first'],o['every']=int(m[1]),int(m[2])
        elif m:=re.match(r'WAVE\((\d+), (\w+), (\d+), (\d+)\)',l):r.setdefault(int(m[1]),dict(health='',aliens=[]))['aliens'].append(dict(kind=m[2],keep=int(m[3]),top=int(m[4])))
        elif m:=re.match(r'HEALTH\((\d+), (\w+)\)',l):r.setdefault(int(m[1]),dict(health='',aliens=[]))['health']=m[2]
    o['rounds']=[r.get(k,dict(health='',aliens=[])) for k in range(1,max(r)+1)] if r else [];return o
def write(g,d):
    first,every,rs=int(d['first']),int(d['every']),d['rounds']
    if not 5<=every<=600 or not 1<=first<every:raise ValueError('the first round has to come before a whole round has passed, and a round lasts 5 to 600 seconds')
    if not 1<=len(rs)<=ROUNDS:raise ValueError(f'1 to {ROUNDS} rounds')
    s=f'''// Survival's waves in {GAMES[g]} (survival_n64.cpp), placed with
// wave-editor.bat, which writes this file.
// TIMES(seconds before round 1, seconds from round to round)
// WAVE(round, alien (monsters.h), how many are kept up, how many it's topped up to every 15 seconds)
// HEALTH(round, the powerup that appears as it starts)
TIMES({first}, {every})
'''
    for n,r in enumerate(rs,1):
        if not r['aliens']:raise ValueError(f'round {n} has no aliens')
        s+='\n'
        if r['health']:
            if r['health'] not in dict(HEALTH):raise ValueError('no such health')
            s+=f"HEALTH({n}, {r['health']})\n"
        seen=set()
        for a in r['aliens']:
            k,lo,hi=a['kind'],int(a['keep']),int(a['top'])
            if k not in dict(KINDS) or picture(g,k) is None:raise ValueError(f'round {n}: no such alien in this game')
            if k in seen:raise ValueError(f'round {n} has {dict(KINDS)[k]} twice')
            if not 1<=lo<=hi<=MOST:raise ValueError(f'round {n}, {dict(KINDS)[k]}: 1 to {MOST}, and Refill to not under At least')
            seen.add(k);s+=f'WAVE({n}, {k}, {lo}, {hi})\n'
    with lock:
        with open(path(g)+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(path(g)+'.new',path(g))

class H(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(s,*a):pass
    def out(s,code,kind,body):
        s.send_response(code);s.send_header('Content-Type',kind);s.send_header('Content-Length',str(len(body)));s.send_header('Cache-Control','no-store');s.end_headers();s.wfile.write(body)
    def js(s,o,code=200):s.out(code,'application/json',json.dumps(o).encode())
    def do_GET(s):s.go(None)
    def do_POST(s):
        n=int(s.headers.get('Content-Length') or 0);s.go(s.rfile.read(min(n,1<<20)))
    def go(s,post):
        try:   # only this page may talk to it, not other web sites
            if s.headers.get('Host','') not in(f'localhost:{PORT}',f'127.0.0.1:{PORT}') or (post is not None and s.headers.get('X-Editor')!='1'):return s.js({'error':'wrong address'},403)
            v=urlparse(s.path);q={k:a[0] for k,a in parse_qs(v.query).items()};g=q.get('g','')
            if v.path=='/':return s.out(200,'text/html; charset=utf-8',open(HERE+'/wave_editor.html','rb').read())
            if g not in GAMES:return s.js({'error':'not found'},404)
            if v.path=='/waves':return s.js(dict(read(g),most=MOST,kinds=[dict(kind=k,name=n) for k,n in KINDS if picture(g,k)],health=[dict(item=k,name=n) for k,n in HEALTH]))
            if v.path=='/alien' and q.get('k') in dict(KINDS) and picture(g,q['k']):return s.out(200,'image/png',picture(g,q['k']))
            if v.path=='/save' and post is not None:write(g,json.loads(post));print('saved',GAMES[g],flush=True);return s.js({'saved':1})
            s.js({'error':'not found'},404)
        except (BrokenPipeError,ConnectionResetError):pass
        except Exception as e:s.js({'error':str(e) if isinstance(e,ValueError) else f'{type(e).__name__}: {e}'},400)

if __name__=='__main__':
    ThreadingHTTPServer.allow_reuse_address=True
    try:srv=ThreadingHTTPServer(('127.0.0.1',PORT),H)
    except OSError:sys.exit(f'Port {PORT} is busy: the wave editor is probably already open.')
    print(f'Wave editor: http://localhost:{PORT}\nClose this window (or press Ctrl+C) to stop it.',flush=True)
    try:srv.serve_forever()
    except KeyboardInterrupt:pass
