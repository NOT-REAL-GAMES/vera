// Shared addressing for resident mesh pages. Offsets are in 32-bit words.
struct Light { float4 center, normal, energy; };
struct Frame {
    column_major float4x4 vp, inverseVP, shadow;
    float4 eye, sun, power;
    uint4 size;       // render width, height, sky width, height
    uint4 state;      // number of clusters, compact draws, effect mask, frame
    uint4 grid;       // trace step, jitter
    uint4 options;    // temporal, number of area lights, trace width, height
    Light lights[32];
};
struct Draw {
    float4 x,y,z;
    uint4 page;       // vertex base, index base, texture base, width
    uint4 attr;       // height, stable ID, changed, flags (1 cutout, 2 live page)
};
struct Task { float4 sphere; uint4 part; };
[[vk::binding(0,0)]] ConstantBuffer<Frame> f;
[[vk::binding(1,0)]] StructuredBuffer<uint> arena;
[[vk::binding(2,0)]] StructuredBuffer<Draw> draws;
[[vk::binding(3,0)]] StructuredBuffer<Task> tasks;
[[vk::binding(4,0)]] RWStructuredBuffer<uint> commands;
[[vk::binding(5,0)]] Texture2D<uint4> surface;
[[vk::binding(6,0)]] Texture2D<float> depth;
[[vk::binding(7,0)]] StructuredBuffer<uint> dome;
[[vk::binding(8,0)]] Texture2D<float> shadow;
#if STAGE_RT
[[vk::binding(9,0)]] RaytracingAccelerationStructure scene;
#endif
struct Lighting { float4 bounce; float4 reflected; };
#if STAGE_RT
[[vk::binding(10,0)]] RWStructuredBuffer<Lighting> field;
#else
[[vk::binding(10,0)]] StructuredBuffer<Lighting> field;
#endif

float3 position(Draw d,float3 p) {
    float4 a=float4(p,1);
    return float3(dot(d.x,a),dot(d.y,a),dot(d.z,a));
}
float3 normal(Draw d,float3 n) {
    float3 a=cross(d.y.xyz,d.z.xyz), b=cross(d.z.xyz,d.x.xyz), c=cross(d.x.xyz,d.y.xyz);
    return normalize(float3(dot(n,a),dot(n,b),dot(n,c)) * (dot(a,d.x.xyz)<0?-1.:1.));
}

