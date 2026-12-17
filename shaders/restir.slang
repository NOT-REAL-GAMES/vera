// Fused spatiotemporal reservoir resampling for one diffuse bounce.
// Sources are immutable during a dispatch. Each record has exactly one writer,
// including sky pixels and odd image edges. No subgroup assumptions.
#ifndef VERA_GI_VISIBILITY_LIMIT
#define VERA_GI_VISIBILITY_LIMIT 0
#endif
struct PackedGI {
    uint4 surface; // linear clip W, primary normal, direction, hit distance
    uint4 sampleData; // hit normal, incident RG, B/count/age/material, W * cos(theta)
};
[[vk::binding(18,0)]] StructuredBuffer<PackedGI> previousGI;
[[vk::binding(19,0)]] RWStructuredBuffer<PackedGI> nextGI;
uint giMaterialKey(uint material) {
#if VERA_ACTORS
    return actorMaterial(material) ? (0x800u | (material & 0x7ffu)) : (material & 0xfffu);
#else
    return material;
#endif
}

#if VERA_RESTIR_FAST
uint giIndex(uint2 pixel) {
    return (pixel.y>>1)*((camera.controls.z+1u)>>1)+(pixel.x>>1);
}
// Cycle over the four lanes of each quad. The reader reconstructs the actual
// source coordinate so the packed depth belongs to the right jittered ray.
uint2 giOwner(uint2 pixel, uint frame) {
    uint2 corner = pixel & ~1u;
    uint key = (pixelSeed(corner)>>2u)^frame;
    return min(corner+uint2(key&1u,(key>>1u)&1u),camera.controls.zw-1u);
}
bool writesGI(uint2 pixel) { return all(giOwner(pixel,camera.controls.y)==pixel); }
#else
uint giIndex(uint2 pixel) { return pixel.y * camera.controls.z + pixel.x; }
bool writesGI(uint2 pixel) { return true; }
#endif
uint packDirection(float3 v) {
    float2 p = v.xy / max(dot(abs(v),float3(1)),1e-12);
    if (v.z < 0) p = (1.0-abs(p.yx))*float2(p.x<0 ? -1:1,p.y<0 ? -1:1);
    return spirv_asm { result:$$uint = OpExtInst glsl450 56 $p };
}
uint packRadiance(float2 v) {
    float2 h = clamp(v,0.0,65504.0);
    return spirv_asm { result:$$uint = OpExtInst glsl450 58 $h };
}
float aoFactor(float distance) {
    return distance < 0 ? 1 : lerp(0.22,1.0,saturate(distance/1.3));
}
struct GIPath {
    float3 dir;
    float distance;
    uint hitNormal;
    float3 incoming;
    uint age;
};
struct GIReservoir {
    float3 selected;
    GIPath path;
    float weightSum;
    uint count;
};

// Match the reservoir estimator to the accumulation domain. The unfiltered
// reference targets display response. KRU combines radiance before tone
// mapping, so proposals, stored normalizations and resolve stay linear.
float3 giColor(float3 radiance) {
#if VERA_KRU
    return radiance;
#else
    return displayColor(radiance);
#endif
}
// Visibility shortcuts are always bounded in display levels.
float3 giImpact(float3 a, float3 b) {
#if VERA_KRU
    return abs(displayColor(a)-displayColor(b));
#else
    return abs(a-b);
#endif
}

struct Receiver {
    float3 base;
    float3 color;
    float3 diffuse;
    uint material;
};
float3 contribution(GIPath path, Receiver receiver) {
#if VERA_KRU
    return receiver.diffuse * (aoFactor(path.distance)*path.incoming);
#else
    return displayColor(receiver.base + receiver.diffuse * (aoFactor(path.distance)*path.incoming)) - receiver.color;
#endif
}
float importance(float3 response) {
    return max(1e-5,dot(response,float3(0.2126,0.7152,0.0722)));
}

