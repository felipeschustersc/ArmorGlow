// Armor glow - pixel shader.
// Color: min_color -> max_color by (silhouette edge x animated noise wave), added to the frame.
// Mask: the alpha the piece itself has in its normal draw, rebuilt here from the texture stages
// (D3DTSS_ALPHAOP/ARG) the game used, so the glow follows cutouts and transparency.
// Compiled by tools/mk_shaders.py (ps_3_0).

float4 min_color   : register(c0);
float4 max_color   : register(c1);
float4 custom_edge : register(c2);   // 1/peak, peak, cut, 1/(1-cut)
float4 noise_param : register(c3);   // 1/scale, time*speed, time*speedZ
float4 tuning      : register(c4);   // intensity, actor alpha, stage count
float4 alpha_steps[8] : register(c5);   // op, arg1, arg2, result (codes: see glow.c)
float4 alpha_args[8]  : register(c13);  // factor (TEXTUREFACTOR), arg0, constant
float4 alpha_uv[16]   : register(c21);  // 2 rows per stage (texture transform)
float4 alpha_cut      : register(c37);  // ref, function (D3DCMP_*)

sampler2D native0 : register(s0);
sampler2D native1 : register(s1);
sampler2D native2 : register(s2);
sampler2D native3 : register(s3);
sampler2D native4 : register(s4);
sampler2D native5 : register(s5);
sampler2D native6 : register(s6);
sampler2D native7 : register(s7);

