// Minimal material for the example. All transforms are column-major.
cbuffer Scene : register(b0) { float4x4 ViewProjection; float4x4 LightProjection; }
cbuffer Material : register(b1) { float4 Tint; }
cbuffer Lighting : register(b2) { float4 Sun; } // direction toward light, ambient
#ifdef __spirv__
#define LOC(i) [[vk::location(i)]]
#else
#define LOC(i)
#endif
struct Vertex {
    LOC(0) float3 p : POSITION;
    LOC(1) float3 n : NORMAL;
    LOC(2) float4 color : COLOR;
    LOC(3) float2 surface : TEXCOORD;
};
struct Instance {
    LOC(4) float4 offsetScale : PLACEMENT0;
    LOC(5) float4 tint : PLACEMENT1;
};
struct Fragment {
    float4 p : SV_Position;
    float4 color : COLOR;
    float3 n : NORMAL;
    float4 light : TEXCOORD;
};
Vertex place(Vertex v, Instance a) {
    v.p = v.p * a.offsetScale.w + a.offsetScale.xyz;
    v.color *= a.tint;
    return v;
}
float4 ShadowVS(Vertex v) : SV_Position { return mul(LightProjection, float4(v.p,1)); }
float4 PropLightVS(Vertex v, Instance a) : SV_Position { return ShadowVS(place(v,a)); }
Fragment WorldVS(Vertex v) {
    Fragment f;
    f.p = mul(ViewProjection,float4(v.p,1));
    f.light = ShadowVS(v);
    f.color = v.color;
    f.n = v.n;
    return f;
}
Fragment PropVS(Vertex v, Instance a) { return WorldVS(place(v,a)); }
Texture2D<float> Shadow : register(t0);
SamplerComparisonState Compare : register(s0);
float4 WorldPS(Fragment f) : SV_Target {
    float3 q = f.light.xyz / f.light.w;
    float2 uv = q.xy * float2(.5,-.5) + .5;
    float visible = Shadow.SampleCmpLevelZero(Compare,uv,q.z-.0005);
    float diffuse = saturate(dot(normalize(f.n), Sun.xyz));
    return f.color * Tint * float4(lerp(Sun.w,1,visible*diffuse).xxx,1);
}
struct DepthOutput { float z : SV_Target0; float2 motion : SV_Target1; float mask : SV_Target2; };
DepthOutput DepthPS(Fragment f) {
    DepthOutput d = (DepthOutput)0;
    d.z = f.p.z;
    return d;
}
float4 ParticlePS(Fragment f) : SV_Target { return f.color * Tint; }

struct Overlay { float4 Clip:SV_Position; float2 UV:TEXCOORD; };
Overlay HudVS(uint id:SV_VertexID) {
    Overlay o;
    o.UV=float2((id<<1)&2,id&2);
    o.Clip=float4(o.UV*float2(2,-2)+float2(-1,1),0,1);
    return o;
}
SamplerState Linear : register(s1);
Texture2D<float4> Hud : register(t1);
Texture2D<float4> Radiance : register(t3);
float4 HudPS(Overlay o):SV_Target { return Hud.Sample(Linear,o.UV); }
float4 PreparePS(Overlay o):SV_Target { return Radiance.Sample(Linear,o.UV); }
float4 FinishPS(Overlay o):SV_Target {
    float3 rgb = Radiance.Sample(Linear,o.UV).rgb;
    return float4(pow(saturate(rgb),1.0/2.2),1);
}
