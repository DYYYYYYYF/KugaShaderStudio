#version 450

// Compute 示例 B —— graphics 侧的顶点阶段
// 顶点不来自 vertex buffer，而是直接读 compute 刚写完的 SSBO：
//   gl_VertexIndex 就是粒子序号，所以 vkCmdDraw(count, 1, 0, 0) 足够。
// 位置已经是 NDC 正方形（[-1,1]），省掉相机矩阵，便于观察 compute 本身。

struct Particle
{
    vec4 positionLife;
    vec4 velocity;
    vec4 color;
};

layout(set = 0, binding = 0) uniform FrameBlock
{
    vec4 emitter;
    vec4 colorHot;
    vec4 colorCool;
    vec4 timing;
    vec4 shape;
} frame;

layout(set = 0, binding = 1) readonly buffer ParticleBlock
{
    Particle particles[];
};

layout(location = 0) out vec4 vColor;

void main()
{
    const Particle particle = particles[gl_VertexIndex];

    // 寿命 <= 0 的粒子仍然参与 draw（省一次 CPU 压缩），但直接丢弃到裁剪区外
    const bool alive = particle.positionLife.w > 0.0;

    gl_Position = alive ? vec4(particle.positionLife.xy, 0.0, 1.0) : vec4(2.0, 2.0, 2.0, 1.0);
    gl_PointSize = alive ? max(frame.shape.x, 1.0) : 0.0;
    vColor = alive ? particle.color : vec4(0.0);
}