// Adaptive reflection and directional visibility in the fused night kernel.
// Quad lanes are tid ^ 8, ^ 16, ^ 24. The corner diagonally opposite the
// rotating GI writer is the only lane allowed to reconstruct either signal.
static const uint shareRough = 1u, shareMoon = 2u;
groupshared float4 surfaceTile[32];
groupshared uint surfaceFlags[32];

bool previousSurface(uint2 pixel,float3 p,float3 n,uint material) {
    if (scene.reuse.x == 0) return false;
    float3 previous;
    float expectedDepth;
    bool moving = false;
#if VERA_ACTORS
    ReceiverReprojection rr = reprojectReceiver(pixel,p);
    if (!rr.valid || any(rr.uv<0) || any(rr.uv>=1)) return false;
    uint2 q = uint2(rr.uv*float2(camera.controls.zw));
    expectedDepth = rr.depth;
    moving = rr.moving;
#else
    float4 clip = mul(scene.previousJitteredVP,float4(p,1));
    if (clip.w<=0 || any(abs(clip.xy)>=clip.w)) return false;
    uint2 q = uint2((clip.xy/clip.w*.5+.5)*float2(camera.controls.zw));
    expectedDepth = clip.w;
#endif
    if (any(q>=camera.controls.zw)) return false;
    uint4 h = previousDI[q.y*camera.controls.z+q.x];
    if (((h.z>>16)&255u)==0 || (h.y>>16)!=diMaterialKey(material) ||
        dot(normalDI(h.y),n)<.98) return false;
    float depth = asfloat(h.x);
    if (abs(depth-expectedDepth)>.01*expectedDepth) return false;
    float2 ndc = (float2(q)+.5)*(2.0/float2(camera.controls.zw))-1;
    previous = mul(scene.previousScreenToWorld,float4(ndc*depth,depth,1)).xyz;
    return moving || abs(dot(n,previous-p)) <= .002 + expectedDepth/float(camera.controls.w);
}

uint shareMask(uint tid,uint2 pixel,uint primitive,float3 p,float3 n,Surface s,float3 f) {
    float depth = mul(camera.viewProjection,float4(p,1)).w;
    uint flags = 0;
    if (primitive!=0xffffffffu && scene.reuse.x!=0) {
#if VERA_ACTORS
        bool solid = actorPrimitive(primitive) ? parameter(s.materialId,67)==0
                                               : (attributes[primitive].prefix.w & cutoutBit)==0;
#else
        bool solid = (attributes[primitive].prefix.w & cutoutBit)==0;
#endif
        if (solid) {
#if VERA_OPT_ROUGH
            if (s.specular_roughness>=.7 && s.base_metalness==0 && all(f<=.08) && any(f>0))
                flags |= shareRough;
#endif
#if VERA_OPT_MOON
            if (dot(n,sunDirection())>0) flags |= shareMoon;
#endif
        }
    }
    surfaceFlags[tid] = (s.materialId<<2) | flags;
    surfaceTile[tid] = float4(n,depth);
    GroupMemoryBarrierWithGroupSync();

    if (flags==0 || any((pixel ^ giOwner(pixel,camera.controls.y))!=1u)) return 0;
    [unroll] for (uint i=1;i<4;++i) {
        uint k = tid^(i*8u);
        float4 neighbor = surfaceTile[k];
        uint peer = surfaceFlags[k];
        if ((peer>>2)!=s.materialId || dot(n,neighbor.xyz)<.98 ||
            abs(depth-neighbor.w)>.01*depth) return 0;
        flags &= peer;
    }
    if (flags!=0 && !previousSurface(pixel,p,n,s.materialId)) return 0;
    return flags;
}

#if VERA_OPT_MOON
groupshared uint moonTile[32];
bool adaptiveMoon(uint tid,uint share,float3 origin,float3 p,bool facing) {
    bool candidate = (share & shareMoon)!=0;
    bool blocked = false;
    if (!candidate && facing) {
        rayCount(2);
        blocked = occludedGI(origin,sunDirection(),500);
    }
    moonTile[tid] = uint(blocked);
    GroupMemoryBarrierWithGroupSync();
    if (!candidate) return blocked;

    float4 clip = mul(scene.shadowVP,float4(p,1));
    float3 ndc = clip.xyz / max(clip.w,1e-5);
    uint width, height;
    shadowDepth.GetDimensions(width,height);
    if (all(abs(ndc.xy)<1-2.0/float2(width,height)) && ndc.z>0 && ndc.z<1) {
        float map = sunVisibility(p);
        uint votes = moonTile[tid^8u] + moonTile[tid^16u] + moonTile[tid^24u];
        if ((votes==0 && map==1) || (votes==3 && map==0)) {
            rayCount(7);
            return votes==3;
        }
    }
    rayCount(2);
    return occludedGI(origin,sunDirection(),500);
}
#endif

#if VERA_OPT_ROUGH
groupshared float3 reflectionTile[32];
float3 adaptiveReflection(uint tid,uint share,float3 origin,float3 n,float3 t,float3 v,
                          float roughness,uint2 base,uint2 pixel,uint stratum,uint seed,
                          float3 f,bool surfacePixel) {
    bool candidate = (share & shareRough)!=0;
    float3 value = 0;
    bool trace = surfacePixel && !candidate;
#if VERA_OPT_ZERO
    trace = trace && any(f!=0);
#endif
    if (trace) {
        float3 r = reflect(-v,n);
        float3 rough = packetCosine(n,t,base,pixel,stratum,1);
        float3 dir = safeNormal(lerp(r,rough,sq(roughness)),r);
        rayCount(0);
        value = shadeRay(origin,dir,traceScene(origin,dir,250,false,seed));
    } else if (surfacePixel) rayCount(5);
    reflectionTile[tid] = value;
    GroupMemoryBarrierWithGroupSync();
    if (!candidate) return value;
    // Only the unmodulated incoming radiance crosses the quad.
    return (reflectionTile[tid^8u]+reflectionTile[tid^16u]+reflectionTile[tid^24u])/3;
}
#endif
