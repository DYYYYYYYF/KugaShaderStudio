// HLSL 版顶点着色器：与 glsl/base.vert.glsl 完全等价，push_constant 同样 128 字节。
// dxc 用 -T vs_6_0 编译，输出 SPIR-V 由 Vulkan 直接消费。

struct PushConstants
{
    float4x4 mvp;   // offset 0
    float4x4 model; // offset 64
};

struct VSInput
{
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal   : NORMAL;
    [[vk::location(2)]] float3 color    : COLOR;
    [[vk::location(3)]] float2 texcoord : TEXCOORD;
};

struct VSOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPos : TEXCOORD0;
    [[vk::location(1)]] float3 normal   : TEXCOORD1;
    [[vk::location(2)]] float3 color    : TEXCOORD2;
    [[vk::location(3)]] float2 texcoord : TEXCOORD3;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> pc;

VSOutput main(VSInput input)
{
    VSOutput output;

    const float4 world = mul(pc.model, float4(input.position, 1.0));

    output.position = mul(pc.mvp, float4(input.position, 1.0));
    output.worldPos = world.xyz;
    output.normal = mul((float3x3)pc.model, input.normal);
    output.color = input.color;
    output.texcoord = input.texcoord;

    return output;
}