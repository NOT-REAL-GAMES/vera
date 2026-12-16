// Shared DI and denoiser surface key. Two octahedral normal bytes,
// followed by the material index. No 16-bit arithmetic is required.
uint packDI(float3 n, uint material) {
    n /= abs(n.x)+abs(n.y)+abs(n.z);
    float2 p = n.z >= 0 ? n.xy : (1-abs(n.yx))*float2(n.x<0?-1:1,n.y<0?-1:1);
    uint2 u = uint2(round(saturate(p*.5+.5)*255));
    return u.x | (u.y<<8) | (material<<16);
}
float3 normalDI(uint word) {
    float2 p = float2(word&255u,(word>>8)&255u)*(2.0/255.0)-1;
    float3 n = float3(p,1-abs(p.x)-abs(p.y));
    n.xy += float2(p.x<0?1:-1,p.y<0?1:-1)*saturate(-n.z);
    return normalize(n);
}