[shader("compute")]
[numthreads(64,1,1)]
void stageCull(uint3 thread:SV_DispatchThreadID){
    uint i=thread.x;
    if(i>=f.state.x)return;
    Task task=tasks[i];
    float4 p=float4(task.sphere.xyz,1);
    float4 v=mul(f.vp,p);
    // Conservative clip-space sphere. Projection row lengths include aspect and FOV.
    float4 extent;
    [unroll] for(int j=0;j<4;j++) extent[j]=length(f.vp[j].xyz)*task.sphere.w;
    bool visible=all(abs(v.xy)<=v.w+extent.xy+extent.w)&&v.z>=-extent.z&&v.z<=v.w+extent.w+extent.z;
    uint index=0;
    if(visible)InterlockedAdd(commands[0],1,index);
    else if(f.state.y!=0)return;
    uint dst=1+5*(f.state.y!=0?index:i);
    commands[dst]=visible?task.part.y:0;
    commands[dst+1]=1;
    commands[dst+2]=task.part.x;
    commands[dst+3]=0;
    commands[dst+4]=task.part.z;
}
float3 unpack(uint c){return float3(c&255,(c>>8)&255,(c>>16)&255)/255.;}
uint pack(float3 x){
    uint3 v=uint3(saturate(x)*255+.5);
    return v.x|(v.y<<8)|(v.z<<16);
}
float3 lin(float3 c){return c*(c*(c*.305306011+.682171111)+.012522878);}
float3 texel(uint base,int2 xy,uint2 dim){
    uint2 p=uint2(clamp(xy,0,int2(dim)-1));
    return lin(unpack(arena[base+p.y*dim.x+p.x]));
}
float3 ptex(Draw d,float2 uv){
    uint2 dim=uint2(d.page.w,d.attr.x);
    float2 xy=uv*float2(dim)-.5;
    int2 p=int2(floor(xy));float2 a=frac(xy);
    return lerp(lerp(texel(d.page.z,p,dim),texel(d.page.z,p+int2(1,0),dim),a.x),
                lerp(texel(d.page.z,p+int2(0,1),dim),texel(d.page.z,p+1,dim),a.x),a.y);
}
float coverage(Draw d,float2 uv){
    uint2 dim=uint2(d.page.w,d.attr.x);
    float2 xy=uv*float2(dim)-.5;
    int2 p=int2(floor(xy));float2 a=frac(xy);
    float4 s;
    [unroll]for(int i=0;i<4;i++){
        uint2 q=uint2(clamp(p+int2(i&1,i>>1),0,int2(dim)-1));
        s[i]=float(arena[d.page.z+q.y*dim.x+q.x]>>24)/255.;
    }
    return lerp(lerp(s.x,s.y,a.x),lerp(s.z,s.w,a.x),a.y);
}
static const float cutoutThreshold=.3;
float2 unpackUV(uint flags){return float2((flags>>1)&32767,flags>>16)/float2(32767,65535);}
// A live mesh keeps its own material table and repeat UVs. The ordinary
// streamed page layout and the on-disk cache stay unchanged.
bool livePage(Draw d){return (d.attr.w&2u)!=0;}
float2 vertexUV(Draw d,uint vertex){
    uint at=d.page.x+8*vertex;
    return livePage(d)?asfloat(uint2(arena[at+6],arena[at+7])):unpackUV(arena[at+7]);
}
uint materialIndex(Draw d,uint vertex){
    if(!livePage(d))return 0;
    return d.page.z+arena[d.page.z+vertex];
}
float4 liveTexel(uint mat,float2 uv){
    float3 base=unpack(arena[mat]);
    int2 dim=int2(arena[mat+2],arena[mat+3]);
    if(any(dim==0))return float4(base,1);
    uint textureBase=mat+arena[mat+1];
    float2 xy=frac(uv)*float2(dim)-.5;
    int2 p=int2(floor(xy));
    float2 fxy=frac(xy);
    float4 taps[4];
    [unroll]for(int i=0;i<4;i++){
        int2 q=p+int2(i&1,i>>1);
        q=select(q<0,dim-1,select(q>=dim,int2(0),q));
        uint rgba=arena[textureBase+q.y*dim.x+q.x];
        taps[i]=float4(lin(unpack(rgba)),float(rgba>>24)/255.);
    }
    return float4(base,1)*lerp(lerp(taps[0],taps[1],fxy.x),lerp(taps[2],taps[3],fxy.x),fxy.y);
}
bool visibleTexel(Draw d,uint mat,float2 uv){
    if((d.attr.w&1u)==0)return true;
    if(livePage(d))return liveTexel(mat,uv).a>=asfloat(arena[mat+4]);
    return coverage(d,uv)>=cutoutThreshold;
}
float3 xyz(uint at){return asfloat(uint3(arena[at],arena[at+1],arena[at+2]));}
struct Varying {
    float4 clip:SV_Position;
    float3 n:TEXCOORD0;
    float3 base:TEXCOORD1;
    float2 uv:TEXCOORD2;
    nointerpolation uint3 info:TEXCOORD3;
};
[shader("vertex")]
Varying stageVS(uint vertex:SV_VulkanVertexID,uint id:SV_VulkanInstanceID){
    Draw d=draws[id];
    uint at=d.page.x+8*vertex;
    Varying o;
    o.clip=mul(f.vp,float4(position(d,xyz(at)),1));
    o.n=normal(d,xyz(at+3));
    o.base=unpack(arena[at+6]);
    uint flags=arena[at+7];
    o.uv=vertexUV(d,vertex);
    o.info=uint3(id,livePage(d)?0u:(flags&1u),materialIndex(d,vertex));
    return o;
}
struct ShadowVarying {
    float4 clip:SV_Position;
    float2 uv:TEXCOORD0;
    nointerpolation uint2 info:TEXCOORD1;
};
[shader("vertex")]
ShadowVarying stageShadowVS(uint vertex:SV_VulkanVertexID,uint id:SV_VulkanInstanceID){
    Draw d=draws[id];
    uint at=d.page.x+8*vertex;
    ShadowVarying o;
    o.clip=mul(f.shadow,float4(position(d,xyz(at)),1));
    o.uv=vertexUV(d,vertex);
    o.info=uint2(id,materialIndex(d,vertex));
    return o;
}
[shader("fragment")]
void stageDepth(ShadowVarying i){
    if(!visibleTexel(draws[i.info.x],i.info.y,i.uv))discard;
}
[shader("fragment")]
uint4 stageSurface(Varying i):SV_Target0{
    Draw d=draws[i.info.x];
    float3 albedo=i.base;
    if(livePage(d)){
        float4 tex=liveTexel(i.info.z,i.uv);
        if(tex.a<asfloat(arena[i.info.z+4]))discard;
        albedo=tex.rgb;
    }else{
        if(!visibleTexel(d,0,i.uv))discard;
        if(d.page.w!=0 && any(i.uv>0)) albedo=ptex(d,i.uv);
    }
    return uint4(pack(albedo),pack(normalize(i.n)*.5+.5),i.info.y|((d.attr.z==f.state.w?1u:0u)<<1),d.attr.y);
}
float3 world(uint2 pixel,float z){
    float4 pos=mul(f.inverseVP,float4((float2(pixel)+.5)/f.size.xy*2.-1.,z,1));
    return pos.xyz/pos.w;
}
float3 skyTexel(int x,int y,bool lighting){
    // Wrap the seam in azimuth and clamp at the poles.
    uint idx=uint(clamp(y,0,int(f.size.w)-1))*f.size.z+uint((x+int(f.size.z))%int(f.size.z));
    if(!lighting)return lin(unpack(dome[2+idx]));
    uint a=2+f.size.z*f.size.w+4*idx;
    return min(3.,asfloat(uint3(dome[a],dome[a+1],dome[a+2])));
}
float3 environment(float3 dir,bool lighting){
    if(f.size.z==0)return lerp(float3(.67,.81,1.),float3(.105,.34,.74),saturate(dir.y*1.4));
    float2 uv=float2(atan2(dir.x,-dir.z)*.159154943+.5,acos(clamp(dir.y,-1.,1.))*.318309886);
    float2 t=uv*float2(f.size.zw)-.5;
    int2 p=int2(floor(t));
    float2 w=t-floor(t);
    return lerp(lerp(skyTexel(p.x,p.y,lighting),skyTexel(p.x+1,p.y,lighting),w.x),
                lerp(skyTexel(p.x,p.y+1,lighting),skyTexel(p.x+1,p.y+1,lighting),w.x),w.y);
}
// Aerial perspective fades into a blurred horizon colour for this azimuth. The exact
// sky texel behind a surface would let clouds show through distant mountains.
static const uint hazeBins=64;
float3 haze(float3 dir){
    if(f.size.z==0)return environment(normalize(float3(dir.x,0,dir.z)+float3(0,.08,0)),false);
    float t=(atan2(dir.x,-dir.z)*.159154943+.5)*hazeBins-.5;
    int i=int(floor(t));
    uint base=2+5*f.size.z*f.size.w;
    uint a=base+4*uint((i+int(hazeBins))%int(hazeBins)),b=base+4*uint((i+1)%int(hazeBins));
    return lerp(asfloat(uint3(dome[a],dome[a+1],dome[a+2])),asfloat(uint3(dome[b],dome[b+1],dome[b+2])),t-floor(t));
}
float3 waves(float3 pos,float3 n){
    float t=f.eye.w;
    float2 q=pos.xz;
    float2 ripples=.045*cos(q*float2(3.7,5.1)+t*1.7)+.025*sin(q.yx*13.8-t*2.)+.06*sin(q*1.3+q.yx*.8+t);
    return normalize(float3(n.x+ripples.x,abs(n.y),n.z+ripples.y));
}
float3 norm(uint4 surf,float3 p,float3 v){
    float3 n=normalize(unpack(surf.y)*2.-1.);
    if((surf.z&1)!=0)n=waves(p,n);
    return dot(n,v)<0?-n:n;
}
float visibility(float3 p,float3 n){
    float4 q=mul(f.shadow,float4(p+n*.03,1));
    float2 uv=q.xy*.5+.5;
    if(any(abs(q.xy)>=.999)||q.z>=1||q.z<=0)return 1;
    float2 a=uv*2048.-.5;
    int2 s=int2(a);
    float4 z=float4(shadow[s],shadow[s+int2(1,0)],shadow[s+int2(0,1)],shadow[s+1]);
    float4 vis=step(q.z-.00012,z);
    float2 w=frac(a);
    return lerp(lerp(vis.x,vis.y,w.x),lerp(vis.z,vis.w,w.x),w.y);
}
#if STAGE_RT
// Only impostor cards and live pages with masks require candidate testing.
bool cardHit(uint instance,uint primitive,float2 b){
    Draw d=draws[instance];
    uint first=d.page.y+3*primitive;
    float3 weights=float3(1-b.x-b.y,b);
    float2 uv=0;
    [unroll]for(uint i=0;i<3;i++)uv+=vertexUV(d,arena[first+i])*weights[i];
    return visibleTexel(d,materialIndex(d,arena[first]),uv);
}
#define STAGE_PROCEED(q) while(q.Proceed()){ \
    if(q.CandidateType()==CANDIDATE_NON_OPAQUE_TRIANGLE&& \
       cardHit(q.CandidateInstanceID(),q.CandidatePrimitiveIndex(),q.CandidateTriangleBarycentrics())) \
        q.CommitNonOpaqueTriangleHit();}
