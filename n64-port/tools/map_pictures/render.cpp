// portal ray caster for Marathon maps: one ray per sample, polygon to polygon
#include <cmath>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <vector>
struct Tex{int32_t rows,cols;const uint8_t*px;};           // RGBA; A: 0 clear, 128 solid, 255 glowing
struct Poly{int32_t n,ep[8],adj[8],side[8];float fh,ch;int32_t ft,ct,fm,cm;float fl,cl,fox,foy,cox,coy,mh;int32_t mt;float ml,mox,moy;};
struct Side{int32_t type,tex[3],mode[3];float x0[3],y0[3],light[3];};
struct Spr{float x,y,z,l,r,t,b,light,minl;int32_t tex,poly,mirror;};
struct Out{float depth;int32_t poly,kind,tex;};            // kind: 0 none 1 wall 2 floor 3 ceiling 4 liquid 5 sky 6 sprite
static float shade(float I,float d){float s=std::clamp(.5f-d/8192.f,0.f,1.f);return std::min(1.f,I>s?I+s/2:s+I/2);}
static bool samp(const Tex&t,float r,float c,bool wrapc,float*o,bool wrapr=true){ // r,c in texels, bilinear
  r-=.5f;c-=.5f;int r0=(int)floorf(r),c0=(int)floorf(c);float fr=r-r0,fc=c-c0;float a[5]={0};
  for(int k=0;k<4;k++){int rr=r0+(k>>1),cc=c0+(k&1);float w=((k>>1)?fr:1-fr)*((k&1)?fc:1-fc);
    if(wrapr){rr%=t.rows;if(rr<0)rr+=t.rows;}else rr=std::clamp(rr,0,t.rows-1);
    if(wrapc){cc%=t.cols;if(cc<0)cc+=t.cols;}else cc=std::clamp(cc,0,t.cols-1);
    const uint8_t*p=t.px+4*(rr*t.cols+cc);if(!p[3])continue;for(int j=0;j<3;j++)a[j]+=w*p[j];a[3]+=w;if(p[3]==255)a[4]+=w;}
  if(a[3]<.5f)return false;for(int j=0;j<3;j++)o[j]=a[j]/a[3];o[3]=a[4]/a[3];return true;}
