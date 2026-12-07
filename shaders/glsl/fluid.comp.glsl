// Compute 示例 C：GPU 流体（Stable Fluids）
//
// 一个着色器装下全部算子，靠 push_constant.pass 切换。这样只建一条 compute 管线，
// 热更新也只需要重编 fluid.comp.glsl 一个文件。
//
// 单位约定：速度存的是「归一化 uv / 秒」，位移 = 速度 * dt，全程不涉及像素，
// 换网格尺寸（256 / 512 / 1024）时算子不需要改。

#version 450

layout(local_size_x = 16, local_size_y = 16) in;

layout(rgba32f, binding = 0) uniform image2D imgVelocity;
layout(rgba32f, binding = 1) uniform image2D imgDye;
layout(rgba32f, binding = 2) uniform image2D imgPressure;
layout(rgba32f, binding = 3) uniform image2D imgDivergence;
layout(rgba32f, binding = 4) uniform image2D imgVelocityTmp;
layout(rgba32f, binding = 5) uniform image2D imgDyeTmp;
layout(rgba32f, binding = 6) uniform image2D imgPressureTmp;

layout(push_constant) uniform PushConstants
{
    int pass;
    int width;
    int height;
    int iterations;
    float dt;
    float dissipation;
    float viscosity;
    float padding;
    vec4 splat;        // xy 注入位置（uv），zw 速度增量
    vec4 splatColor;   // rgb 染料颜色，a 注入半径（uv）
} pc;

const int kPassSplat = 0;
const int kPassAdvectVelocity = 1;
const int kPassCopyVelocity = 2;
const int kPassAdvectDye = 3;
const int kPassCopyDye = 4;
const int kPassDivergence = 5;
const int kPassJacobiPressure = 6;
const int kPassCopyPressure = 7;
const int kPassGradientSubtract = 8;
const int kPassClear = 9;

ivec2 clampCoord(ivec2 coord, ivec2 size)
{
    return clamp(coord, ivec2(0), size - ivec2(1));
}

// 手写双线性：compute 侧没有 sampler，imageLoad 本身是最近邻。
// GLSL 不允许把带 format 限定的 image 当函数参数（会报 image formats must match），
// 所以每个场各写一份内联采样，只复用公共的坐标计算。
vec4 bilinearCoord(ivec2 base, ivec2 next, vec2 fraction,
                   vec4 lowerLeft, vec4 lowerRight, vec4 upperLeft, vec4 upperRight)
{
    vec4 lower = mix(lowerLeft, lowerRight, fraction.x);
    vec4 upper = mix(upperLeft, upperRight, fraction.x);
    return mix(lower, upper, fraction.y);
}

void bilinearSetuple(vec2 uv, ivec2 size, out ivec2 base, out ivec2 next, out vec2 fraction)
{
    vec2 pixel = uv * vec2(size) - vec2(0.5);
    vec2 clamped = clamp(pixel, vec2(0.0), vec2(size) - vec2(1.0));

    base = ivec2(floor(clamped));
    next = min(base + ivec2(1), size - ivec2(1));
    fraction = clamped - vec2(base);
}

vec4 sampleVelocityBilinear(vec2 uv, ivec2 size)
{
    ivec2 base;
    ivec2 next;
    vec2 fraction;
    bilinearSetuple(uv, size, base, next, fraction);

    return bilinearCoord(base, next, fraction,
                         imageLoad(imgVelocity, ivec2(base.x, base.y)),
                         imageLoad(imgVelocity, ivec2(next.x, base.y)),
                         imageLoad(imgVelocity, ivec2(base.x, next.y)),
                         imageLoad(imgVelocity, ivec2(next.x, next.y)));
}

vec4 sampleDyeBilinear(vec2 uv, ivec2 size)
{
    ivec2 base;
    ivec2 next;
    vec2 fraction;
    bilinearSetuple(uv, size, base, next, fraction);

    return bilinearCoord(base, next, fraction,
                         imageLoad(imgDye, ivec2(base.x, base.y)),
                         imageLoad(imgDye, ivec2(next.x, base.y)),
                         imageLoad(imgDye, ivec2(base.x, next.y)),
                         imageLoad(imgDye, ivec2(next.x, next.y)));
}

