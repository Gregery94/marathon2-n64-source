#!/usr/bin/env python3
"""
Move, add and take away New Game +'s SMGs, magazines, other weapons, ammo and power-ups,
and extra enemies, and lock doors, on a
map of each level, and move or replace the level's own monsters, in the web browser, with
a view of the place. Start it with
smg-editor.bat in the project folder, or: python3 smg_editor.py [port]

It reads and writes src/new_game_plus_spots.h, new_game_plus_enemies.h,
new_game_plus_moves.h, new_game_plus_doors.h (locked) and new_game_plus_sends.h (what comes back in play): the next build has the changes.
"""
from world import *
from PIL import Image
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
from urllib.parse import urlparse,parse_qs
import io,threading

PORT=int(sys.argv[1]) if len(sys.argv)>1 else 8665
SPOTS=os.environ.get('SMG_SPOTS') or ROOT+'n64-port/src/new_game_plus_spots.h'
ENEMIES=os.environ.get('SMG_ENEMIES') or ROOT+'n64-port/src/new_game_plus_enemies.h'
MOVES=os.environ.get('SMG_MOVES') or ROOT+'n64-port/src/new_game_plus_moves.h'
SENDS=os.environ.get('SMG_SENDS') or ROOT+'n64-port/src/new_game_plus_sends.h'
DOORS=os.environ.get('SMG_DOORS') or ROOT+'n64-port/src/new_game_plus_doors.h'
LEVELS=28
WHAT=('GUN','MAGAZINES');FOES=('ENEMY','OWN')   # (OWN: one of the level's own, moved; KEY: one of its items, scenery or player starts, moved)
ITEMS=dict(enumerate(['Fist','Magnum','Magnum magazine','Fusion pistol','Fusion battery','Assault rifle','Rifle magazine','Grenades','Rocket launcher','Rockets','Transparency','Super Shield','Hypervision','Alien weapon','Alien weapon ammo','Flamethrower','Napalm','Extravision','Oxygen','1x Energy','2x Energy','3x Energy','Shotgun','Shotgun shells',"S'pht door key",'Uplink chip']))
GUNS=(1,3,5,8,15,13,22);AMMO=(2,4,6,7,9,16,23);POWER=(17,12,10,11,18,19,20,21)   # what can be placed besides the SMG and its magazines (ITEM: items.h's number); the alien weapon has no ammo
SCENES=[m[1].strip() for m in re.finditer(r'^\t\{[^\n]*BUILD_DESCRIPTOR\(_collection_scenery[^\n]*\},? *// *([^\n]*)',open(ROOT+'alephone-master/Source_Files/GameWorld/scenery_definitions.h',encoding='mac_roman').read(),re.M)]
def thing(o):
    """what can be moved, not replaced or deleted: scenery (1), items (2; not those that are there in net games only) and player starts (3)"""
    return o[0]==3 or (o[0]==1 and o[1] in G.sc) or (o[0]==2 and o[1] in ITEMS and not o[7]&4)
def thing_name(o):return 'Player start' if o[0]==3 else ITEMS[o[1]] if o[0]==2 else (SCENES[o[1]][:1].upper()+SCENES[o[1]][1:] if o[1]<len(SCENES) and SCENES[o[1]] else 'Scenery')
lock=threading.RLock();G=Game('m2');INF=Shapes('inf');cache={}
NAMES={i:n for i,n,_ in G.names()}

# the enemies that can be placed, by their number in monsters.h
KINDS=[(8,'Fighter'),(9,'Fighter, strong'),(10,'Fighter, shoots'),(11,'Fighter, shoots, strong'),(29,'Trooper'),(30,'Trooper, strong'),
    (4,"S'pht"),(5,"S'pht, strong"),(6,"S'pht, invisible"),(7,"S'pht, invisible, strong"),(25,'Enforcer'),(26,'Enforcer, strong'),
    (27,'Hunter'),(28,'Hunter, strong'),(32,'Hunter, giant'),(21,'Cyborg'),(22,'Cyborg, strong'),(23,'Cyborg, flames'),(24,'Cyborg, flames, strong'),(31,'Cyborg, giant'),
    (16,'Drone'),(17,'Drone, strong'),(18,'Drone, big'),(19,'Drone, big, strong'),(33,"F'lickta, sewage"),(34,"F'lickta, water"),(35,"F'lickta, lava"),
    (38,'Juggernaut'),(39,'Juggernaut, strong'),(15,'Exploding BOB'),(3,'Tick, explodes'),
    (136,"S'pht'Kr, enemy"),(137,"S'pht'Kr, strong, enemy"),(36,"S'pht'Kr, ally"),(37,"S'pht'Kr, strong, ally")]
