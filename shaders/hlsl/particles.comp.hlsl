// Compute 学习示例 B：粒子火焰 —— compute 侧（HLSL / dxc 编译为 SPIR-V）
// 与 GLSL 版 particles.comp.glsl 逐分支等价：
//   b0 -> FrameUniform 80 字节（emitter / colorHot / colorCool / timing / shape）
//   u1 -> 每粒子 48 字节（positionLife / velocity / color）
// HLSL 的 StructuredBuffer 在 SPIR-V 里落成 StorageBuffer，binding 由 b0/u1 推出 set=0。

struct Particle
{
    float4 positionLife;
    float4 velocity;
    float4 color;
};

RWStructuredBuffer<Particle> particles : register(u1);

cbuffer FrameBlock : register(b0)
{
    float4 emitter;
    float4 colorHot;
    float4 colorCool;
    float4 timing;
    float4 shape;
};

float Hash01(uint value)
{
    uint x = value;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x & 0x00ffffffu) / 16777216.0;
}

[numthreads(256, 1, 1)]
void main(uint3 dispatchId : SV_DispatchThreadID)
{
    const uint index = dispatchId.x;
    const uint count = uint(shape.z);

    if (index >= count)
    {
        return;
    }

    Particle particle = particles[index];

    const float deltaSeconds = timing.x;
    const float lifeSpan = max(shape.w, 0.01);

    if (particle.positionLife.w <= 0.0)
    {
        const uint frameIndex = uint(timing.y * 60.0);
        const float r0 = Hash01(index * 4u + 0u + frameIndex * 131u);
        const float r1 = Hash01(index * 4u + 1u + frameIndex * 131u);
        const float r2 = Hash01(index * 4u + 2u + frameIndex * 131u);
        const float r3 = Hash01(index * 4u + 3u + frameIndex * 131u);

        const float spread = emitter.w;
        particle.positionLife = float4(
            emitter.x + (r0 - 0.5) * spread,
            emitter.y + r1 * spread * 0.45,
            0.0,
            lifeSpan);
        particle.velocity = float4(
            (r2 - 0.5) * spread * 0.9,
            timing.z * (0.55 + r3 * 0.70),
            0.0,
            0.0);
    }
    else
    {
        particle.velocity.y += timing.w * deltaSeconds;
        particle.positionLife.xyz += particle.velocity.xyz * deltaSeconds;
        particle.positionLife.w -= deltaSeconds;
    }

    const float burned = saturate(1.0 - particle.positionLife.w / lifeSpan);
    particle.color = float4(
        lerp(colorHot.rgb, colorCool.rgb, burned),
        lerp(colorHot.a, colorCool.a, burned) * shape.y * (1.0 - burned * 0.85));

    particles[index] = particle;
}