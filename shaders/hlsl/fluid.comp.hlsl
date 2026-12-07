// Compute 示例 C：GPU 流体（Stable Fluids）—— HLSL 版，与 fluid.comp.glsl 逐 pass 等价
//
// 编译：dxc -T cs_6_0 -E main -spirv -fspv-target-env=vulkan1.2
// 注意：SPIR-V 下 push constant 必须用 [[vk::push_constant]]，
//       UAV 的 binding 用 [[vk::binding(binding, set)]]，与 GLSL 的 layout(binding=) 对应。

static const int kPassSplat = 0;
static const int kPassAdvectVelocity = 1;
static const int kPassCopyVelocity = 2;
static const int kPassAdvectDye = 3;
static const int kPassCopyDye = 4;
static const int kPassDivergence = 5;
static const int kPassJacobiPressure = 6;
static const int kPassCopyPressure = 7;
static const int kPassGradientSubtract = 8;
static const int kPassClear = 9;

[[vk::binding(0, 0)]] RWTexture2D<float4> gVelocity;
[[vk::binding(1, 0)]] RWTexture2D<float4> gDye;
[[vk::binding(2, 0)]] RWTexture2D<float4> gPressure;
[[vk::binding(3, 0)]] RWTexture2D<float4> gDivergence;
[[vk::binding(4, 0)]] RWTexture2D<float4> gVelocityTmp;
[[vk::binding(5, 0)]] RWTexture2D<float4> gDyeTmp;
[[vk::binding(6, 0)]] RWTexture2D<float4> gPressureTmp;

struct PushConstants
{
    int pass;
    int width;
    int height;
    int iterations;
    float dt;
    float dissipation;
    float viscosity;
    float padding;
    float4 splat;
    float4 splatColor;
};

[[vk::push_constant]] ConstantBuffer<PushConstants> pc;

int2 clampCoord(int2 coord, int2 size)
{
    return clamp(coord, int2(0, 0), size - int2(1, 1));
}

// 手写双线性：UAV 上只能用最近邻读取
float4 sampleBilinear(RWTexture2D<float4> source, float2 uv, int2 size)
{
    float2 pixel = uv * float2(size) - 0.5;
    float2 clamped = clamp(pixel, float2(0.0, 0.0), float2(size) - 1.0);

    int2 base = int2(floor(clamped));
    int2 next = min(base + int2(1, 1), size - int2(1, 1));
    float2 fraction = clamped - float2(base);

    float4 lowerLeft = source[int2(base.x, base.y)];
    float4 lowerRight = source[int2(next.x, base.y)];
    float4 upperLeft = source[int2(base.x, next.y)];
    float4 upperRight = source[int2(next.x, next.y)];

    float4 lower = lerp(lowerLeft, lowerRight, fraction.x);
    float4 upper = lerp(upperLeft, upperRight, fraction.x);
    // 上下两条按 y 插值；这里手动按分量做，lerp 对 float4 也合法
    return lerp(lower, upper, fraction.y);
}

[numthreads(16, 16, 1)]
void main(uint3 dispatchId : SV_DispatchThreadID)
{
    int2 size;
    gVelocity.GetDimensions(size.x, size.y);

    int2 coord = int2(dispatchId.xy);

    if (coord.x >= size.x || coord.y >= size.y)
    {
        return;
    }

    float2 uv = (float2(coord) + float2(0.5, 0.5)) / float2(size);

    if (pc.pass == kPassClear)
    {
        gVelocity[coord] = float4(0.0, 0.0, 0.0, 0.0);
        gDye[coord] = float4(0.0, 0.0, 0.0, 1.0);
        gPressure[coord] = float4(0.0, 0.0, 0.0, 0.0);
        gVelocityTmp[coord] = float4(0.0, 0.0, 0.0, 0.0);
        gDyeTmp[coord] = float4(0.0, 0.0, 0.0, 1.0);
        gPressureTmp[coord] = float4(0.0, 0.0, 0.0, 0.0);
        gDivergence[coord] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassSplat)
    {
        float2 offset = uv - pc.splat.xy;
        offset.x *= float(size.x) / float(size.y);

        float radius = max(pc.splatColor.a, 0.0005);
        float falloff = exp(-dot(offset, offset) / (radius * radius));

        float4 velocity = gVelocity[coord];
        velocity.xy += pc.splat.zw * falloff;
        gVelocity[coord] = float4(velocity.xy, 0.0, 0.0);

        float4 dye = gDye[coord];
        dye.rgb = lerp(dye.rgb, pc.splatColor.rgb, saturate(falloff * 1.2));
        gDye[coord] = float4(dye.rgb, 1.0);
        return;
    }

    if (pc.pass == kPassAdvectVelocity)
    {
        float2 velocity = gVelocity[coord].xy;
        float2 back = uv - velocity * pc.dt;
        float4 advected = sampleBilinear(gVelocity, back, size);
        gVelocityTmp[coord] = float4(advected.xy * 0.999, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassCopyVelocity)
    {
        gVelocity[coord] = float4(gVelocityTmp[coord].xy, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassAdvectDye)
    {
        float2 velocity = gVelocity[coord].xy;
        float2 back = uv - velocity * pc.dt;
        float4 advected = sampleBilinear(gDye, back, size);
        gDyeTmp[coord] = float4(advected.rgb * pc.dissipation, 1.0);
        return;
    }

    if (pc.pass == kPassCopyDye)
    {
        gDye[coord] = float4(gDyeTmp[coord].rgb, 1.0);
        return;
    }

    if (pc.pass == kPassDivergence)
    {
        float left = gVelocity[clampCoord(coord + int2(-1, 0), size)].x;
        float right = gVelocity[clampCoord(coord + int2(1, 0), size)].x;
        float down = gVelocity[clampCoord(coord + int2(0, -1), size)].y;
        float up = gVelocity[clampCoord(coord + int2(0, 1), size)].y;

        float divergence = 0.5 * ((right - left) + (up - down));
        gDivergence[coord] = float4(divergence, 0.0, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassJacobiPressure)
    {
        float left = gPressure[clampCoord(coord + int2(-1, 0), size)].x;
        float right = gPressure[clampCoord(coord + int2(1, 0), size)].x;
        float down = gPressure[clampCoord(coord + int2(0, -1), size)].x;
        float up = gPressure[clampCoord(coord + int2(0, 1), size)].x;
        float divergence = gDivergence[coord].x;

        float pressure = (left + right + down + up - divergence) * 0.25;
        gPressureTmp[coord] = float4(pressure, 0.0, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassCopyPressure)
    {
        gPressure[coord] = float4(gPressureTmp[coord].x, 0.0, 0.0, 0.0);
        return;
    }

    if (pc.pass == kPassGradientSubtract)
    {
        float left = gPressure[clampCoord(coord + int2(-1, 0), size)].x;
        float right = gPressure[clampCoord(coord + int2(1, 0), size)].x;
        float down = gPressure[clampCoord(coord + int2(0, -1), size)].x;
        float up = gPressure[clampCoord(coord + int2(0, 1), size)].x;

        float2 velocity = gVelocity[coord].xy;
        velocity -= 0.5 * float2(right - left, up - down);
        velocity *= 0.9995;
        gVelocity[coord] = float4(velocity, 0.0, 0.0);
        return;
    }
}