void main()
{
    ivec2 size = imageSize(imgVelocity);
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);

    if (coord.x >= size.x || coord.y >= size.y)
    {
        return;
    }

    vec2 uv = (vec2(coord) + vec2(0.5)) / vec2(size);

    if (pc.pass == kPassClear)
    {
        imageStore(imgVelocity, coord, vec4(0.0));
        imageStore(imgDye, coord, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(imgPressure, coord, vec4(0.0));
        imageStore(imgVelocityTmp, coord, vec4(0.0));
        imageStore(imgDyeTmp, coord, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(imgPressureTmp, coord, vec4(0.0));
        imageStore(imgDivergence, coord, vec4(0.0));
        return;
    }

    if (pc.pass == kPassSplat)
    {
        // 椭圆距离：按宽高比拉回，注入形状才是圆的
        vec2 offset = uv - pc.splat.xy;
        offset.x *= float(size.x) / float(size.y);

        float radius = max(pc.splatColor.a, 0.0005);
        float falloff = exp(-dot(offset, offset) / (radius * radius));

        vec4 velocity = imageLoad(imgVelocity, coord);
        velocity.xy += pc.splat.zw * falloff;
        imageStore(imgVelocity, coord, vec4(velocity.xy, 0.0, 0.0));

        vec4 dye = imageLoad(imgDye, coord);
        dye.rgb = mix(dye.rgb, pc.splatColor.rgb, clamp(falloff * 1.2, 0.0, 1.0));
        imageStore(imgDye, coord, vec4(dye.rgb, 1.0));
        return;
    }

    if (pc.pass == kPassAdvectVelocity)
    {
        vec2 velocity = imageLoad(imgVelocity, coord).xy;
        vec2 back = uv - velocity * pc.dt;
        vec4 advected = sampleVelocityBilinear( back, size);
        imageStore(imgVelocityTmp, coord, vec4(advected.xy * 0.999, 0.0, 0.0));
        return;
    }

    if (pc.pass == kPassCopyVelocity)
    {
        imageStore(imgVelocity, coord, vec4(imageLoad(imgVelocityTmp, coord).xy, 0.0, 0.0));
        return;
    }

    if (pc.pass == kPassAdvectDye)
    {
        vec2 velocity = imageLoad(imgVelocity, coord).xy;
        vec2 back = uv - velocity * pc.dt;
        vec4 advected = sampleDyeBilinear( back, size);
        imageStore(imgDyeTmp, coord, vec4(advected.rgb * pc.dissipation, 1.0));
        return;
    }

    if (pc.pass == kPassCopyDye)
    {
        imageStore(imgDye, coord, vec4(imageLoad(imgDyeTmp, coord).rgb, 1.0));
        return;
    }

    if (pc.pass == kPassDivergence)
    {
        float left = imageLoad(imgVelocity, clampCoord(coord + ivec2(-1, 0), size)).x;
        float right = imageLoad(imgVelocity, clampCoord(coord + ivec2(1, 0), size)).x;
        float down = imageLoad(imgVelocity, clampCoord(coord + ivec2(0, -1), size)).y;
        float up = imageLoad(imgVelocity, clampCoord(coord + ivec2(0, 1), size)).y;

        float divergence = 0.5 * ((right - left) + (up - down));
        imageStore(imgDivergence, coord, vec4(divergence, 0.0, 0.0, 0.0));
        return;
    }

    if (pc.pass == kPassJacobiPressure)
    {
        float left = imageLoad(imgPressure, clampCoord(coord + ivec2(-1, 0), size)).x;
        float right = imageLoad(imgPressure, clampCoord(coord + ivec2(1, 0), size)).x;
        float down = imageLoad(imgPressure, clampCoord(coord + ivec2(0, -1), size)).x;
        float up = imageLoad(imgPressure, clampCoord(coord + ivec2(0, 1), size)).x;
        float divergence = imageLoad(imgDivergence, coord).x;

        float pressure = (left + right + down + up - divergence) * 0.25;
        imageStore(imgPressureTmp, coord, vec4(pressure, 0.0, 0.0, 0.0));
        return;
    }

    if (pc.pass == kPassCopyPressure)
    {
        imageStore(imgPressure, coord, vec4(imageLoad(imgPressureTmp, coord).x, 0.0, 0.0, 0.0));
        return;
    }

    if (pc.pass == kPassGradientSubtract)
    {
        float left = imageLoad(imgPressure, clampCoord(coord + ivec2(-1, 0), size)).x;
        float right = imageLoad(imgPressure, clampCoord(coord + ivec2(1, 0), size)).x;
        float down = imageLoad(imgPressure, clampCoord(coord + ivec2(0, -1), size)).x;
        float up = imageLoad(imgPressure, clampCoord(coord + ivec2(0, 1), size)).x;

        vec2 velocity = imageLoad(imgVelocity, coord).xy;
        velocity -= 0.5 * vec2(right - left, up - down);
        velocity *= 0.9995;
        imageStore(imgVelocity, coord, vec4(velocity, 0.0, 0.0));
        return;
    }
}