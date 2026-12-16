// One functional dispatch. Reuse the actual scene functions for both
// visibility paths, rather than a second approximation of the shader.
#define VERA_RT 1
#define VERA_PROBE 0
#define VERA_REFRACTION 0
#define VERA_VIRTUAL_SHADOWS 1
#define VERA_SHADOW_MAP 0
struct TestCamera {
    float4 eyeTime;
    uint4 controls;
    float4 rates;
    float4 extras;
};
static const TestCamera camera = {
    float4(0), uint4(15,0,256,256), float4(.25,.25,.0625,.0625), float4(0)
};
#include "openpbr.slang"
#include "lighting.slang"
[[vk::binding(12,0)]] RWStructuredBuffer<float4> observations;

[shader("compute")]
[numthreads(1,1,1)]
void checkLighting() {
    float3 up=float3(0,1,0);
    float3 center=float3(4,0,0);
    Light light = {up,3.0,float3(1),1};
    float blocked = localShadow(light,center,up);
    light.direction = normalize(float3(-1,1,0));
    light.distance = sqrt(18.0);
    float visible = localShadow(light,center+float3(3,0,0),up);
    Hit hit = traceScene(center,up,3.0,true,1);
    Hit miss = traceScene(center+float3(3,0,0),light.direction,light.distance,true,1);
    observations[0]=float4(blocked,visible,hit.distance,miss.distance);

    Surface s=surface(0,float4(1),up,float3(1,0,0),up);
    observations[1]=float4(transmittance(s,0.5),s.transmission_depth);
    observations[2]=float4(transmittance(s,1),s.geometry_opacity);
    float4 samples=0;
    for(uint j=0;j<16;j++) {
        uint2 pixel=uint2(j%4,j/4);
        [unroll] for(uint e=0;e<4;e++) {
            if(schedule(pixel,e,e<2?2:4))samples[e]+=1.0;
        }
    }
    observations[3]=samples;
    observations[4]=float4(direct(s,up,up),reflectance(s.specular_ior));
    float3 exitNormal;
    float thickness=glassBoundary(0,center,up,exitNormal);
    observations[5]=float4(exitNormal,thickness);
    // Each material after the reference changes just one active OpenPBR
    // parameter. Preserve viewing direction, lamp selection and ray schedule.
    float3 eye = normalize(float3(0.47,-0.53,0.75));
    [loop] for (uint i=0;i<42;++i) {
        Surface sample = surface(i+1,float4(1),float3(0,0,1),float3(1,0,0),eye);
        float3 color = illuminate(sample,float3(8,1,2),eye,uint2(2,1),777);
        observations[i+6]=float4(color,sample.geometry_opacity);
    }
    float3 left = float3(19.75,0,0.125);
    float3 right = float3(20.25,0,0.125);
    Hit hole = traceScene(left,up,3.0,false,1);
    Hit leaf = traceScene(right,up,3.0,false,1);
    observations[48] = float4(hole.distance,hole.primitive,leaf.distance,leaf.primitive);
    observations[49] = float4(traceScene(left,up,1.5,true,1).distance,
                              traceScene(right,up,1.5,true,1).distance,
                              traceScene((left+right)*0.5,up,1.5,true,1).distance,
                              glassBoundary(43,right+up*2.5,-up,exitNormal));
}
