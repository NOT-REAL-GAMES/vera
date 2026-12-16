// KRU temporal reconstruction. RGB is pre-exposed, linear and unclipped until
// the final display transform. The two alpha channels have different meanings:
// lighting packs reactivity/noise, history carries accumulated sample weight.
struct Frame
{
    column_major float4x4 previousFromCurrent;
    uint2 inputSize;
    uint2 outputSize;
    float2 jitter;
    uint preset; // performance, balanced, quality, native
    uint flags;  // reset, jittered, object motion, still camera, ray denoising
};

[[vk::push_constant]] ConstantBuffer<Frame> frame;
[[vk::binding(0, 0)]] Texture2D<float4> source;
[[vk::binding(1, 0)]] Texture2D<float> depth;
[[vk::binding(2, 0)]] Texture2D<float4> history;
[[vk::binding(3, 0)]] Texture2D<float> historyDepth;
[[vk::binding(4, 0)]] SamplerState linearClamp;
[[vk::binding(5, 0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> nextHistory;
[[vk::binding(6, 0)]] [[vk::image_format("r32f")]] RWTexture2D<float> nextDepth;
[[vk::binding(7, 0)]] RWTexture2D<unorm float4> outputColor;
[[vk::binding(8, 0)]] Texture2D<float4> objectMotion;

int2 limit(int2 p) { return clamp(p,0,int2(frame.inputSize)-1); }
float3 tap(int2 p) { return source.Load(int3(limit(p),0)).rgb; }
float luma(float3 c) { return dot(c,float3(.2126,.7152,.0722)); }

// Monotone plane and local peak fit from KRU-27. At silhouettes a straight
// ramp across the center would erase thin wires and isolated leaves.
float3 slope(float3 l, float3 c, float3 r)
{
    float3 a = c-l, b = r-c;
    return select(a*b > 0, sign(a)*min(2*min(abs(a),abs(b)),abs(.5*(a+b))), 0);
}

// Reconstruct the inner two cubic weights with a linear lookup. Fold the
// small corner weights into the normalization to keep constants exact.
float4 cubicHistory(float2 uv)
{
    float2 size = float2(frame.outputSize);
    float2 p = uv*size-.5;
    float2 f = frac(p), g = 1-f;
    float2 w0 = -.5*f*g*g, w3 = -.5*g*f*f;
    float2 w2 = f*(.5+f*(2-1.5*f));
    float2 middle = 1-w0-w3;
    float2 base = floor(p)+.5;
    float2 m = (base+w2/middle)/size;
    float2 a = (base-1)/size, b = (base+2)/size;
    float4 mid = history.SampleLevel(linearClamp,m,0);
    float4 sides = history.SampleLevel(linearClamp,float2(a.x,m.y),0)*w0.x
                 + history.SampleLevel(linearClamp,float2(b.x,m.y),0)*w3.x;
    float4 ends = history.SampleLevel(linearClamp,float2(m.x,a.y),0)*w0.y
                + history.SampleLevel(linearClamp,float2(m.x,b.y),0)*w3.y;
    float div = middle.x+middle.y-middle.x*middle.y;
    float3 rgb = (mid.rgb*(middle.x*middle.y)+sides.rgb*middle.y+ends.rgb*middle.x)/div;
    return float4(max(rgb,0),mid.w);
}

[shader("compute")]
[numthreads(8,8,1)]
void reconstruct(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy;
    if (any(pixel >= frame.outputSize)) return;
    float2 uv = (float2(pixel)+.5)/float2(frame.outputSize);
    float2 src = uv*float2(frame.inputSize)+frame.jitter;
    int2 base = int2(floor(src)), center = limit(base);
    float2 d = frac(src)-.5;
    float z = depth.Load(int3(center,0));
    float4 sample = source.Load(int3(center,0));
    float noiseIndex = floor(.5*sample.a);
    float noise = noiseIndex*(1.0/15.0);
    float reactive = sample.a-2*noiseIndex;
    bool jittered = (frame.flags & 2u) != 0;
    bool denoised = (frame.flags & 16u) != 0;
    bool native = frame.preset == 3;
    bool fast = frame.preset == 0;

    // Reproject to the stable output grid. Object vectors already include
    // camera motion. An explicit negative validity flag forces a fresh sample.
    float4 clip = mul(frame.previousFromCurrent,float4(2*uv-1,z,1));
    float3 projected = clip.xyz/max(clip.w,1e-8);
    float2 oldUV = .5*projected.xy+.5;
    bool forward = clip.w>0;
    if ((frame.flags & 4u) != 0) {
        float4 motion = objectMotion.Load(int3(center,0));
        if (motion.w>0) {
            oldUV = uv+motion.xy;
            projected.z = motion.z;
            forward = true;
        } else if (motion.w<0) forward = false;
    }
    float velocity = length((oldUV-uv)*frame.outputSize);
    bool valid = (frame.flags & 1u)==0 && forward && all(oldUV>=0)
                 && all(oldUV<1) && projected.z>=0 && projected.z<=1;
    int2 pos = clamp(int2(oldUV*frame.outputSize),0,int2(frame.outputSize)-1);
    // Near the far plane small absolute changes represent large distances.
    // Reject sky/surface mismatches explicitly, even when depths nearly agree.
    bool staticAA = valid && (frame.flags & 14u)==10u;
    // Camera-driven, jittered motion, including native-resolution AA.
    // Object vectors can describe unrelated motion across a silhouette.
    bool cameraPan = (frame.flags & 14u)==2u;
    bool canRecover = valid && cameraPan;
    float oldZ = 0;
    if (valid) {
        oldZ = historyDepth.Load(int3(pos,0));
        float tolerance = max(2e-6,.018*(1-projected.z));
        valid = abs(oldZ-projected.z)<tolerance && ((z==1)==(oldZ==1));
    }

    // Parallax between a pixel's two possible surfaces, measured at input
    // resolution. Only allow alternate coverage when both move together.
    float checkZ = oldZ;
    canRecover = canRecover && !valid;
    if (canRecover) {
        // Vary current depth along this pixel's ray until its projected
        // depth matches oldZ. The third matrix column is d(clip)/d(z).
        float4 col = float4(frame.previousFromCurrent[0][2],frame.previousFromCurrent[1][2],
                            frame.previousFromCurrent[2][2],frame.previousFromCurrent[3][2]);
        float divisor = col.z-oldZ*col.w;
        float dz = (oldZ*clip.w-clip.z)/(abs(divisor)>1e-8 ? divisor : 1);
        float4 other = clip + col*dz;
        float2 parallax = .5*frame.inputSize*(other.xy/max(other.w,1e-8)-projected.xy);
        checkZ = z+dz;
        const float maxParallax = 1.2; // input pixels
        canRecover = abs(divisor)>1e-8 && other.w>0 && checkZ>=0 && checkZ<=1.000001
                     && dot(parallax,parallax)<maxParallax*maxParallax;
    }

    float3 c = sample.rgb;
    float3 l = tap(base-int2(1,0)), r = tap(base+int2(1,0));
    float3 t = tap(base-int2(0,1)), b = tap(base+int2(0,1));
    float3 lo = min(c,min(min(l,r),min(t,b)));
    float3 hi = max(c,max(max(l,r),max(t,b)));
    float3 average = (l+r+t+b)*.25;
    float contrast = luma(hi-lo)/(.02+luma(hi+lo));
    float3 plane = c+slope(l,c,r)*d.x+slope(t,c,b)*d.y;
    float3 peaks = (c-clamp(c,min(l,r),max(l,r)))*(.5-6*d.x*d.x)
                 + (c-clamp(c,min(t,b),max(t,b)))*(.5-6*d.y*d.y);
    float3 bilinear = source.SampleLevel(linearClamp,src/float2(frame.inputSize),0).rgb;
    float3 estimate = clamp(lerp(bilinear,plane,.65)+.19*peaks,lo,hi);
    float support = 1;
    float edge = 0;
    bool alternateCoverage = false;
    if (native && !jittered) estimate = c;
    else {
        // Local detail, missing history and reactive surfaces merit a depth
        // check. On stable flat surfaces skip the extra depth and corner taps.
        float2 ratio = float2(frame.outputSize)/float2(frame.inputSize);
        float2 width = jittered ? min(ratio,cameraPan ? 2.5 : 2.2) : float2(1.2);
        float2 phase = d*width;
        support = jittered ? max(cameraPan ? .035 : .07,exp2(-3.6*dot(phase,phase))) : 1;
        bool resolveEdge = !valid || reactive>.35 || contrast>(fast ? .5 : .19);
        if (resolveEdge || frame.preset==2) {
            float3 num = c;
            float den = 1;
            // Divide through by the center weight. The nearest tap has the
            // highest mass, so every exponent is nonpositive.
            [unroll] for (int j=-1; j<=1; ++j)
            [unroll] for (int i=-1; i<=1; ++i) {
                if (i==0 && j==0) continue;
                int2 q = base+int2(i,j);
                float3 s = tap(q);
                float sz = depth.Load(int3(limit(q),0));
                float dz = (sz-z)/max(2e-6,.04*(1-z));
                float affinity = rcp(1+dz*dz);
                // A jittered edge can switch between two surfaces. Require
                // the old surface to still be visible inside this footprint.
                if ((staticAA || (canRecover && ((sz==1)==(oldZ==1)))) &&
                    abs(sz-checkZ)<max(2e-6,.025*(1-checkZ)))
                    alternateCoverage = true;
                float2 k = float2(i,j)*width;
                float mass = exp2(-3.6*dot(k,k-2*phase))*affinity;
                num += mass*s;
                den += mass;
                edge = max(edge,1-affinity);
                lo = min(lo,s); hi = max(hi,s);
            }
            float3 fit = num/den;
            // Fall back to a broader spatial footprint on newly revealed
            // surfaces where no subpixel history yet exists.
            valid = valid || alternateCoverage;
            float fitWeight = jittered && valid ? .82 : .27;
            estimate = lerp(estimate,fit,max(fitWeight,(valid ? .9 : .30)*edge));
            if (cameraPan && !valid) estimate = lerp(estimate,bilinear,.85);
            support = min(1,support*den);
        } else if (jittered) {
            estimate = lerp(estimate,c,.66);
        }
    }

    float oldMass = 0;
    float3 previous = estimate;
    if (valid) {
        float4 h;
        // Repeated bilinear lookups blur windows and thin geometry during
        // subpixel pans. Reuse the five-tap cubic filter on validated edges.
        if (staticAA) h = history.Load(int3(pixel,0));
        else if (!cameraPan && edge>.8 && velocity>.1) h = history.SampleLevel(linearClamp,oldUV,0);
        else if ((!fast || cameraPan) && velocity>.05) h = cubicHistory(oldUV);
        else h = history.SampleLevel(linearClamp,oldUV,0);

        // Relax the neighborhood envelope for low-confidence samples from
        // the stochastic light estimator. A bright change on a glossy or
        // translucent surface should instead respond in the current frame.
        float y = luma(estimate);
        float local = .02+y;
        float sigma = abs(luma(c-average));
        float range = luma(hi-lo);
        float margin = (.055+.13*noise)*local + min(.25*range,.5*sigma)*noise;
        float disagreement = max(0,abs(luma(h.rgb)-y)-.48*range)/(.04+y+luma(h.rgb));
        float robust = rcp(1+(36-26*noise)*disagreement*disagreement);
        previous = clamp(h.rgb,max(0,lo-margin),hi+margin);
        float cap = (native ? 10 : (fast ? 7 : 9)) + 6*noise;
        if (cameraPan) {
            // Denser inputs can retain more evidence before resampling
            // starts to erase detail. Alternate coverage is less reliable.
            cap = (native ? 6.0 : frame.preset==2 ? 4.8 : fast ? 2.5 : 3.4)+noise*4;
            previous = lerp(previous,h.rgb,.4*noise);
            robust = lerp(robust,1,.6*noise);
            if (alternateCoverage) cap = min(cap,2.1);
        }
        if (staticAA) {
            // Accumulate actual subpixel coverage. In a fixed shot an edge
            // pixel should not pulse when the sample alternates front/back.
            float trust = max(edge,noise);
            if (denoised) {
                // A steady diffuse surface can remain grainy even when its
                // current-frame neighborhood happens to agree. Retain its
                // converged value through short runs of correlated samples.
                float steady = (1-reactive)*(.92+.08*noise);
                trust = max(trust,steady);
                cap += 16*steady;
            }
            cap += 10*trust;
            robust = lerp(robust,1,.95*trust);
            float retention = denoised ? lerp(.90,.80,reactive) : .80;
            previous = lerp(previous,h.rgb,retention*trust);
        }
        cap /= 1 + .035*velocity;
        float change = saturate(reactive*(.2+min(1,velocity*.12)+disagreement*3));
        if (staticAA) change *= .12;
        if (cameraPan) change *= .55;
        oldMass = min(h.a,cap)*robust*(1-.92*change);
        // Exposure variance can be much greater than the diffuse signal.
        // Limit a single noisy outlier using the reprojected and spatial
        // estimates together, preserving emissive/glossy surfaces.
        float peak = max(luma(previous),luma(average));
        float excess = max(0,y-(.035+3*peak));
        float attenuation = (1-reactive)*noise*saturate(excess/max(y,.001));
        if (cameraPan || (denoised && staticAA)) {
            // Reject isolated flashes even when the material's reported
            // noise is low. Fully reactive emitters bypass attenuation.
            float spike = saturate((y-.012-1.5*peak)/max(y,.001));
            attenuation = max(attenuation,(1-reactive)*spike*(.45+.55*noise));
        }
        estimate *= 1-attenuation;
    }
    float mass = oldMass+support;
    float3 result = lerp(estimate,previous,oldMass/mass);
    nextHistory[pixel] = float4(result,mass);
    nextDepth[pixel] = z;
    outputColor[pixel] = float4(pow(result/(1+result),1.0/2.2),1);
}
