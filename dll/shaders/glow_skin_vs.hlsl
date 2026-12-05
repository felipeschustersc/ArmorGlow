// Armor glow - vertex shader for meshes skinned on the GPU (GPUAnimation=True).
// The game skins in its own shader (SkinningVertexShader of D3DDrv.dll), so vertices arrive in the
// reference pose. Skinning is redone here with the same bone matrices (copied from the game shader
// constants), then the shell is built like in glow_vs.hlsl. Compiled by tools/mk_shaders.py (vs_3_0).

row_major float4x4 world_view_projection : register(c0);
float4 extrusion : register(c4);              // x = how far the shell is pushed out (clip units)
float4x3 bones[70] : register(c8);            // same type and layout as the game's BoneMatrixArray

struct VsOut
{
    float4 pos    : POSITION;
    float3 normal : TEXCOORD1;   // clip space normal (z = facing the camera)
    float2 uv     : TEXCOORD0;
};

VsOut main(float4 pos : POSITION, float3 normal : NORMAL, float2 uv : TEXCOORD0,
           int4 influences : BLENDINDICES, float4 weights : BLENDWEIGHT)
{
    float3 p = 0, nrm = 0;
    for (int i = 0; i < 4; i++)
    {
        p += weights[i] * mul(pos, bones[influences[i]]);
        nrm += weights[i] * mul(normal, (float3x3)bones[influences[i]]);
    }

    VsOut o;
    float4 clip = mul(float4(p, 1), world_view_projection);
    float3 n = mul(normalize(nrm), (float3x3)world_view_projection);
    o.pos = clip + float4(n.xy * extrusion.x, n.z * 0.1, 0);
    o.normal = n;
    o.uv = uv;
    return o;
}
