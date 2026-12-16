// Live MaterialX expressions. A zero block bypasses all instruction reads.
// Each block starts with a length followed by packed 16-byte instructions.
void evaluateGraph(uint id, inout Surface s, float3 view) {
    uint block = uint(max(0.0,parameter(id,71)));
    if (block == 0) return;
    uint start = (block - 1u) * 256u;
    uint count = min(16u,texels[start]);
    float3 values[16];
    [unroll] for(uint r=0; r<16; ++r) values[r] = float3(0);
    [loop] for(uint k=0; k<count; ++k) {
        uint pc = start+1+k*4;
        uint op = texels[pc];
        uint3 words = uint3(texels[pc+1],texels[pc+2],texels[pc+3]);
        float3 result = 0.0;
        if (op == 0) result = asfloat(words);
        else if (op == 1) result = camera.eyeTime.w;
        else if (op == 2) result = float(camera.controls.y);
        else if (op == 3) result = abs(dot(view,s.geometry_normal));
        else if (op == 17) result = view;
        else {
            float3 a = values[words.x & 15u], b = values[words.y & 15u], c = values[words.z & 15u];
            switch(op) {
                case 4: result=a+b; break;
                case 5: result=a-b; break;
                case 6: result=a*b; break;
                case 7: result=a*sign(b)/max(abs(b),1e-8); break;
                case 8: result=min(a,b); break;
                case 9: result=max(a,b); break;
                case 10: result=pow(max(a,0.0),b); break;
                case 11: result=sin(a); break;
                case 12: result=cos(a); break;
                case 13: result=abs(a); break;
                case 14: result=floor(a); break;
                case 15: result=frac(a); break;
                case 16: result=safeNormal(a,0.0); break;
                case 18: result=lerp(a,b,c); break;
                case 19: result=clamp(a,b,c); break;
                case 32: s.base_weight=saturate(a.x); break;
                case 33: s.base_color=max(0.0,a); break;
                case 38: s.specular_weight=saturate(a.x); break;
                case 42: s.specular_roughness=saturate(a.x); break;
                case 65: s.fuzz_weight=saturate(a.x); break;
                case 70: s.coat_weight=saturate(a.x); break;
                case 81: s.emission_luminance=max(0.0,a.x); break;
                case 82: s.emission_color=max(0.0,a); break;
            }
        }
        values[k]=result;
    }
}
