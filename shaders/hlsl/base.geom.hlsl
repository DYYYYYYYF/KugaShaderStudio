// HLSL 版透传几何着色器：与 glsl/base.geom.glsl 等价，用于验证几何阶段开关。
// dxc 用 -T gs_6_0 编译，输入输出图元都是三角形。

struct VSOutput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPos : TEXCOORD0;
    [[vk::location(1)]] float3 normal   : TEXCOORD1;
    [[vk::location(2)]] float3 color    : TEXCOORD2;
    [[vk::location(3)]] float2 texcoord : TEXCOORD3;
};

[maxvertexcount(3)]
void main(triangle VSOutput input[3], inout TriangleStream<VSOutput> stream)
{
    [unroll]
    for (int index = 0; index < 3; ++index)
    {
        stream.Append(input[index]);
    }

    stream.RestartStrip();
}