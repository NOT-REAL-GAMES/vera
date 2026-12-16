// Full coverage grid. Position and instance transform buffers are shared by both paths.
struct Settings { float time; uint split; };
[[vk::push_constant]] ConstantBuffer<Settings> settings;
[[vk::binding(0,0)]] StructuredBuffer<float4> transforms;
[[vk::binding(1,0)]] StructuredBuffer<uint> points;
struct OutVertex {
    float4 p : SV_Position;
    [[vk::location(0)]] float3 color : COLOR0;
    [[vk::location(1)]] nointerpolation uint patchId : TEXCOORD0;
};
OutVertex transformPoint(uint vertex, uint object) {
    uint xy = points[vertex];
    float4 tr = transforms[object];
    float2 cell = float2(xy & 65535, xy >> 16) + tr.xy;
    float2 uv = cell * float2(0.001, 0.002);
    float wave = sin(uv.x*16+settings.time*2)*cos(uv.y*9+settings.time);
    OutVertex v;
    v.p = float4(2*uv-1,0.5+0.23*wave+tr.z,1);
    v.color = float3(0.05+0.55*uv.x,0.2+0.7*uv.y,0.55+0.38*wave);
    v.patchId = object;
    return v;
}
[shader("vertex")]
OutVertex gridVS(uint id : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID) {
    return transformPoint(id, instance);
}
[shader("fragment")]
float4 gridFS(OutVertex v) : SV_Target { return float4(v.color, 1); }
[shader("fragment")]
uint checkFS(OutVertex v, uint primitive : SV_PrimitiveID) : SV_Target {
    return v.patchId * 1000 + primitive;
}
struct PrimData { uint primitive : SV_PrimitiveID; };
// One meshlet covers a 5x10 cell block. Consecutive meshlets share only an edge.
[shader("mesh")]
[outputtopology("triangle")]
[numthreads(32,1,1)]
void gridMS(uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
            out vertices OutVertex verts[66], out indices uint3 tris[100],
            out primitives PrimData attribs[100]) {
    SetMeshOutputCounts(66,100);
    uint split = settings.split;
    uint tile = split!=0 ? group.x/10 : 0;
    uint sub = split!=0 ? group.x%10 : group.x;
    uint columns = split!=0 ? 5 : 200;
    uint stride = columns * 5 + 1;
    uint base = (sub/columns)*10*stride + (sub%columns)*5;
    for(uint i=lane;i<66;i+=32)
        verts[i]=transformPoint(base+(i/6)*stride+i%6,tile);
    for(uint i=lane;i<100;i+=32) {
        uint cell=i/2, a=cell/5*6+cell%5;
        tris[i]=i%2==0?uint3(a,a+1,a+6):uint3(a+6,a+1,a+7);
        attribs[i].primitive = sub*100+i;
    }
}
