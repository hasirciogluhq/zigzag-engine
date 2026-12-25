// render.dll: the depth of a view's opaque scene as linear view depth in an R32F target, for materials that ask for it
// (MaterialRenderState_t::sceneDepth). A full-screen pass, because a texture cannot be depth target and sampled in one
// pass and a copy between a depth and a colour format is not something every device does.
//
// fragment t0  the view's depth target (0..1), point sampling
//          b0  SceneDepth_t: the four projection values that matter for depth

struct DepthOut_t {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

#ifdef ZIGZAG_VERTEX
DepthOut_t vertex_main(uint id : SV_VertexID) {
    float2 p = float2(float((id << 1) & 2u), float(id & 2u));
    DepthOut_t output;
    output.position = float4(p * 2.0 - 1.0, 0.0, 1.0);
    output.uv = float2(p.x, 1.0 - p.y);
    return output;
}
#endif

#ifdef ZIGZAG_FRAGMENT
Texture2D<float4> deviceDepth : register(t0, space2);
SamplerState deviceDepthSampler : register(s0, space2);

cbuffer SceneDepth_t : register(b0, space3) {
    float4 projection;  // clip.z = x * z + y, clip.w = z * z + w for a view-space z (negative in front of the camera)
};

float4 fragment_main(DepthOut_t input) : SV_Target0 {
    float depth = deviceDepth.SampleLevel(deviceDepthSampler, input.uv, 0.0).r;
    float divisor = depth * projection.z - projection.x;
    // Zero only at the far end of an infinite projection.
    float viewZ = abs(divisor) < 1e-9 ? -1e9 : (projection.y - depth * projection.w) / divisor;
    return float4(-viewZ, 0.0, 0.0, 1.0);
}
#endif
