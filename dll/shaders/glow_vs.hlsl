// Armor glow - vertex shader for meshes skinned on the CPU (GPUAnimation=False).
// The armor piece is drawn again as a shell pushed out along the normal in clip space.
// Compiled by tools/mk_shaders.py (vs_3_0).

row_major float4x4 world_view_projection : register(c0);
float4 extrusion : register(c4);   // x = how far the shell is pushed out (clip units)

struct VsOut
{
    float4 pos    : POSITION;
    float3 normal : TEXCOORD1;   // clip space normal (z = facing the camera)
    float2 uv     : TEXCOORD0;
};

VsOut main(float3 pos : POSITION, float3 normal : NORMAL, float2 uv : TEXCOORD0)
{
    VsOut o;
    float4 clip = mul(float4(pos, 1), world_view_projection);
    float3 n = mul(normalize(normal), (float3x3)world_view_projection);
    o.pos = clip + float4(n.xy * extrusion.x, n.z * 0.1, 0);
    o.normal = n;
    o.uv = uv;
    return o;
}
