"""
Reads Marathon 1 / 2 / Infinity maps and textures straight from the game data
and draws a view of them (render.cpp does the drawing). Used by viewer.py
(fly around, take pictures) and make_pictures.py (render the saved views again).
Needs numpy, Pillow and g++: run it in WSL. Not part of the ROM build.
"""
import sys,struct,ctypes as C,numpy as np,re,os,json,subprocess,difflib
import xml.etree.ElementTree as ET
sys.dont_write_bytecode=True
HERE=os.path.dirname(os.path.abspath(__file__))
ROOT=os.path.abspath(HERE+'/../../..')+'/'
IMAGES=ROOT+'n64-port/src/images/'
CAMERAS=HERE+'/cameras.json'
sys.path.insert(0,ROOT+'n64-port/tools')
import map_resources as mr
import bake_maps
def build():
    so=os.path.expanduser('~/.cache/marathon-map-pictures/render.so');cpp=HERE+'/render.cpp'
    if not os.path.exists(so) or os.path.getmtime(so)<os.path.getmtime(cpp):
        os.makedirs(os.path.dirname(so),exist_ok=True)
        subprocess.run(['g++','-O3','-march=native','-ffast-math','-fno-finite-math-only','-fopenmp','-shared','-fPIC','-o',so,cpp],check=True)
    return C.CDLL(so)
lib=build()
F,I=C.c_float,C.c_int32
class Tex(C.Structure):_fields_=[('rows',I),('cols',I),('px',C.c_void_p)]
class Poly(C.Structure):_fields_=[('n',I),('ep',I*8),('adj',I*8),('side',I*8),('fh',F),('ch',F),('ft',I),('ct',I),('fm',I),('cm',I)]+[(k,F) for k in 'fl cl fox foy cox coy mh'.split()]+[('mt',I),('ml',F),('mox',F),('moy',F)]
class Side(C.Structure):_fields_=[('type',I),('tex',I*3),('mode',I*3),('x0',F*3),('y0',F*3),('light',F*3)]
class Spr(C.Structure):_fields_=[(k,F) for k in 'x y z l r t b light minl'.split()]+[('tex',I),('poly',I),('mirror',I)]
OUT=np.dtype([('depth','f4'),('poly','i4'),('kind','i4'),('tex','i4')])
DIR={'m1':'data-marathon-master/','m2':'data-marathon-2-master/','inf':'data-marathon-infinity-master/'}
u=struct.unpack_from
def fork(p,k=0):
    d=open(p,'rb').read();m=mr.macbinary(d);return m[k] if m else d
class Shapes:
    def __init__(s,g):
        s.m1=g=='m1';s.c={}
        if s.m1:s.res=mr.read_fork(fork(ROOT+DIR[g]+'Shapes.shps',1))[0]
        else:s.d=fork(ROOT+DIR[g]+'Shapes.shpA')
    def coll(s,i):
        if i in s.c:return s.c[i]
        if s.m1:
            r=s.res.get((b'.256',128+i));b=r[2] if r else None
        else:
            _,_,o,l,o16,l16=u('>hHiiii',s.d,32*i)
            if o16>0:o,l=o16,l16
            b=s.d[o:o+l] if o>0 else None
        s.c[i]=b;return b
    def low(s,c,k):
        b=s.coll(c)
        if b is None:return None
        n,o=u('>hi',b,20)
        if k>=n:return None
        o=u('>i',b,o+4*k)[0];fl,mi,bi=u('>Hih',b,o);w=u('>6h',b,o+16);return fl,mi/65536,bi,w
    def high(s,c,k):
        b=s.coll(c)
        if b is None:return None
        n,o=u('>hi',b,14)
        if k>=n:return None
        o=u('>i',b,o+4*k)[0];return u('>h',b,o+88)[0]
    def bitmap(s,c,bi,clut,opaque):
        b=s.coll(c);ncol,ncl,co=u('>hhi',b,6);clut=min(clut,ncl-1)
        pal=np.zeros((256,4),'u1')
        for k in range(ncol):
            fl,v,r,g,bb=u('>BBHHH',b,co+8*(clut*ncol+k));pal[v]=(r>>8,g>>8,bb>>8,255 if fl&0x80 else 128)
        if not opaque:pal[0]=0
        n,o=u('>hi',b,26)
        if bi<0 or bi>=n:return None
        o=u('>i',b,o+4*bi)[0];w,h,bpr,fl,_=u('>hhhHh',b,o)
        col=bool(fl&0x8000);rows,ln=(w,h) if col else (h,w);p=o+26+(rows+1)*4
        a=np.zeros((rows,ln),'u1')
        if bpr!=-1:
            for r in range(rows):a[r]=np.frombuffer(b,'u1',ln,p+r*bpr)
        else:
            for r in range(rows):
                if s.m1:
                    x=0
                    while 1:
                        op=u('>h',b,p)[0];p+=2
                        if op>0:a[r,x:x+op]=np.frombuffer(b,'u1',op,p);p+=op;x+=op
                        elif op<0:x-=op
                        else:break
                else:
                    f,l=u('>hh',b,p);p+=4;a[r,f:l]=np.frombuffer(b,'u1',l-f,p);p+=l-f
        return pal[a],col