float3 trace(float3 p,float3 dir,float tmax,out float distance){
    RayDesc r={p,.004,dir,tmax};
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene,0,255,r);
    STAGE_PROCEED(q)
    distance=tmax;
    if(q.CommittedStatus()!=COMMITTED_TRIANGLE_HIT)return environment(dir,true);
    distance=q.CommittedRayT();
    Draw d=draws[q.CommittedInstanceID()];
    uint first=d.page.y+3*q.CommittedPrimitiveIndex();
    float2 b=q.CommittedTriangleBarycentrics();
    float3 weights=float3(1-b.x-b.y,b);
    float3 albedo=0,n=0;
    float2 uv=0;
    [unroll]for(uint i=0;i<3;i++){
        uint at=d.page.x+arena[first+i]*8;
        if(livePage(d))uv+=vertexUV(d,arena[first+i])*weights[i];
        else albedo+=unpack(arena[at+6])*weights[i];
        n+=xyz(at+3)*weights[i];
    }
    if(livePage(d))albedo=liveTexel(materialIndex(d,arena[first]),uv).rgb;
    n=normal(d,n);
    return albedo*(.25+f.power.rgb*.31831*abs(dot(n,f.sun.xyz)));
}
[shader("compute")]
[numthreads(8,8,1)]
void stageTrace(uint3 id:SV_DispatchThreadID){
    if(any(id.xy>=f.options.zw))return;
    uint2 px=min(id.xy*f.grid.xy+f.grid.zw,f.size.xy-1);
    float z=depth[px];uint4 surf=surface[px];
    Lighting light;
    light.bounce=float4(0,0,0,1);
    light.reflected=float4(0,0,0,1);
    if(z<1){
        float3 p=world(px,z);
        float3 v=normalize(f.eye.xyz-p),n=norm(surf,p,v);
        float3 start=p+n*.007;
        uint shQ=(f.state.z>>4u)&3u, rfQ=(f.state.z>>6u)&3u, aoQ=(f.state.z>>8u)&3u, giQ=(f.state.z>>10u)&3u;
        if(((f.state.z&1)!=0)&&shQ>0u&&dot(n,f.sun.xyz)>0){
            float shMax = shQ==1u ? 120. : 3000.;
            RayDesc r={start,.002,f.sun.xyz,shMax};
            RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
            q.TraceRayInline(scene,0,255,r);
            STAGE_PROCEED(q)
            light.bounce.w=q.CommittedStatus()==COMMITTED_TRIANGLE_HIT?0.:1.;
        }
        if(((f.state.z&12)!=0)&&(aoQ>0u||giQ>0u)){
            float a=frac(52.982*frac(dot(float2(px),float2(.06711056,.00583715)))+f.state.w*.618034);
            float t=frac(7.39*a)*.88;
            float3 x=normalize(cross(n,abs(n.y)>.92?float3(1,0,0):float3(0,1,0)));
            float3 d=normalize(n*sqrt(1.-t)+sqrt(t)*(cos(a*6.283)*x+sin(a*6.283)*cross(n,x)));
            float maxD = giQ==0u ? (aoQ==1u ? 0.8 : (aoQ==3u ? 2.0 : 1.3)) : (giQ==1u ? 8. : 20.);
            float dist;
            float3 incoming=trace(start,d,maxD,dist);
            if(((f.state.z&8)!=0)&&giQ>0u){
                if(giQ==3u){
                    float a2=frac(a+.5), t2=frac(7.39*a2)*.88;
                    float3 d2=normalize(n*sqrt(1.-t2)+sqrt(t2)*(cos(a2*6.283)*x+sin(a2*6.283)*cross(n,x)));
                    float dist2;
                    incoming=.5*(incoming+trace(start,d2,20.,dist2));
                }
                light.bounce.rgb=.21*min(incoming,1.2);
            }
            if(((f.state.z&4)!=0)&&aoQ>0u)light.reflected.w=.48+.52*saturate(dist*1.25);
        }
        if(((f.state.z&2)!=0)&&rfQ>0u){
            float dist;
            float rfMax = rfQ==1u ? 80. : (rfQ==3u ? 800. : 500.);
            light.reflected.rgb=trace(start,reflect(-v,n),rfMax,dist);
            if((surf.z&1)!=0){
                float3 ground=trace(p-.018*n,refract(-v,n,.75),32,dist);
                light.bounce.rgb=lerp(float3(.012,.29,.28),ground,exp(-dist*float3(.72,.29,.22)));
            }
        }
    }
    field[id.x+id.y*f.options.z]=light;
}
#endif
float3 areaLights(float3 p,float3 n){
    float3 value=0;
    for(uint i=0;i<f.options.y;i++){
        Light l=f.lights[i];
        float3 delta=l.center.xyz-p;
        float d2=max(dot(delta,delta),.001);
        float3 wi=delta*rsqrt(d2);
        float projected=l.center.w*l.normal.w*saturate(-dot(l.normal.xyz,wi));
        value+=l.energy.rgb*(saturate(dot(n,wi))*projected/(3.14159*d2+projected));
    }
    return value;
}
[shader("fragment")]
float4 stageShade(float4 clip:SV_Position):SV_Target0{
    uint2 px=uint2(clip.xy);
    float z=depth[px];
    float3 p=world(px,z),v=normalize(f.eye.xyz-p);
    float3 sky=environment(-v,false);
    float3 result=sky;
    float reactive=0;
    if(z<1){
        uint4 surf=surface[px];
        float3 base=unpack(surf.x);
        float3 n=norm(surf,p,v);
        float3 r=reflect(-v,n);
        float3 bounce=0;
        float3 reflection=environment(r,false);
        float ao=1;
        float lit=1;
        bool water=((surf.z&1)!=0)!=0;
        if((f.state.z&15u)!=0){
            uint2 loc=px/f.grid.xy;
            Lighting light=field[loc.y*f.options.z+loc.x];
            float confidence=1;
            if(f.grid.x>1){
                uint2 sample=min(loc*f.grid.xy+f.grid.zw,f.size.xy-1);
                float delta=abs(depth[sample]-z)/max(.0001,1.-z);
                confidence=saturate(1.-delta*10.)*saturate(dot(n,norm(surface[sample],p,v))*2.-1.);
            }
            lit=lerp(1.,light.bounce.w,confidence);
            ao=lerp(1.,light.reflected.w,confidence);
            bounce=light.bounce.rgb*confidence;
            if((f.state.z&2)!=0)reflection=lerp(reflection,light.reflected.rgb,confidence);
        }
        if(!((f.state.z&1)!=0))lit=visibility(p,n);
        float direct=saturate(dot(n,f.sun.xyz))*lit;
        float3 ambient=lerp(float3(.12,.11,.08),float3(.26,.36,.49),n.y*.5+.5);
        result=base*(f.power.rgb*(direct*.31831)+areaLights(p,n)+ao*(ambient+bounce));
        float grazing=pow(1.-saturate(dot(v,n)),5.);
        if(water){
            float3 transmitted=((f.state.z&2)!=0)?bounce:lerp(float3(.013,.23,.25),float3(.08,.57,.55),direct);
            result=lerp(transmitted,reflection,.02+.98*grazing);
            result+=lit*pow(saturate(dot(r,f.sun.xyz)),380.)*f.power.rgb;
            reactive=.3;
        }else result+=reflection*(.014+.07*grazing)*ao;
        float d=length(f.eye.xyz-p);
        result=lerp(result,haze(-v),1-exp(-.00056*d));
        if(f.eye.y<-.22)result=lerp(result,float3(.012,.18,.22),1-exp(-.17*d));
        if((surf.z&2)!=0)reactive=.95;
    }
    if(f.options.x!=0)return float4(result,reactive+(((f.state.z&8)!=0)?8:0));
    return float4(pow(saturate(result/(1.+result)),1./2.2),1);
}
