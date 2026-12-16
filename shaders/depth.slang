#include "scene.slang"
// Match opaque coverage before expensive lighting. Glass uses its own pass.
[shader("fragment")]
void fsDepth(ShadowVarying a) {
    if (parameter(a.material,13)>0 && parameter(a.material,5)<1) discard;
    if (!hasCoverage(a.material,a.uv,a.clip.xy)) discard;
}
