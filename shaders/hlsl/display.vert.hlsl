// 全屏三角形的 HLSL 版（与 display.vert.glsl 等价）
// 不读顶点缓冲：SV_VertexID 直接映射三角形三个角。

struct DisplayVertexOutput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

static const float2 kPositions[3] =
{
    float2(-1.0, -1.0),
    float2( 3.0, -1.0),
    float2(-1.0,  3.0)
};

DisplayVertexOutput main(uint vertexId : SV_VertexID)
{
    DisplayVertexOutput output;

    const float2 position = kPositions[vertexId];

    output.position = float4(position, 0.0, 1.0);
    output.uv = position * 0.5 + 0.5;
    return output;
}