static void lit(float*c,float I,float d,float*o){float k=shade(I,d);k=k*(1-c[3])+(.5f+.5f*k)*c[3];for(int j=0;j<3;j++)o[j]=c[j]*k;}
extern "C" int render(const float*ep,const Poly*P,int np,const Side*S,const Tex*T,const Spr*sp,int ns,
  float ex,float ey,float ez,int start,float yaw,float pitch,float fov,int tilt,int W,int H,float skyrep,int skyflip,float*rgb,Out*out){
  float cs=cosf(yaw),sn=sinf(yaw),foc=(W/2.f)/tanf(fov/2),tp=tanf(pitch),cp=cosf(pitch),sp_=sinf(pitch);std::vector<uint8_t>seen(np);
  auto sky=[&](int t,float sx,float dz,float*o){const Tex&x=T[t];float ang=yaw+atanf(sx);float ppr=x.cols*skyrep/(2*(float)M_PI);
    float u=ang*ppr,v=x.rows/2.f+atanf(dz/sqrtf(1+sx*sx))*ppr;float c[4];
    if(!samp(x,skyflip?x.rows-v:v,u,true,c,skyrep>2)){o[0]=o[1]=o[2]=0;return;}for(int j=0;j<3;j++)o[j]=c[j];};
  // start -1: the camera is outside the map (or in a wall). Each ray first finds the nearest place where it comes into a
  // polygon: walls, floors and ceilings can be looked through from behind
  struct Way{int p,e;float ax,ay,nx,ny,d;};std::vector<Way>ways;std::vector<int>flats;
  if(start<0)for(int p=0;p<np;p++){const Poly&g=P[p];if(g.ch<=g.fh)continue;float A=0;
    for(int i=0;i<g.n;i++){const float*a=ep+2*g.ep[i],*b=ep+2*g.ep[(i+1)%g.n];A+=a[0]*b[1]-b[0]*a[1];}
    for(int i=0;i<g.n;i++){const float*a=ep+2*g.ep[i],*b=ep+2*g.ep[(i+1)%g.n];float nx=b[1]-a[1],ny=a[0]-b[0];if(A<0)nx=-nx,ny=-ny;
      float d=(a[0]-ex)*nx+(a[1]-ey)*ny;if(d<0)ways.push_back({p,i,a[0],a[1],nx,ny,d});}   // (on its outer side)
    if(ez>g.ch||ez<g.fh)flats.push_back(p);}
  auto enter=[&](float dx,float dy,float dz,float&tin){int r=-1;float best=1e18f;
    for(const Way&w:ways){float dn=dx*w.nx+dy*w.ny;if(dn>=-1e-6f)continue;float t=w.d/dn;if(t>=best)continue;const Poly&g=P[w.p];
      float z=ez+dz*t;if(z<=g.fh||z>=g.ch)continue;float x=ex+dx*t-w.ax,y=ey+dy*t-w.ay,l=w.nx*w.nx+w.ny*w.ny;
      const float*b=ep+2*g.ep[(w.e+1)%g.n];float k=(x*(b[0]-w.ax)+y*(b[1]-w.ay))/l;if(k<0||k>1)continue;best=t;r=w.p;}
    for(int p:flats){const Poly&g=P[p];float h=ez>g.ch?g.ch:g.fh;if((h-ez)*dz<=0)continue;float t=(h-ez)/dz;if(t>=best)continue;
      float x=ex+dx*t,y=ey+dy*t;int sg=0;bool in=true;
      for(int i=0;i<g.n&&in;i++){const float*a=ep+2*g.ep[i],*b=ep+2*g.ep[(i+1)%g.n];float c=(b[0]-a[0])*(y-a[1])-(b[1]-a[1])*(x-a[0]);
        int s=c>0?1:c<0?-1:0;if(s&&sg&&s!=sg)in=false;if(s)sg=s;}
      if(in)best=t,r=p;}
    tin=best;return r;};
  #pragma omp parallel for schedule(dynamic,4)
  for(int y=0;y<H;y++)for(int x=0;x<W;x++){
    float sx=(x+.5f-W/2.f)/foc,dz=(H/2.f-y-.5f)/foc;
    // Marathon looks up and down by sliding the picture; tilt turns the camera instead
    if(tilt){float f=std::max(.02f,cp-dz*sp_);dz=(sp_+dz*cp)/f;sx/=f;}else dz+=tp;
    float dx=cs-sn*sx,dy=sn+cs*sx;float*o=rgb+3*(y*W+x);Out&q=out[y*W+x];
    o[0]=o[1]=o[2]=0;q={1e9f,-1,0,-1};int p=start;float tin=0;if(p<0&&(p=enter(dx,dy,dz,tin))<0)continue;
    for(int step=0;step<600;step++){const Poly&g=P[p];seen[p]=1;float A=0;
      for(int i=0;i<g.n;i++){const float*a=ep+2*g.ep[i],*b=ep+2*g.ep[(i+1)%g.n];A+=a[0]*b[1]-b[0]*a[1];}
      float best=1e18f,boff=1e18f;int e=-1;
      for(int i=0;i<g.n;i++){const float*a=ep+2*g.ep[i],*b=ep+2*g.ep[(i+1)%g.n];float nx=b[1]-a[1],ny=a[0]-b[0];if(A<0)nx=-nx,ny=-ny;
        float dn=dx*nx+dy*ny;if(dn<=1e-6f)continue;float t=((a[0]-ex)*nx+(a[1]-ey)*ny)/dn;
        // edges in one straight line tie: take the one the ray really crosses
        float l2=(b[0]-a[0])*(b[0]-a[0])+(b[1]-a[1])*(b[1]-a[1]);if(l2==0)continue;float k=((ex+dx*t-a[0])*(b[0]-a[0])+(ey+dy*t-a[1])*(b[1]-a[1]))/l2;
        float off=std::max(0.f,std::max(-k,k-1))*sqrtf(l2);
        if(t<best-.5f||(t<best+.5f&&off<boff))best=t,e=i,boff=off;}
      if(e<0)break;float tout=std::max(best,tin);
      auto flat=[&](float h,int tx,int mode,float I,float ox,float oy,int kind){float t=(h-ez)/dz;t=std::max(t,tin);q={t,p,kind,tx};if(tx<0)return;
        if(mode==9||mode==21){sky(tx,sx,dz,o);q.kind=5;q.depth=1e8f;return;}
        const Tex&X=T[tx];float sc=mode==25?2048:mode==26?4096:1024;float wx=ex+dx*t+ox,wy=ey+dy*t+oy,c[4];
        if(samp(X,wy/sc*X.rows,wx/sc*X.cols,true,c))lit(c,I,t,o);};
      if(dz<0){ if(g.mt>=0&&g.mh>g.fh&&ez>g.mh&&(g.mh-ez)/dz<=tout){flat(g.mh,g.mt,0,g.ml,g.mox,g.moy,4);break;}
        if((g.fh-ez)/dz<=tout){flat(g.fh,g.ft,g.fm,g.fl,g.fox,g.foy,2);break;} }
      else if(dz>0&&(g.ch-ez)/dz<=tout){flat(g.ch,g.ct,g.cm,g.cl,g.cox,g.coy,3);break;}
      float z=ez+dz*tout;const float*a=ep+2*g.ep[e],*b=ep+2*g.ep[(e+1)%g.n];float wx=ex+dx*tout,wy=ey+dy*tout;
      float L=hypotf(b[0]-a[0],b[1]-a[1]);float along=L>0?((wx-a[0])*(b[0]-a[0])+(wy-a[1])*(b[1]-a[1]))/L:0;
      auto wall=[&](const Side&s,int k,float h1)->bool{int tx=s.tex[k];if(tx<0)return false;int m=s.mode[k];
        if(m==9||m==21){sky(tx,sx,dz,o);q={1e8f,p,5,tx};return true;}
        const Tex&X=T[tx];float sc=m==25?2048:m==26?4096:1024,c[4];
        if(!samp(X,(along+s.x0[k])/sc*X.rows,(h1+s.y0[k]-z)/sc*X.cols,true,c))return false;
        lit(c,s.light[k],tout,o);q={tout,p,1,tx};return true;};
      int ad=g.adj[e],si=g.side[e];
      if(ad<0){if(si>=0)wall(S[si],0,g.ch);if(q.kind==0)q={tout,p,1,-1};break;}
      const Poly&n=P[ad];float lo=std::max(g.fh,n.fh),hi=std::min(g.ch,n.ch);
      if(si>=0&&S[si].type==0&&wall(S[si],0,g.ch))break;
      if(z>lo&&z<hi){if(si>=0&&wall(S[si],2,hi))break;p=ad;tin=tout;continue;}
      if(si>=0){const Side&s=S[si];if(z<=lo){if(s.type==4)wall(s,1,lo);else wall(s,0,s.type==2?lo:g.ch);}else wall(s,0,g.ch);}
      if(q.kind==0)q={tout,p,1,-1};break;}
  }
  std::vector<int>ord;std::vector<float>dep(ns);
  for(int i=0;i<ns;i++){float rx=sp[i].x-ex,ry=sp[i].y-ey;dep[i]=rx*cs+ry*sn;if(dep[i]>100&&seen[sp[i].poly])ord.push_back(i);}
  std::sort(ord.begin(),ord.end(),[&](int a,int b){return dep[a]>dep[b];});
  for(int i:ord){const Spr&s=sp[i];const Tex&X=T[s.tex];float d=dep[i],lat=-(s.x-ex)*sn+(s.y-ey)*cs;
    float x0=W/2.f+(lat+s.l)*foc/d,x1=W/2.f+(lat+s.r)*foc/d,y0=H/2.f-((s.z+s.t-ez)/d-tp)*foc,y1=H/2.f-((s.z+s.b-ez)/d-tp)*foc;
    if(tilt){float X0=1e9f,X1=-1e9f,Y0=1e9f,Y1=-1e9f;bool behind=false;
      for(int k=0;k<4;k++){float a=lat+(k&1?s.r:s.l),h=s.z+(k&2?s.t:s.b)-ez,D=d*cp+h*sp_;if(D<50){behind=true;break;}
        float px=W/2.f+a*foc/D,py=H/2.f-(h*cp-d*sp_)*foc/D;X0=std::min(X0,px);X1=std::max(X1,px);Y0=std::min(Y0,py);Y1=std::max(Y1,py);}
      if(behind)continue;x0=X0;x1=X1;y0=Y0;y1=Y1;}
    for(int y=std::max(0,(int)y0);y<std::min((float)H,y1);y++)for(int x=std::max(0,(int)x0);x<std::min((float)W,x1);x++){
      Out&q=out[y*W+x];if(q.depth<d-60)continue;float u=(x+.5f-x0)/(x1-x0),v=(y+.5f-y0)/(y1-y0),c[4];
      if(tilt){float a=(x+.5f-W/2.f)/foc,b=(H/2.f-y-.5f)/foc,f=std::max(.02f,cp-b*sp_);u=(a/f*d-lat-s.l)/(s.r-s.l);v=(s.z+s.t-ez-(sp_+b*cp)/f*d)/(s.t-s.b);}
      if(u<0||u>1||v<0||v>1)continue;
      if(s.mirror&1)u=1-u;if(s.mirror&2)v=1-v;
      if(!samp(X,v*X.rows,u*X.cols,false,c,false))continue;lit(c,std::max(s.light,s.minl),d,rgb+3*(y*W+x));q={d,s.poly,6,s.tex};}}
  return 0;}