// ---------------------------------------------------------------------------------------------
// 3D simplex noise by Ian McEwan / Ashima Arts (webgl-noise, MIT license).
// The final sum is dot(m^4, 0.6 - dot(p, x)) instead of dot(m^4, dot(p, x)).
float3 mod289(float3 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
float4 mod289(float4 x) { return x - floor(x * (1.0 / 289.0)) * 289.0; }
float4 permute(float4 x) { return mod289(((x * 34.0) + 1.0) * x); }
float4 taylorInvSqrt(float4 r) { return 1.79284291400159 - 0.85373472095314 * r; }

float snoise(float3 v)
{
    const float2 C = float2(1.0 / 6.0, 1.0 / 3.0);
    const float4 D = float4(0.0, 0.5, 1.0, 2.0);

    float3 i  = floor(v + dot(v, C.yyy));
    float3 x0 = v - i + dot(i, C.xxx);

    float3 g = step(x0.yzx, x0.xyz);
    float3 l = 1.0 - g;
    float3 i1 = min(g.xyz, l.zxy);
    float3 i2 = max(g.xyz, l.zxy);

    float3 x1 = x0 - i1 + C.xxx;
    float3 x2 = x0 - i2 + C.yyy;
    float3 x3 = x0 - D.yyy;

    i = mod289(i);
    float4 p = permute(permute(permute(
                 i.z + float4(0.0, i1.z, i2.z, 1.0))
               + i.y + float4(0.0, i1.y, i2.y, 1.0))
               + i.x + float4(0.0, i1.x, i2.x, 1.0));

    float n_ = 0.142857142857;
    float3 ns = n_ * D.wyz - D.xzx;

    float4 j = p - 49.0 * floor(p * ns.z * ns.z);
    float4 x_ = floor(j * ns.z);
    float4 y_ = floor(j - 7.0 * x_);

    float4 x = x_ * ns.x + ns.yyyy;
    float4 y = y_ * ns.x + ns.yyyy;
    float4 h = 1.0 - abs(x) - abs(y);

    float4 b0 = float4(x.xy, y.xy);
    float4 b1 = float4(x.zw, y.zw);
    float4 s0 = floor(b0) * 2.0 + 1.0;
    float4 s1 = floor(b1) * 2.0 + 1.0;
    float4 sh = -step(h, 0.0);

    float4 a0 = b0.xzyw + s0.xzyw * sh.xxyy;
    float4 a1 = b1.xzyw + s1.xzyw * sh.zzww;

    float3 p0 = float3(a0.xy, h.x);
    float3 p1 = float3(a0.zw, h.y);
    float3 p2 = float3(a1.xy, h.z);
    float3 p3 = float3(a1.zw, h.w);

    float4 norm = taylorInvSqrt(float4(dot(p0, p0), dot(p1, p1), dot(p2, p2), dot(p3, p3)));
    p0 *= norm.x;
    p1 *= norm.y;
    p2 *= norm.z;
    p3 *= norm.w;

    float4 m = max(0.6 - float4(dot(x0, x0), dot(x1, x1), dot(x2, x2), dot(x3, x3)), 0.0);
    m = m * m;
    return 42.0 * dot(m * m, 0.6 - float4(dot(p0, x0), dot(p1, x1), dot(p2, x2), dot(p3, x3)));
}

// ---------------------------------------------------------------------------------------------
// Texture stages (alpha channel only). Argument code = (D3DTA_* & 0xF) + 1, negative =
// D3DTA_COMPLEMENT: 1 diffuse (taken as 1), 2 current, 3 texture, 4 tfactor, 6 temp, 7 constant.

float ArgValue(float code, float current, float temp, float tex, float4 args)
{
    float c = abs(code);
    float v = 1.0;
    if (c == 2) v = current;
    else if (c == 3) v = tex;
    else if (c == 4) v = args.x;
    else if (c == 6) v = temp;
    else if (c == 7) v = args.z;
    return code < 0 ? 1.0 - v : v;
}

bool UsesTexture(float4 st, float4 args)
{
    float op = st.x;
    bool a1 = abs(st.y) == 3 && op != 3;    // SELECTARG2 ignores arg1
    bool a2 = abs(st.z) == 3 && op != 2;    // SELECTARG1 ignores arg2
    bool a0 = abs(args.y) == 3 && (op == 25 || op == 26);
    return a1 || a2 || a0 || op == 13 || op == 15;
}

float SampleAlpha(int i, float2 uv, float2 dx, float2 dy)
{
    if (i == 0) return tex2Dgrad(native0, uv, dx, dy).a;
    if (i == 1) return tex2Dgrad(native1, uv, dx, dy).a;
    if (i == 2) return tex2Dgrad(native2, uv, dx, dy).a;
    if (i == 3) return tex2Dgrad(native3, uv, dx, dy).a;
    if (i == 4) return tex2Dgrad(native4, uv, dx, dy).a;
    if (i == 5) return tex2Dgrad(native5, uv, dx, dy).a;
    if (i == 6) return tex2Dgrad(native6, uv, dx, dy).a;
    return tex2Dgrad(native7, uv, dx, dy).a;
}

bool AlphaPass(float func, float a, float ref)
{
    if (func == 1) return false;        // NEVER
    if (func == 2) return a < ref;      // LESS
    if (func == 3) return a == ref;     // EQUAL
    if (func == 4) return a <= ref;     // LESSEQUAL
    if (func == 5) return a > ref;      // GREATER
    if (func == 6) return a != ref;     // NOTEQUAL
    if (func == 7) return a >= ref;     // GREATEREQUAL
    return true;                        // ALWAYS
}

float4 main(float3 normal : TEXCOORD1, float2 uv : TEXCOORD0) : COLOR
{
    // edge: 0 facing the camera, 1 at the peak (silhouette), falling after it
    float x = 1.0 + normal.z;
    float edge = x <= custom_edge.y ? x * custom_edge.x : 2.0 - x * custom_edge.x;
    if (custom_edge.z > 0) edge = (edge - custom_edge.z) * custom_edge.w;

    // noise wave moving over the piece
    float2 s = sin(uv);
    float n = (snoise(float3(s * noise_param.x + noise_param.y, noise_param.z)) + 1.0) * 0.5;
    float wave = abs(cos(abs(n) + s.x + s.y));
    float t = 2.0 * wave * edge;

    // native alpha of the piece
    float current = 1.0, temp = 0.0;
    float2 dx = ddx(uv), dy = ddy(uv);
    float3 uv1 = float3(uv, 1.0);
    [loop] for (int i = 0; i < 8; i++)
    {
        if (i >= tuning.z) break;
        float4 st = alpha_steps[i];
        if (st.x == 0) continue;
        float4 args = alpha_args[i];

        float tex = 1.0;
        if (UsesTexture(st, args))
        {
            float4 ru = alpha_uv[i * 2], rv = alpha_uv[i * 2 + 1];
            float2 tuv = float2(dot(uv1, ru.xyw), dot(uv1, rv.xyw));
            float2 tdx = float2(dot(dx, ru.xy), dot(dx, rv.xy));
            float2 tdy = float2(dot(dy, ru.xy), dot(dy, rv.xy));
            tex = SampleAlpha(i, tuv, tdx, tdy);
        }

        float a1 = ArgValue(st.y, current, temp, tex, args);
        float a2 = ArgValue(st.z, current, temp, tex, args);
        float r;
        float op = st.x;
        if (op == 2) r = a1;                                   // SELECTARG1
        else if (op == 3) r = a2;                              // SELECTARG2
        else if (op == 4) r = a1 * a2;                         // MODULATE
        else if (op == 5) r = 2 * a1 * a2;                     // MODULATE2X
        else if (op == 6) r = 4 * a1 * a2;                     // MODULATE4X
        else if (op == 7) r = a1 + a2;                         // ADD
        else if (op == 8) r = a1 + a2 - 0.5;                   // ADDSIGNED
        else if (op == 9) r = 2 * (a1 + a2 - 0.5);             // ADDSIGNED2X
        else if (op == 10) r = a1 - a2;                        // SUBTRACT
        else if (op == 11) r = a1 + a2 - a1 * a2;              // ADDSMOOTH
        else if (op == 12) r = a1;                             // BLENDDIFFUSEALPHA (diffuse = 1)
        else if (op == 13) r = lerp(a2, a1, tex);              // BLENDTEXTUREALPHA
        else if (op == 14) r = lerp(a2, a1, args.x);           // BLENDFACTORALPHA
        else if (op == 15) r = a1 + a2 * (1 - tex);            // BLENDTEXTUREALPHAPM
        else if (op == 16) r = lerp(a2, a1, current);          // BLENDCURRENTALPHA
        else
        {
            float a0 = ArgValue(args.y, current, temp, tex, args);
            if (op == 25) r = a1 * a2 + a0;                    // MULTIPLYADD
            else r = lerp(a2, a1, a0);                         // LERP
        }
        r = saturate(r);
        if (st.w == 5) temp = r; else current = r;             // D3DTA_TEMP / CURRENT
    }

    float a = current * tuning.y;
    float mask = AlphaPass(alpha_cut.y, a, alpha_cut.x) ? a : 0.0;

    float4 c = lerp(min_color, max_color, t);
    c.rgb *= c.a;
    c *= mask;
    return float4(clamp(c.rgb, 0.0, 0.5) * tuning.x, c.a);
}