real=lambda t:t-100 if t>=100 else t   # (100 more: a S'pht'Kr that's against the player; N64_AGAINST_US, monsters.h)
OTHERS={**{t:'BOB' for t in(12,13,14)},1:'Tick',2:'Tick',20:'Drone, possessed',40:'Fighter, half size',41:'BOB, half size',42:"F'lickta, half size"}
def monster_name(t):return dict(KINDS).get(t) or OTHERS.get(t) or f'Monster {t}'
def monster_table():
    """each monster's picture and size, from monster_definitions.h"""
    names=open(ROOT+'alephone-master/Source_Files/RenderMain/shape_descriptors.h',encoding='utf-8',errors='replace').read()
    coll={m[1]:int(m[2]) for m in re.finditer(r'(_collection_\w+),?\s*// (\d+)',names)}
    t=open(ROOT+'alephone-master/Source_Files/GameWorld/monster_definitions.h',encoding='utf-8',errors='replace').read();o=[]
    for b in re.split(r'\n\t\{ /\* ',t[t.index('original_monster_definitions['):])[1:]:
        c=re.search(r'BUILD_COLLECTION\((\w+), (\d)\), /\* shape coll',b);size=re.search(r'\n\s*(.*), /\* radius, height',b)[1].replace('_HALF','/2').replace('_FOURTH','/4').replace('WORLD_ONE','1024')
        if not re.fullmatch(r'[\d+*/() ,-]+',size):raise ValueError('monster_definitions.h: '+size)
        r,h=eval(size);o.append(dict(coll=coll[c[1]] if c else 6,clut=int(c[2]) if c else 0,r=r,h=h,shape=int(re.search(r'\n\s*(\d+),.*/\* stationary shape',b)[1]),
            scale=1.25 if '_monster_is_enlarged' in b else .5 if '_monster_is_tiny' in b else 1))
    return o
MON=monster_table()

def level(i):
    if not 0<=i<LEVELS:raise ValueError('no such level')
    with lock:
        if i not in cache:
            if len(cache)>6:cache.clear()
            cache[i]=Level(G,i)
        return cache[i]
def read():
    o={i:[] for i in range(LEVELS)};head=[]
    for l in open(SPOTS,encoding='utf-8'):
        m=re.match(r'\{ (\d+), (\w+)(?:\((\d+)\))?, (\d+), (\d+), (-?\d+), (-?\d+) \},',l)
        if m:o[int(m[1])].append(dict(what=m[2].replace('_LATER',''),late=m[2].endswith('_LATER'),count=int(m[4]),poly=int(m[5]),x=int(m[6]),y=int(m[7]),**({'type':int(m[3])} if m[3] else {})))
        elif not any(o.values()):head.append(l)
    return head,o
def read_enemies():
    o={i:[] for i in range(LEVELS)}
    if os.path.exists(ENEMIES):
        for l in open(ENEMIES,encoding='utf-8'):
            m=re.match(r'\{ (\d+), (\d+), (\d+), (-?\d+), (-?\d+), (\d+) \},',l)
            if m:o[int(m[1])].append(dict(what='ENEMY',type=int(m[2]),count=1,poly=int(m[3]),x=int(m[4]),y=int(m[5]),facing=int(m[6])*360/512))
    return o
def read_moves():
    o={i:[] for i in range(LEVELS)}
    if os.path.exists(MOVES):
        for l in open(MOVES,encoding='utf-8'):
            m=re.match(r'\{ (\d+), (\d+), (\d+), (-?\d+), (-?\d+), (\d+)(?:, (-?\d+))? \},',l)
            if m:o[int(m[1])].append(dict(what='OWN',type=int(m[7] or 0),obj=int(m[2]),count=1,poly=int(m[3]),x=int(m[4]),y=int(m[5]),facing=int(m[6])*360/512))
    for i in range(LEVELS):
        if o[i]:
            L=level(i);o[i]=[dict(s,type=s['type'] if s['type']>0 else L.obj[s['obj']][1],**({'gone':True} if s['type']<0 else {})) for s in o[i] if s['obj']<len(L.obj) and L.obj[s['obj']][0]==0]+[dict(s,what='KEY',type=L.obj[s['obj']][1],late=L.obj[s['obj']][0]==2 and bool(L.obj[s['obj']][7]&1 and s['type']!=-2)) for s in o[i] if s['obj']<len(L.obj) and thing(L.obj[s['obj']])]
    return o