def scenery_items(g):
    sc,it={},{}
    if g=='m1':
        t=open(ROOT+DIR[g]+'Scripts/Marathon.mml',encoding='utf-8',errors='replace').read()
        for tag,d in (('scenery',sc),('items',it)):
            for blk in re.findall(r'<%s>.*?</%s>'%(tag,tag),t,re.S):
                for o in ET.fromstring(blk):
                    q=[x for x in o.iter('shape')]
                    if q and q[0].get('coll'):d[int(o.get('index'))]=(int(q[0].get('coll')),int(q[0].get('clut',0)),int(q[0].get('seq',q[0].get('frame',0))))
    else:
        t=open(ROOT+'alephone-master/Source_Files/GameWorld/scenery_definitions.h',encoding='mac_roman').read()
        t=t[t.index('scenery_definitions[]='):]
        for i,m in enumerate(re.finditer(r'^\t\{[^,]*, BUILD_DESCRIPTOR\(_collection_scenery(\d), (\d+)\)',t,re.M)):sc[i]=(21+int(m[1]),0,int(m[2]))
        t=open(ROOT+'alephone-master/Source_Files/GameWorld/item_definitions.h',encoding='mac_roman').read()
        t=t[t.index('item_definitions[]='):];i=0
        for l in t.splitlines():
            if re.match(r'\s*\{_',l):
                m=re.search(r'BUILD_DESCRIPTOR\((?:_collection_items|BUILD_COLLECTION\(_collection_player, (\d)\)), (\d+)\)',l)
                if m:it[i]=(6 if m[1] else 7,int(m[1] or 0),int(m[2]))
                i+=1
    return sc,it
MEDIA=[(17,19),(18,12),(21,5),(19,13),(20,13)]
class Game:
    def __init__(s,g):
        s.g=g;s.sh=Shapes(g);s.sc,s.it=scenery_items(g)
        s.wads=mr.wads(fork(ROOT+DIR[g]+('Map.scen' if g=='m1' else 'Map.sceA')))
        if g=='m2':s.wads+=bake_maps.added(mr.wads(fork(ROOT+DIR['inf']+'Map.sceA')))   # (as in the ROM)
    def names(s):
        o=[]
        for i,w in enumerate(s.wads):
            m=w[b'Minf'];o.append((i,m[18:84].split(b'\0')[0].decode('mac_roman'),u('>i',m,84)[0]))
        return o
