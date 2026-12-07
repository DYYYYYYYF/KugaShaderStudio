#version 450

// Compute 学习示例 B：粒子火焰 —— compute 侧
//   binding 0 -> FrameUniform（80 字节：发射器 / 颜色渐变 / 时间速率 / 形状）
//   binding 1 -> SSBO，每粒子 48 字节：positionLife(w=剩余寿命) / velocity / color
//
// 一帧只做「就地更新」：没有第二种 buffer，也没有回读 CPU。
// local_size_x = 256，dispatch 尺寸 = ceil(粒子数 / 256)。
// 与 HLSL 版 particles.comp.hlsl 逐分支等价。

layout(local_size_x = 256, local_size_y = 1, local_size_z = 1) in;

struct Particle
{
    vec4 positionLife;
    vec4 velocity;
    vec4 color;
};

layout(set = 0, binding = 0) uniform FrameBlock
{
    vec4 emitter;   // xyz 发射器, w 发散半径
    vec4 colorHot;  // 根部颜色
    vec4 colorCool; // 尾端颜色
    vec4 timing;    // x dt, y 累计秒, z 上浮速度, w 重力
    vec4 shape;     // x 半径, y 强度, z 粒子数, w 寿命
} frame;

layout(set = 0, binding = 1) buffer ParticleBlock
{
    Particle particles[];
};

// 整数哈希：重生位置只依赖「粒子序号 + 帧号」，同一帧内各粒子互不重复
float hash01(uint value)
{
    uint x = value;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x & 0x00ffffffu) / 16777216.0;
}

void main()
{
    const uint index = gl_GlobalInvocationID.x;
    const uint count = uint(frame.shape.z);

    if (index >= count)
    {
        return;
    }

    Particle particle = particles[index];

    const float deltaSeconds = frame.timing.x;
    const float lifeSpan = max(frame.shape.w, 0.01);

    // 剩余寿命 <= 0 视为死亡：原地重生在发射器附近，速度朝上并带一点横向抖动
    if (particle.positionLife.w <= 0.0)
    {
        const uint frameIndex = uint(frame.timing.y * 60.0);
        const float r0 = hash01(index * 4u + 0u + frameIndex * 131u);
        const float r1 = hash01(index * 4u + 1u + frameIndex * 131u);
        const float r2 = hash01(index * 4u + 2u + frameIndex * 131u);
        const float r3 = hash01(index * 4u + 3u + frameIndex * 131u);

        const float spread = frame.emitter.w;
        particle.positionLife = vec4(
            frame.emitter.x + (r0 - 0.5) * spread,
            frame.emitter.y + r1 * spread * 0.45,
            0.0,
            lifeSpan);
        particle.velocity = vec4(
            (r2 - 0.5) * spread * 0.9,
            frame.timing.z * (0.55 + r3 * 0.70),
            0.0,
            0.0);
    }
    else
    {
        // 速度积分：上浮由初速给出，重力只做轻微收束，避免火焰越飘越散
        particle.velocity.y += frame.timing.w * deltaSeconds;
        particle.positionLife.xyz += particle.velocity.xyz * deltaSeconds;
        particle.positionLife.w -= deltaSeconds;
    }

    // 颜色按「已燃烧比例」在根部高光与尾端暗红之间插值
    const float burned = clamp(1.0 - particle.positionLife.w / lifeSpan, 0.0, 1.0);
    particle.color = vec4(
        mix(frame.colorHot.rgb, frame.colorCool.rgb, burned),
        mix(frame.colorHot.a, frame.colorCool.a, burned) * frame.shape.y * (1.0 - burned * 0.85));

    particles[index] = particle;
}