// postfx.dll: the full-screen vertex shader (vertex_fullscreen, from postfx_common.hlsli) and a plain copy, used
// when the image is copied into an output that needs sRGB encoding.
#include "postfx_common.hlsli"

#ifdef ZIGZAG_FRAGMENT
float4 fragment_copy(PostVertexOut_t input) : SV_Target0 {
    return postOutput(sampleInput(input.uv));
}
#endif