// With one history tap its geometry can be checked before shading either
// candidate. The full-rate variant below keeps its sequential reservoir.
#if VERA_NIGHT_COMPUTE && (VERA_OPT_EARLY || VERA_OPT_BOUNCE)
#define VERA_PRECHECK_GI 1
struct GIProposal {
    GIPath path;
    float scale,ratio;
    bool valid;
};
#else
#define VERA_PRECHECK_GI 0
#endif
void offerGI(inout GIReservoir r, GIPath path, float scale, float ratio, uint seed, Receiver receiver) {
    // The proposal cosine cancels for a fresh sample. When shifting an old
    // path, restore the receiver cosine ratio and the solid-angle Jacobian.
    // Treat each valid source reservoir as one proposal to limit feedback.
    float3 response = contribution(path,receiver);
    float weight = importance(response)*scale*ratio;
    r.weightSum += weight;
    r.count++;
    if (random(seed)*r.weightSum < weight) {
        r.path = path;
        r.selected = response;
    }
}

#if VERA_PRECHECK_GI
void reuseGI(inout GIProposal proposal, int2 source, float expectedDepth, float3 world,
#else
void reuseGI(inout GIReservoir r, int2 source, float expectedDepth, float3 world,
#endif
             float3 normal, uint seed, Receiver receiver, bool moving) {
    if (any(source < 0) || any(uint2(source) >= camera.controls.zw)) return;
    PackedGI h = previousGI[giIndex(uint2(source))];
    float depth = asfloat(h.surface.x);
    uint count = (h.sampleData.z>>16u)&3u;
    uint age = (h.sampleData.z>>18u)&3u;
    if ((h.sampleData.z>>20u) != receiver.material) return;
    if (count == 0 || age >= 3 || abs(depth-expectedDepth)>0.025*expectedDepth) return;
    float3 oldNormal = unpackOct(h.surface.y);
    if (dot(oldNormal,normal) < 0.95) return;
    float2 ndc = (float2(source)+0.5)*(2.0/float2(camera.controls.zw))-1.0;
    float3 oldWorld = mul(scene.previousScreenToWorld,float4(ndc*depth,depth,1)).xyz;
    float3 delta = oldWorld-world;
    float footprint = expectedDepth/float(camera.controls.w);
    if (!moving && (abs(dot(normal,delta)) > 0.002+footprint || dot(delta,delta)>sq(8*footprint))) return;

    GIPath path;
    path.age = age+1;
    path.dir = unpackOct(h.surface.z);
    path.distance = asfloat(h.surface.w);
    path.hitNormal = h.sampleData.x;
    path.incoming = float3(unpackUV(h.sampleData.y),unpackUV(h.sampleData.z & 65535u).x);
    float oldCos = dot(oldNormal,path.dir);
    if (oldCos < 0.02) return;
    float jacobian = 1;
    if (path.distance >= 0) {
        // Reconnect the selected secondary point to this receiver. The change
        // of solid angle is (cosY_new/cosY_old) * (r_old/r_new)^2.
        float3 hitNormal = unpackOct(path.hitNormal);
        float before = dot(hitNormal,path.dir);
        float3 connection = delta + path.dir*path.distance;
        float distance2 = dot(connection,connection);
        if (distance2 < 0.0001 || distance2 > 250*250 || abs(before) < 0.02) return;
        path.dir = connection*rsqrt(distance2);
        jacobian = (dot(hitNormal,path.dir)/before)*sq(path.distance)/distance2;
        if (jacobian < 0.5 || jacobian > 2) return;
        path.distance = sqrt(distance2);
    }
    // Sky samples are directions at infinity and keep a unit Jacobian.
    float ratio = jacobian * dot(normal,path.dir)/oldCos;
    if (ratio < 0.5 || ratio > 2) return;
#if VERA_PRECHECK_GI
    proposal.path = path;
    proposal.scale = asfloat(h.sampleData.w);
    proposal.ratio = ratio;
    proposal.valid = true;
#else
    offerGI(r,path,asfloat(h.sampleData.w),ratio,seed,receiver);
#endif
}

struct GIOutcome {
    float3 result,fallback;
    float scale;
    bool validate;
};
GIOutcome resolveGI(GIReservoir r, float3 baseColor, float3 baseline, bool writer) {
    float scale = r.weightSum/(float(r.count)*importance(r.selected));
    // Test the worst possible change in displayed RGB before quantization.
    // Every path written to a GI reservoir must pass full visibility. The
    // shortcut is limited to non-writers, so it cannot poison path history.
    float3 result = baseColor + lerp(baseline,r.selected*scale,0.65);
    float3 fallback = baseColor + baseline;
    float3 impact = giImpact(result,fallback);
    bool validate = r.path.age != 0;
#if VERA_RESTIR_FAST && VERA_GI_VISIBILITY_LIMIT > 0
    validate = validate && (writer || max(impact.x,max(impact.y,impact.z)) > VERA_GI_VISIBILITY_LIMIT/255.0);
#endif
    GIOutcome outcome = {result,fallback,scale,validate};
    return outcome;
}

void storeGI(uint2 pixel, float3 world, float3 normal, uint material, Hit hit,
             GIPath path, float scale, uint count) {
#if VERA_NIGHT_COMPUTE && VERA_OPT_METADATA
#if VERA_ACTORS
    if (path.age==0 && hit.distance>=0)
        path.hitNormal = hitGeometricNormalWordFor(hit.primitive);
#else
    if (path.age==0 && hit.distance>=0) path.hitNormal = attributes[hit.primitive].normals.w;
#endif
#endif
    float depth = mul(camera.viewProjection,float4(world,1)).w;
    PackedGI record;
    record.surface = uint4(asuint(depth),packDirection(normal),packDirection(path.dir),asuint(path.distance));
    uint metadata = (count<<16u) | (path.age<<18u) | (giMaterialKey(material)<<20u);
    record.sampleData = uint4(path.hitNormal,packRadiance(path.incoming.rg),
                              packRadiance(float2(path.incoming.b,0)) | metadata,asuint(scale));
    nextGI[giIndex(pixel)] = record;
}

#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
bool visibleBounce(DeferredShadow shadow, bool equivalent) {
    if (equivalent) {
        rayCount(8);
        return false;
    }
    rayCount(3);
    return lampVisible(shadow.p,shadow.origin,shadow.lamp);
}
#endif

float3 resampleGI(uint2 pixel, float3 world, float3 origin, float3 normal,
                  float3 direction, Hit hit, float3 incoming, uint seed, float3 base, float3 diffuse,
                  out float noise,
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
                  uint material, DeferredShadow shadow, float3 bounced) {
#else
                  uint material) {
#endif
    noise = 0;
#if VERA_NIGHT_COMPUTE && VERA_OPT_METADATA
    uint geometric = 0;
#elif VERA_ACTORS
    uint geometric = hit.distance < 0 ? 0u : hitGeometricNormalWordFor(hit.primitive);
#else
    uint geometric = hit.distance < 0 ? 0u : attributes[hit.primitive].normals.w;
#endif
    GIPath fresh = {direction,hit.distance,geometric,incoming,0};
#if VERA_PRECHECK_GI
    Receiver receiver = {base,float3(0),diffuse,giMaterialKey(material)};
    GIProposal proposal = (GIProposal)0;
#else
    Receiver receiver = {base,giColor(base),diffuse,giMaterialKey(material)};
    float3 baseline = contribution(fresh,receiver);
    GIReservoir r = {baseline,fresh,importance(baseline),1};
#endif
    uint rng = hash32(seed ^ (camera.controls.y*0x9e3779b9u));
    if (scene.reuse.x != 0) {
        bool reprojected;
        int2 p = int2(0);
        float expectedDepth = 0;
        bool moving = false;
#if VERA_ACTORS
        ReceiverReprojection rr = reprojectReceiver(pixel,world);
        reprojected = rr.valid && all(rr.uv>=0) && all(rr.uv<1);
        if (reprojected) {
            p = int2(rr.uv*float2(camera.controls.zw));
            expectedDepth = rr.depth;
            moving = rr.moving;
        }
#else
        float4 clip = mul(scene.previousJitteredVP,float4(world,1));
        reprojected = clip.w > 0 && all(abs(clip.xy) < clip.w);
        if (reprojected) {
            p = int2((clip.xy/clip.w*0.5+0.5)*float2(camera.controls.zw));
            expectedDepth = clip.w;
        }
#endif
        if (reprojected) {
#if VERA_RESTIR_FAST
            // Dither the previous quad lookup by at most one pixel per axis
            // to avoid reusing the same path across a fixed block of four.
            int2 offset = int2(rng&1u,(rng>>1u)&1u)-int2((rng>>2u)&1u,(rng>>3u)&1u);
            int2 tap = clamp(p+offset,int2(0),int2(camera.controls.zw)-1);
            int2 source = int2(giOwner(uint2(tap),camera.controls.y-1u));
#if VERA_PRECHECK_GI
            reuseGI(proposal,source,expectedDepth,world,normal,rng+1,receiver,moving);
#else
            reuseGI(r,source,expectedDepth,world,normal,rng+1,receiver,moving);
#endif
#else
            reuseGI(r,p,expectedDepth,world,normal,rng+1,receiver,moving);
            // One stochastic neighbor in the previous frame, excluding the
            // reprojected pixel. Limit its influence to slow sample collapse.
            int2 offset = int2(int(rng&3u)-2,int((rng>>2u)&3u)-2);
            offset += int2(offset.x>=0 ? 1:0,offset.y>=0 ? 1:0);
            reuseGI(r,p+offset,expectedDepth,world,normal,rng+2,receiver,moving);
#endif
        }
    }
    bool writer = writesGI(pixel);
#if VERA_PRECHECK_GI
    rayCount(proposal.valid ? 10u : 9u);
#if VERA_OPT_EARLY
    if (!proposal.valid) {
        // Only the fresh proposal. M=W=1, including the black-response case.
        float3 result = giColor(base + diffuse*(aoFactor(hit.distance)*incoming));
#if VERA_OPT_BOUNCE
        if (shadow.active) {
            float3 bright = giColor(base + diffuse*(aoFactor(hit.distance)*(incoming+bounced)));
            if (visibleBounce(shadow,!writer && all(giImpact(bright,result)<=1.0/255))) {
                fresh.incoming += bounced;
                result = bright;
            }
        }
#endif
        if (writer) storeGI(pixel,world,normal,material,hit,fresh,1,1);
#if VERA_KRU
        noise = .8*kruLuma(result-base)/(.01+kruLuma(result));
#endif
        return result;
    }
#endif
    receiver.color = giColor(base);
    float3 baseline = contribution(fresh,receiver);
    GIReservoir r = {baseline,fresh,importance(baseline),1};
    if (proposal.valid) offerGI(r,proposal.path,proposal.scale,proposal.ratio,rng+1,receiver);
#elif VERA_NIGHT_COMPUTE
    rayCount(r.count>1 ? 10u : 9u);
#endif
    GIOutcome outcome = resolveGI(r,receiver.color,baseline,writer);
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
    if (shadow.active) {
        // Evaluate both visibility endpoints with identical RNG. A small
        // linear-light contribution alone cannot bound the resampled output.
        GIPath bright = fresh;
        bright.incoming += bounced;
        float3 response = contribution(bright,receiver);
        GIReservoir other = {response,bright,importance(response),1};
        if (proposal.valid) offerGI(other,proposal.path,proposal.scale,proposal.ratio,rng+1,receiver);
        GIOutcome lit = resolveGI(other,receiver.color,response,writer);
        // There is exactly one historical proposal. Equal ages therefore
        // select the same path. Bound both outcomes of GI revalidation.
        bool equivalent = !writer && other.path.age==r.path.age && lit.validate==outcome.validate &&
                          all(giImpact(lit.result,outcome.result)<=1.0/255) &&
                          all(giImpact(lit.fallback,outcome.fallback)<=1.0/255);
        if (visibleBounce(shadow,equivalent)) {
            fresh = bright;
            r = other;
            outcome = lit;
        }
    }
#endif
    float end = r.path.distance;
    float limit = end < 0 ? 250 : end-max(0.002,end*0.0002);
#if VERA_SER_MODE == 4
    ReorderThread(uint(outcome.validate),1u);
#endif
    if (outcome.validate) {
#if VERA_NIGHT_COMPUTE
        rayCount(4);
#endif
        if (occludedGI(origin,r.path.dir,limit)) {
            r.path = fresh;
            outcome.result = outcome.fallback;
            outcome.scale = 1;
            r.count = 1;
        }
    }
    // Pack only the elected sample. The 35% fresh estimate affects the
    // displayed response and is never fed back as a path.
    [branch] if (writer) storeGI(pixel,world,normal,material,hit,r.path,outcome.scale,r.count);
#if VERA_KRU
    // Estimate uncertainty from the actual direct-vs-indirect balance and
    // the discrepancy between fresh GI and the visible reservoir estimate.
    // Low support after disocclusion is noisy even when both estimates match.
    float residual = kruLuma(abs(outcome.result-outcome.fallback));
    float indirect = kruLuma(outcome.result-base);
    noise = ((r.count>1 ? .35 : .8)*indirect + residual)/(.01+kruLuma(outcome.result));
#endif
    return outcome.result;
}