class Level:
    def __init__(s,G,idx,items=True,balls=False,sky=None,lifts=None):
        s.G=G;w=G.wads[idx];g=G.g;m1=g=='m1';s.itex={};s.tex=[];s.keep=[];s.tid={}
        if w.get(b'EPNT'):s.ep=np.array([u('>hh',w[b'EPNT'],16*i+6) for i in range(len(w[b'EPNT'])//16)],'f4')
        else:s.ep=np.array([u('>hh',w[b'PNTS'],4*i) for i in range(len(w[b'PNTS'])//4)],'f4')
        L=[];d=w[b'LITE']
        if m1:
            for i in range(len(d)//32):
                _,ty,mo,_,mn,mx=u('>HhhhII',d,32*i)[:6];L.append(mx/65536 if mo in(0,1) or ty!=0 else mn/65536)
                L[-1]=min(1,mx/65536 if mx else L[-1])
        else:
            for i in range(len(d)//100):
                fl=u('>H',d,100*i+2)[0];k=0 if fl&1 else 3
                a=[u('>hhhii',d,100*i+6+14*(k+j))[3]/65536 for j in(0,1)];L.append(min(1,max(a)))
        s.L=L;light=lambda i:L[i] if 0<=i<len(L) else 1.
        s.med=[u('>hHhhhhhhhhihh',w.get(b'medi',b''),32*i) for i in range(len(w.get(b'medi',b''))//32)]
        d=w[b'POLY'];n=len(d)//128;s.P=(Poly*n)();s.n=n;s.type=[];lidx=[]
        for i in range(n):
            q=d[128*i:128*i+128];p=s.P[i];p.n=u('>h',q,6)[0];s.type.append(u('>h',q,0)[0])
            p.ep[:]=u('>8h',q,8);ln=u('>8h',q,24);lidx.append(ln)
            f,c,fh,ch,fl,cl=u('>HHhhhh',q,40);fm,cm=u('>hh',q,64);p.adj[:]=u('>8h',q,68)
            p.side[:]=u('>8h',q,92);o=u('>4h',q,108);mi,ml=u('>hh',q,116)
            if m1:o=(0,)*4;mi=-1
            p.fh,p.ch,p.fm,p.cm=fh,ch,fm,cm;p.ft,p.ct=s.t(f),s.t(c);p.fl,p.cl=light(fl),light(cl)
            p.fox,p.foy,p.cox,p.coy=o;p.mt=-1;p.mh=-1e9
            if 0<=mi<len(s.med):
                m=s.med[mi];p.mh=m[5]+(m[6]-m[5])*light(m[2]);mc=MEDIA[m[0]];p.mt=s.t(mc[0]<<8|mc[1]);p.ml=light(ml);p.mox,p.moy=m[7],m[8]
        s.lidx=lidx
        # lifts: {polygon: how far up, 0 to 1}, for floors that move (else as the level starts)
        s.lifts={};d=w.get(b'plat',b'')  # (PLAT: heights already set in the polygons)
        for i in range(len(d)//32):
            ty,_,_,mx,mn,fl,pi,_=u('>hhhhhIhh',d,32*i)
            if not 0<=pi<n:continue
            p=s.P[pi];aj=[s.P[a] for a in p.adj[:p.n] if a>=0];pf,pc=p.fh,p.ch
            lf=min([pf]+[a.fh for a in aj]);hf=max([pf]+[a.fh for a in aj]);lc=min([pc]+[a.ch for a in aj]);hc=max([pc]+[a.ch for a in aj])
            B=lambda k:fl>>k&1
            ff,fc=s.fb
            ext=B(1);e2=B(ff-1)
            if e2:hf=max(hf,pc);lc=min(lc,pf)
            nat=B(s.fnat)
            if B(ff) and B(fc):
                a=lf if mn==-1 else mn;b=hc if mx==-1 else mx;mid=(a+b)//2
                p.fh,p.ch=(mid,mid) if ext else (a,b)
            elif B(ff):
                if nat:
                    if pf<min([a.fh for a in aj]or[pf]) or e2 or pf<=lf:lf=pf
                    else:hf=pf
                a,b=lf if mn==-1 else mn,hf if mx==-1 else mx;s.lifts[pi]=(a,b);p.fh=b if ext else a
                if str(pi) in(lifts or {}):p.fh=round(a+(b-a)*lifts[str(pi)])
            elif B(fc):
                if nat:
                    if e2 or pc>=hc:hc=pc
                    else:lc=pc
                p.ch=(lc if mn==-1 else mn) if ext else (hc if mx==-1 else mx)
        d=w.get(b'PLAT',b'')
        for i in range(len(d)//140):   # (already worked out in these maps: lowest and highest floor, then the polygon)
            a,b=u('>hh',d,140*i+10);pi=u('>h',d,140*i+18)[0]
            if 0<=pi<n and a<b:
                s.lifts[pi]=(a,b)
                if str(pi) in(lifts or {}):s.P[pi].fh=round(a+(b-a)*lifts[str(pi)])
        d=w[b'SIDS'];k=len(d)//64;s.S=(Side*k)()
        for i in range(k):
            q=d[64*i:64*i+64];e=s.S[i];ty,_=u('>hH',q);e.type=ty
            for j in range(3):
                x,y,t=u('>hhH',q,4+6*j);e.x0[j],e.y0[j]=x,y;e.tex[j]=-1 if (m1 and j==2) else s.t(t)
            e.mode[:]=u('>3h',q,42);pi=u('>h',q,48)[0];li=u('>3h',q,52);am=u('>i',q,58)[0]/65536
            if m1:
                p=s.P[pi] if 0<=pi<n else s.P[0];e.light[:]=(p.fl if ty==2 else p.cl,p.fl,p.cl)
            else:e.light[:]=[max(0,min(1,light(x)+am)) for x in li]
        d=w.get(b'OBJS',b'');s.obj=[u('>6h',d,16*i)+((0,0) if m1 else u('>hH',d,16*i+12)) for i in range(len(d)//16)]
        sp=[]
        for ty,ix,fa,pi,x,y,z,fl in s.obj:
            df={1:G.sc,2:G.it}.get(ty,{}).get(ix)
            if not df or not 0<=pi<n:continue
            c,cl,sq=df
            if ty==2 and (not items or (c==6 and G.g!='m1' and not balls)):continue   # (collection 6: the net game balls, skulls)
            lo=G.sh.high(c,sq)
            if lo is None:continue
            lw=G.sh.low(c,lo)
            if not lw:continue
            f,mi,bi,wo=lw;t=s.t(('s',c,cl,bi))
            if t<0:continue
            if ty==2:s.itex[t]=max(s.itex.get(t,0),wo[1]-wo[0],wo[2]-wo[3])
            p=s.P[pi];sp.append((x,y,(p.ch if fl&2 else p.fh)+z,wo[0],wo[1],wo[2],wo[3],p.fl,mi,t,pi,(1 if f&0x8000 else 0)|(2 if f&0x4000 else 0)))
        s.sp=(Spr*max(1,len(sp)))(*sp);s.ns=len(sp)
        if sky:   # [degrees, rows]: Marathon 2's older pictures have their skies turned a quarter circle, the game doesn't
            for j,a in enumerate(s.keep):
                if a.shape[1]>=512:a[:]=np.roll(a,-round(sky[0]/360*2*a.shape[1]),1)[np.clip(np.arange(len(a))+sky[1],0,len(a)-1)]
        s.T=(Tex*max(1,len(s.tex)))(*s.tex)
    fb=(6,7);fnat=17
    def t(s,d):
        if d==0xffff:return -1
        if d in s.tid:return s.tid[d]
        sh=s.G.sh;r=None
        if isinstance(d,tuple):
            _,c,cl,bi=d;r=sh.bitmap(c,bi,cl,False)
            if r:r=(r[0].transpose(1,0,2) if r[1] else r[0]).copy()
        else:
            cc=d>>8;c=cc&31;lw=sh.low(c,d&255)
            if lw:
                r=sh.bitmap(c,lw[2],cc>>5,False);r=r[0].copy() if r else None
        if r is None:s.tid[d]=-1;return -1
        s.keep.append(r);s.tex.append((r.shape[0],r.shape[1],r.ctypes.data));s.tid[d]=len(s.tex)-1;return s.tid[d]
    def poly_at(s,x,y,near=None):
        for i in ([near] if near is not None else range(s.n)):
            p=s.P[i];sg=0;ok=True
            for k in range(p.n):
                a=s.ep[p.ep[k]];b=s.ep[p.ep[(k+1)%p.n]];c=(b[0]-a[0])*(y-a[1])-(b[1]-a[1])*(x-a[0])
                if c and sg and (c>0)!=(sg>0):ok=False;break
                if c:sg=c
            if ok:return i
        return -1
    def room_at(s,x,y,z,k=-1):   # the polygon (x, y, z) is in, -1 outside the map; k: where it was, tried first (rooms can overlap)
        o=([k]+[a for a in s.P[k].adj[:s.P[k].n] if a>=0]) if k>=0 else []
        return next((i for i in o+list(range(s.n)) if s.P[i].fh<z<s.P[i].ch and s.poly_at(x,y,i)>=0),-1)
    def biggest_item(s,o,fov=85):   # the largest item in the picture, as a share of its width
        k=o[(o['kind']==6)];b=0
        for t in set(k['tex'].tolist())&set(s.itex):b=max(b,s.itex[t]/(2*np.tan(np.radians(fov/2)))/k['depth'][k['tex']==t].min())
        return float(b)
    def render(s,x,y,z,pi,yaw,pitch=0,fov=85,W=605,H=348,ss=1,tilt=False):
        w,h=W*ss,H*ss;rgb=np.zeros((h,w,3),'f4');out=np.zeros((h,w),OUT)
        m1=s.G.g=='m1'
        lib.render(s.ep.ctypes.data_as(C.c_void_p),s.P,s.n,s.S,s.T,s.sp,s.ns,F(x),F(y),F(z),pi,F(np.radians(yaw)),F(np.radians(pitch)),F(np.radians(fov)),int(tilt),w,h,F(8 if m1 else 2),0,rgb.ctypes.data_as(C.c_void_p),out.ctypes.data_as(C.c_void_p))
        if ss>1:rgb=rgb.reshape(H,ss,W,ss,3).mean((1,3))
        return np.clip(rgb,0,255).astype('u1'),out
    def inside(s,x,y,k,lift=0):   # the polygon at (x,y), looking from k outwards through its openings
        todo=[(k,0)];seen={k}
        while todo:
            i,n=todo.pop(0)
            if s.poly_at(x,y,i)>=0:return i
            if n<4:
                for a in s.P[i].adj[:s.P[i].n]:
                    if a>=0 and a not in seen and min(s.P[a].ch,s.P[i].ch)-max(s.P[a].fh,s.P[i].fh)>150:seen.add(a);todo.append((a,n+1))
        return -1
    def move(s,x,y,z,k,dx,dy,dz):   # fly, stopped by walls; steps and ledges are flown over
        n=int(max(1,np.hypot(dx,dy)//80+1))
        for _ in range(n):
            for ax,ay in((dx/n,dy/n),(dx/n,0),(0,dy/n)):
                q=s.inside(x+ax,y+ay,k)
                if q>=0:x+=ax;y+=ay;k=q;break
        p=s.P[k];z=max(p.fh+60,min(p.ch-60,z+dz)) if p.ch-p.fh>120 else (p.fh+p.ch)/2
        return x,y,z,k

def tone(im,c):
    """The colours of view c. "bright" and "colour" multiply the game's own brightness
    and saturation. Marathon 2's pictures don't share one brightness (Thunderdome 1.35,
    Shangri-La about 2.4), so it's a choice for each picture. Views without them are the
    first 34 pictures: a fixed curve that also lifts the shadows."""
    if 'bright' not in c:v=255*.95*(im/255.)**.7;s=1.6
    else:v=im*float(c['bright']);s=c['colour']
    l=v.mean(2,keepdims=True);return np.clip(l+(v-l)*s,0,255).astype('u1')

def is_multiplayer(flags):return bool(flags&~3)

def picture_path(g,name):
    """the map's picture: the one there is that bake_menu.py would match, or a new name"""
    d=IMAGES+g+'/';norm=lambda t:''.join(c for c in t.lower() if c.isalnum())
    have={norm(f[:-4]):f for f in os.listdir(d) if f.endswith('.png')}
    best=difflib.get_close_matches(norm(name),list(have),n=1,cutoff=.7)
    if best:return d+have[best[0]]
    t=name.replace('\u2019',"'").replace('\u2018',"'")
    return d+''.join(c for c in t if c not in '<>:"/\\|?*').strip().rstrip('.')+'.png'

def load_cameras():
    return json.load(open(CAMERAS,encoding='utf-8')) if os.path.exists(CAMERAS) else {}