def write_moves(i,moves):
    o=read_moves();o[i]=moves;kinds={(k,p['obj']):level(k).obj[p['obj']][1] for k in range(LEVELS) for p in o[k]}
    with lock:
        s="// The level's own monsters that New Game + moves, replaces or takes away, and the items, scenery and player starts it moves (new_game_plus_n64.cpp): made with\n// smg-editor.bat, which writes this file.\n// { level (from 0), which of the map's objects, polygon, x, y, facing (0 to 511), monster type instead (0: its own, -1: none; an item: -2: there from the start) }\n"
        for k in range(LEVELS):
            if o[k]:
                s+='// '+re.sub(r'[^\x20-\x7e]',"'",NAMES[k])+'\n'
                s+=''.join('{ %d, %d, %d, %d, %d, %d, %d },\n'%(k,p['obj'],p['poly'],p['x'],p['y'],round(p['facing']*512/360)%512,-1 if p.get('gone') else (-2 if level(k).obj[p['obj']][0]==2 and level(k).obj[p['obj']][7]&1 and not p['late'] else 0) if p['what']=='KEY' else 0 if p['type']==kinds[k,p['obj']] else p['type']) for p in o[k])
        with open(MOVES+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(MOVES+'.new',MOVES)
def level_sends(i):
    """the kinds a level has, and what it sends back of each itself (its placement table: 64 items, then the monsters)"""
    d=G.wads[i].get(b'plac',b'');o=[]
    for t in range(1,47):
        q=d[12*(64+t):12*(64+t)+12]
        if len(q)<12:break
        _,start,least,most,extra,chance=u('>H4hH',q);extra=extra if chance>1 and most>0 else 0
        if start>0 or least>0 or extra:o.append(dict(type=t,name={12:'BOB, crew',13:'BOB, science',14:'BOB, security'}.get(t) or monster_name(t),start=start,kept=least,extras=extra))
    return o
def read_sends():
    o={i:[] for i in range(LEVELS)}
    if os.path.exists(SENDS):
        for l in open(SENDS,encoding='utf-8'):
            m=re.match(r'\{ (\d+), (\d+), (\d+), (-?\d+) \},',l)
            if m:o[int(m[1])].append(dict(type=int(m[2]),kept=int(m[3]),extras=int(m[4])))
    return o
def clean_sends(i,sends):
    own={k['type']:k for k in level_sends(i)};o=[]
    for s in sends:
        t,a,b=int(s['type']),int(s['kept']),int(s['extras'])
        if t not in own or any(q['type']==t for q in o) or not 0<=a<=40 or not -1<=b<=100:raise ValueError("that many can't come back")
        if (a,b)!=(own[t]['kept'],own[t]['extras']):o.append(dict(type=t,kept=a,extras=b))
    return o
def write_sends(i,sends):
    with lock:
        o=read_sends();o[i]=sends
        s="// How many of a kind New Game + sends back in while a level's played, where that's not as the\n// level says (new_game_plus_n64.cpp): made with smg-editor.bat, which writes this file.\n// { level (from 0), monster type (monsters.h), kept alive, extras in all (-1: no end) }\n"
        for k in range(LEVELS):
            if o[k]:
                s+='// '+re.sub(r'[^\x20-\x7e]',"'",NAMES[k])+'\n'
                s+=''.join('{ %d, %d, %d, %d },\n'%(k,p['type'],p['kept'],p['extras']) for p in o[k])
        with open(SENDS+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(SENDS+'.new',SENDS)
def level_doors(i):
    """the doors' polygons: 1 opens by hand, 0 only by a switch or the like (platforms.h: bit 26 a door, 13 a player can open it)"""
    L=level(i);w=G.wads[i];o={}
    # (Marathon 2's maps have them as the game keeps them, PLAT, 140 bytes each; plat is the short form)
    f=[(u('>I',w[b'PLAT'],q+2)[0],u('>h',w[b'PLAT'],q+18)[0]) for q in range(0,len(w[b'PLAT']),140)] if w.get(b'PLAT') else [u('>Ih',w[b'plat'],q+10) for q in range(0,len(w.get(b'plat',b'')),32)]
    for fl,k in f:
        if fl>>26&1 and 0<=k<L.n and L.type[k]==5:o[k]=fl>>13&1
    return o
def read_doors():
    o={i:[] for i in range(LEVELS)}
    if os.path.exists(DOORS):
        for l in open(DOORS,encoding='utf-8'):
            m=re.match(r'\{ (\d+), (\d+) \},',l)
            if m:o[int(m[1])].append(int(m[2]))
    return o
def clean_doors(i,doors):
    own=level_doors(i);o=sorted({int(k) for k in doors})
    if any(not own.get(k) for k in o):raise ValueError("that's not a door that can be locked")
    return o
def write_doors(i,doors):
    with lock:
        o=read_doors();o[i]=doors
        s="// Doors that nobody can open by hand in New Game + (new_game_plus_n64.cpp): locked with\n// smg-editor.bat, which writes this file.\n// { level (from 0), the door's polygon }\n"
        for k in range(LEVELS):
            if o[k]:s+='// '+re.sub(r'[^\x20-\x7e]',"'",NAMES[k])+'\n'+''.join('{ %d, %d },\n'%(k,p) for p in o[k])
        with open(DOORS+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(DOORS+'.new',DOORS)
def write_enemies(i,enemies):
    with lock:
        o=read_enemies();o[i]=enemies
        s="// New Game +'s extra enemies (new_game_plus_n64.cpp): placed with\n// smg-editor.bat, which writes this file.\n// { level (from 0), monster type (monsters.h), polygon, x, y, facing (0 to 511) }\n"
        for k in range(LEVELS):
            if o[k]:
                s+='// '+re.sub(r'[^\x20-\x7e]',"'",NAMES[k])+'\n'
                s+=''.join('{ %d, %d, %d, %d, %d, %d },\n'%(k,p['type'],p['poly'],p['x'],p['y'],round(p['facing']*512/360)%512) for p in o[k])
        with open(ENEMIES+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(ENEMIES+'.new',ENEMIES)
def write(i,spots):
    with lock:
        head,o=read();o[i]=spots
        s=''.join(head[:3])
        for k in range(LEVELS):
            if o[k]:
                s+='// '+re.sub(r'[^\x20-\x7e]',"'",NAMES[k])+'\n'
                s+=''.join('{ %d, %s, %d, %d, %d, %d },\n'%(k,p['what']+('_LATER' if p.get('late') else '')+('(%d)'%p['type'] if p['what']=='ITEM' else ''),p['count'],p['poly'],p['x'],p['y']) for p in o[k])
        with open(SPOTS+'.new','w',encoding='utf-8',newline='\n') as f:f.write(s)
        os.replace(SPOTS+'.new',SPOTS)

def rooms(L,x,y):return sorted((k for k in range(L.n) if L.poly_at(x,y,k)>=0),key=lambda k:-L.P[k].fh)   # (rooms can overlap: the highest first, as the map shows them)
def check(L,x,y,k,kind=-1):
    """what's wrong with a place, if anything"""
    p=L.P[k];w=[];enemy=0<=kind and real(kind)<len(MON);kind=real(kind) if enemy else kind;wide=MON[kind]['r'] if enemy else 140
    if p.ch-p.fh<(MON[kind]['h'] if enemy else 819):w.append('too low a ceiling '+('for it' if enemy else 'to walk there'))
    if L.type[k]==5:w.append('a door or a lift')
    if L.type[k]==10:w.append('a teleporter')
    m=L.media_of[k]
    if 0<=m<len(L.med):
        ty,lo,hi=L.med[m][0],L.med[m][5],L.med[m][6]
        if max(lo,hi)>p.fh:w.append('in '+('water','lava','goo','sewage','goo')[ty%5]+(' (hurts)' if ty in(1,2,4) and not enemy else ''))
    for j in range(p.n):
        a,b=L.ep[p.ep[j]],L.ep[p.ep[(j+1)%p.n]];d=b-a;n=float(np.hypot(*d)) or 1
        if p.adj[j]<0 and abs(d[0]*(y-a[1])-d[1]*(x-a[0]))/n<wide:w.append('partly in a wall');break
    return w
def geometry(i):
    L=level(i);w=G.wads[i]
    if not hasattr(L,'media_of'):L.media_of=[u('>h',w[b'POLY'],128*k+116)[0] for k in range(L.n)]
    items=[(G.it.get(o[1],None) is not None and 0,o[4],o[5],o[3],o[7]&1) for o in L.obj if o[0]==2]
    own={MON[o[1]]['coll'] for o in L.obj if o[0]==0}
    return L,dict(name=NAMES[i],kinds=[dict(type=t,name=n,r=MON[real(t)]['r'],set=MON[real(t)]['coll'],new=MON[real(t)]['coll'] not in own) for t,n in KINDS],items=[list(q[1:]) for q in items],keys=[dict(obj=n,cls=o[0],type=o[1],name=thing_name(o),x=o[4],y=o[5],poly=o[3],late=int(o[0]==2 and o[7]&1),facing=o[2]*360/512) for n,o in enumerate(L.obj) if thing(o)],starts=[[o[4],o[5],o[2]*360/512] for o in L.obj if o[0]==3],
        monsters=[dict(x=o[4],y=o[5],bob=int(12<=o[1]<=14),late=o[7]&1,r=MON[o[1]]['r'],obj=n,type=o[1],poly=o[3],facing=o[2]*360/512,name=monster_name(o[1])) for n,o in enumerate(L.obj) if o[0]==0],   # (a Bob; not there at first, it beams in)
        polys=[dict(p=[[int(v) for v in L.ep[e]] for e in L.P[k].ep[:L.P[k].n]],adj=list(L.P[k].adj[:L.P[k].n]),f=int(L.P[k].fh),c=int(L.P[k].ch),t=L.type[k]) for k in range(L.n)])

def sprite(what):
    sh=INF if what in WHAT else G.sh;c,clut,n=(G.sc if what[0]==1 else G.it)[what[1]] if what not in WHAT else (7,0,25 if what=='GUN' else 24)
    lo=sh.high(c,n);fl,_,bi,w=sh.low(c,lo);r=sh.bitmap(c,bi,clut,False)
    im=(r[0].transpose(1,0,2) if r[1] else r[0]).copy();return im,w
SPR={w:sprite(w) for w in WHAT}
def picture(w):
    if w not in SPR:SPR[w]=sprite(w)
    return SPR[w]
esprites={}
def enemy_sprite(kind,theta):
    """an enemy's picture seen from an angle off its own facing (degrees), as the game picks it (map.cpp)"""
    kind=real(kind);m=MON[kind];b=G.sh.coll(m['coll']);n,o=u('>hi',b,14);o=u('>i',b,o+4*m['shape'])[0];views,per=u('>hh',b,o+38)
    if views in(3,4):v=(3,0,1,2)[int((theta-45)%360//90)]
    elif views in(2,5,8):v=(3,2,1,0,7,6,5,4)[int((theta-22.5)%360//45)]
    elif views in(9,11):v=4-int((theta+180-36)%360//72)
    else:v=0
    if (kind,v) not in esprites:
        fl,_,bi,w=G.sh.low(m['coll'],u('>h',b,o+88+2*v*per)[0]);px,col=G.sh.bitmap(m['coll'],bi,m['clut'],False);px=(px.transpose(1,0,2) if col else px).copy()
        if fl&0x8000:px=px[:,::-1]
        if fl&0x4000:px=px[::-1]
        esprites[kind,v]=px,[a*m['scale'] for a in w]
    return esprites[kind,v]
def stand(L,x,y,k):
    """where to look at a place from: the way there's most room, up to 1400 away"""
    z=L.P[k].fh+300;best=None
    for n in range(24):
        a=np.radians(15*n);px,py,_,pk=L.move(x,y,z,k,1400*np.cos(a),1400*np.sin(a),0);d=float(np.hypot(px-x,py-y))
        along=(px-x)*np.cos(a)+(py-y)*np.sin(a);side=abs((py-y)*np.cos(a)-(px-x)*np.sin(a));up=abs(L.P[pk].fh-L.P[k].fh)
        v=along-2*side-up
        if best is None or v>best[0]:best=(v,px,py,pk,max(d,1))
    _,px,py,pk,d=best;back=max(.5,1-120/d);qx,qy=x+(px-x)*back,y+(py-y)*back;qk=L.inside(qx,qy,k)
    if qk<0:qx,qy,qk=px,py,pk
    d=max(120.,float(np.hypot(qx-x,qy-y)));up=min(614,(L.P[qk].ch-L.P[qk].fh)*.75)+L.P[qk].fh-L.P[k].fh-100
    return float(qx),float(qy),qk,float(np.degrees(np.arctan2(y-qy,x-qx))),float(np.degrees(np.arctan(.12*1.09-up/d)))
def lie(L,s):
    """where each of a spot's things lies: as the game does it (place, new_game_plus_n64.cpp)"""
    p=L.P[s['poly']];c=[sum(L.ep[e][j] for e in p.ep[:p.n])/p.n-s['xy'[j]] for j in(0,1)]
    o=sorted(((dx*dx+dy*dy,-(dx*c[0]+dy*c[1]),dy,dx) for dx in range(-2,3) for dy in range(-2,3)))
    o=[(s['x']+150*dx,s['y']+150*dy) for far,_,dy,dx in o if not far or L.poly_at(s['x']+150*dx,s['y']+150*dy,s['poly'])>=0]
    return (o+[(s['x'],s['y'])]*s['count'])[:s['count']]
def frame(i,q,spots):
    L,_=geometry(i);W,H,fov=605,348,85.
    x,y,yaw,pitch=(float(q[k]) for k in('x','y','yaw','pitch'));k=int(q['poly'])
    if not 0<=k<L.n:raise ValueError('no such place')
    if q.get('stand'):x,y,k,yaw,pitch=stand(L,x,y,k)
    z=L.P[k].fh+min(614,(L.P[k].ch-L.P[k].fh)*.75)
    if q.get('dx') or q.get('dy'):
        lim=lambda v:max(-3000.,min(3000.,float(v or 0)));x,y,z,k=L.move(x,y,z,k,lim(q.get('dx')),lim(q.get('dy')),0);z=L.P[k].fh+min(614,(L.P[k].ch-L.P[k].fh)*.75)
    pitch=max(-40,min(40,pitch));im,o=L.render(x,y,z,k,yaw,pitch,fov,W,H,tilt=False);im=im.astype('f4');a=np.radians(yaw);foc=W/2/np.tan(np.radians(fov/2));tp=np.tan(np.radians(pitch))
    todo=[];changed={s['obj'] for s in spots if s['what'] in('OWN','KEY')}   # (the level's own that are as they were: all of them, those that beam in later too)
    spots=spots+[dict(what='OWN',obj=n,type=q[1],poly=q[3],x=q[4],y=q[5],facing=q[2]*360/512) for n,q in enumerate(L.obj) if q[0]==0 and n not in changed and 0<=q[3]<L.n]
    spots+=[dict(what='KEY',obj=n,type=q[1],count=1,poly=q[3],x=q[4],y=q[5]) for n,q in enumerate(L.obj) if thing(q) and n not in changed and 0<=q[3]<L.n]
    for s in spots:
        if s.get('gone') or (s['what']=='KEY' and L.obj[s['obj']][0]==3):continue
        fz=L.P[s['poly']].fh
        if s['what'] in('OWN','KEY'):h=L.obj[s['obj']];fz=(L.P[s['poly']].ch if h[7]&2 else fz)+h[6]   # (some hang from the ceiling)
        for px,py in([(s['x'],s['y'])] if s['what'] in(*FOES,'KEY') else lie(L,s)):
            ax,ay=px-x,py-y;d=ax*np.cos(a)+ay*np.sin(a);lat=-ax*np.sin(a)+ay*np.cos(a)
            if d>80:todo.append((d,lat,fz-z,enemy_sprite(s['type'],np.degrees(np.arctan2(ay,ax))-s['facing']) if s['what'] in FOES else picture(L.obj[s['obj']][:2] if s['what']=='KEY' else (2,s['type']) if s['what']=='ITEM' else s['what'])))
    for d,lat,fz,pic in sorted(todo,key=lambda t:-t[0]):   # the far ones first; hidden by walls nearer than them
        px,w=pic;l,r,t,b=w[:4]
        X0,X1=W/2+foc*(lat+l)/d,W/2+foc*(lat+r)/d;Y0,Y1=H/2-foc*((fz+t)/d-tp),H/2-foc*((fz+b)/d-tp)
        xs=np.arange(max(0,int(X0)),min(W,int(X1)+1));ys=np.arange(max(0,int(Y0)),min(H,int(Y1)+1))
        if not len(xs) or not len(ys):continue
        uu=((xs+.5-X0)/(X1-X0)*px.shape[1]).astype(int);vv=((ys+.5-Y0)/(Y1-Y0)*px.shape[0]).astype(int)
        ok=((uu>=0)&(uu<px.shape[1]))[None,:]&((vv>=0)&(vv<px.shape[0]))[:,None]
        tex=px[np.clip(vv,0,px.shape[0]-1)][:,np.clip(uu,0,px.shape[1]-1)];dep=o['depth'][np.ix_(ys,xs)]
        ok&=(tex[...,3]>0)&((dep>d-60)|(dep<=0));reg=im[np.ix_(ys,xs)];reg[ok]=tex[...,:3][ok];im[np.ix_(ys,xs)]=reg
    b=io.BytesIO();Image.fromarray(np.clip(im*1.35,0,255).astype('u1')).save(b,'JPEG',quality=90)
    return b.getvalue(),dict(x=float(x),y=float(y),poly=int(k),yaw=yaw%360,pitch=pitch)
def clean(i,spots):
    L,_=geometry(i);o=[];hold=sum(s['what']=='ENEMY' for s in spots)
    if sum(s['what'] in WHAT+('ITEM',) for s in spots)>64:raise ValueError('at most 64 spots with weapons, ammo or power-ups in a level')
    # (the game holds 220 monsters and 448 objects, corpses' and shots' too; 32 and 60 are left for those that come in later)
    if hold>64 or hold+sum(q[0]==0 for q in L.obj)>188 or sum(s['count'] for s in spots if s['what'] not in('OWN','KEY'))+sum(q[0] in(0,1,2) for q in L.obj)>(1e9 if not hold else 448-60):raise ValueError('that many enemies are too much for this level')
    for s in spots:
        k=int(s['poly']);x,y=int(round(s['x'])),int(round(s['y']))
        if s['what']=='KEY':
            n=int(s['obj'])
            if not 0<=n<len(L.obj) or not thing(L.obj[n]) or any(t['what']=='KEY' and t['obj']==n for t in o):raise ValueError('no such thing in this level')
            if not 0<=k<L.n or (L.poly_at(x,y,k)<0 and (x,y,k)!=(L.obj[n][4],L.obj[n][5],L.obj[n][3])):raise ValueError('something is outside the level')
            o.append(dict(what='KEY',obj=n,type=L.obj[n][1],late=bool(s.get('late')) and L.obj[n][0]==2 and bool(L.obj[n][7]&1),count=1,poly=k,x=x,y=y,facing=float(s['facing'])%360 if L.obj[n][0]==3 else L.obj[n][2]*360/512));continue
        if s['what']=='OWN':
            n=int(s['obj'])
            if not 0<=n<len(L.obj) or L.obj[n][0]!=0 or any(t['what']=='OWN' and t['obj']==n for t in o):raise ValueError('no such monster in this level')
            if not 0<=k<L.n or (L.poly_at(x,y,k)<0 and (x,y,k)!=(L.obj[n][4],L.obj[n][5],L.obj[n][3])):raise ValueError('a monster is outside the level')
            if s.get('gone'):   # (taken away: where the map has it, that's how the game finds it)
                q=L.obj[n];o.append(dict(what='OWN',gone=True,obj=n,type=q[1],count=1,poly=q[3],x=q[4],y=q[5],facing=q[2]*360/512));continue
            t=int(s.get('type',L.obj[n][1]))
            if t!=L.obj[n][1] and (t not in dict(KINDS) or 12<=L.obj[n][1]<=14):raise ValueError('no such kind of enemy')
            o.append(dict(what='OWN',obj=n,type=t,count=1,poly=k,x=x,y=y,facing=float(s['facing'])%360));continue
        if s['what']=='ENEMY':
            if int(s['type']) not in dict(KINDS) or not 0<=k<L.n or L.poly_at(x,y,k)<0:raise ValueError('an enemy is outside the level')
            o.append(dict(what='ENEMY',type=int(s['type']),count=1,poly=k,x=x,y=y,facing=float(s['facing'])%360));continue
        if s['what']=='ITEM' and int(s['type']) not in GUNS+AMMO+POWER:raise ValueError('no such weapon, ammo or power-up')
        if s['what'] not in WHAT+('ITEM',) or not 0<=k<L.n or L.poly_at(x,y,k)<0 or not 1<=int(s['count'])<=8:raise ValueError('a spot is outside the level')
        o.append(dict(what=s['what'],late=bool(s.get('late')),count=int(s['count']),poly=k,x=x,y=y,**({'type':int(s['type'])} if s['what']=='ITEM' else {})))
    return o

class H(BaseHTTPRequestHandler):
    protocol_version='HTTP/1.1'
    def log_message(s,*a):pass
    def out(s,code,kind,body,**h):
        s.send_response(code);s.send_header('Content-Type',kind);s.send_header('Content-Length',str(len(body)));s.send_header('Cache-Control','no-store')
        for k,v in h.items():s.send_header(k.replace('_','-'),v)
        s.end_headers();s.wfile.write(body)
    def js(s,o,code=200):s.out(code,'application/json',json.dumps(o).encode())
    def do_GET(s):s.go(None)
    def do_POST(s):
        n=int(s.headers.get('Content-Length') or 0);s.go(s.rfile.read(min(n,1<<20)))
    def go(s,post):
        try:   # only this page may talk to it, not other web sites
            if s.headers.get('Host','') not in(f'localhost:{PORT}',f'127.0.0.1:{PORT}') or (post is not None and s.headers.get('X-Editor')!='1'):return s.js({'error':'wrong address'},403)
            v=urlparse(s.path);q={k:a[0] for k,a in parse_qs(v.query).items()}
            if v.path=='/':return s.out(200,'text/html; charset=utf-8',open(HERE+'/smg_editor.html','rb').read())
            if v.path=='/levels':o=read()[1];e=read_enemies();mv=read_moves();return s.js([dict(i=i,name=NAMES[i],n=len(o[i])+len(e[i])+len(mv[i])) for i in range(LEVELS)])
            i=int(q.get('i',-1))
            if v.path=='/level':_,g=geometry(i);return s.js(dict(g,spots=read()[1][i]+read_enemies()[i]+read_moves()[i],comes=level_sends(i),sends=read_sends()[i],doors=level_doors(i),locked=read_doors()[i],things=[dict(type=t,name=ITEMS[t],gun=1 if t in GUNS else 2 if t in POWER else 0) for t in GUNS+AMMO+POWER]))
            if v.path=='/where':   # the room at a place, and what's wrong with it
                L,_=geometry(i);x,y=float(q['x']),float(q['y']);r=rooms(L,x,y);k=int(q.get('near',-1))
                if not r:return s.js(dict(poly=-1,wrong=[]))
                if q.get('go') and k in r:k=r[max(0,min(len(r)-1,r.index(k)+(1 if q['go']=='down' else -1)))]
                elif k not in r:   # (moved: on from the room it was in, if there's a way)
                    k=L.inside(x,y,k) if 0<=k<L.n else -1
                    if k not in r:k=r[0]
                return s.js(dict(poly=k,wrong=check(L,x,y,k,int(q.get('type',-1))),floors=len(r),floor=r.index(k)+1))
            if v.path=='/frame' and post is not None:
                d=json.loads(post);im,c=frame(i,d['cam'],clean(i,d['spots']));return s.out(200,'image/jpeg',im,X_View=json.dumps(c))
            if v.path=='/save' and post is not None:
                d=json.loads(post);d=d if isinstance(d,dict) else dict(spots=d);o=clean(i,d['spots']);b=clean_sends(i,d['sends']) if 'sends' in d else None   # (a page from before the sends has only its spots)
                c=clean_doors(i,d['locked']) if 'locked' in d else None
                if b is not None:write_sends(i,b)
                if c is not None:write_doors(i,c)
                write(i,[p for p in o if p['what'] in WHAT+('ITEM',)]);write_moves(i,[p for p in o if p['what'] in('OWN','KEY')]);write_enemies(i,[p for p in o if p['what']=='ENEMY']);print('saved',NAMES[i],len(o),'spots',flush=True);return s.js(dict(saved=len(o)))
            s.js({'error':'not found'},404)
        except (BrokenPipeError,ConnectionResetError):pass
        except Exception as e:s.js({'error':f'{type(e).__name__}: {e}'},400)

if __name__=='__main__':
    ThreadingHTTPServer.allow_reuse_address=True
    try:srv=ThreadingHTTPServer(('127.0.0.1',PORT),H)
    except OSError:sys.exit(f'Port {PORT} is busy: the SMG editor is probably already open.')
    print(f'SMG editor: http://localhost:{PORT}\nClose this window (or press Ctrl+C) to stop it.',flush=True)
    try:srv.serve_forever()
    except KeyboardInterrupt:pass
