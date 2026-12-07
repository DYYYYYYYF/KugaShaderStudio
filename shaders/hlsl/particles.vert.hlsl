// Compute 示例 B —— graphics 顶点阶段（HLSL）
// 与 GLSL 版 particles.vert.glsl 等价：gl_VertexIndex -> SV_VertexID。
// HLSL 没有 gl_PointSize 内建输出，必须用 SV_PointSize 语义声明（dxc 支持）。

struct Particle
{
    float4 positionLife;
    float4 velocity;
    float4 color;
};

StructuredBuffer<Particle> particles : register(t1);

cbuffer FrameBlock : register(b0)
{
    float4 emitter;
    float4 colorHot;
    float4 colorCool;
    float4 timing;
    float4 shape;
};

struct VertexOut
{
    float4 position : SV_Position;
    float4 color : COLOR0;
    float size : SV_PointSize;
};

VertexOut main(uint vertexId : SV_VertexID)
{
    const Particle particle = particles[vertexId];
    const bool alive = particle.positionLife.w > 0.0;

    VertexOut output;
    output.position = alive ? float4(particle.positionLife.xy, 0.0, 1.0) : float4(2.0, 2.0, 2.0, 1.0);
    output.color = alive ? particle.color : float4(0.0, 0.0, 0.0, 0.0);
    output.size = alive ? max(shape.x, 1.0) : 0.0;
    return output;
}