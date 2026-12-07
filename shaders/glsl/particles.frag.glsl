#version 450

// Compute 示例 B —— 片元阶段
// 加法混合（src * 1 + dst * 1）下颜色只会越来越亮，
// 所以这里输出的就是「这一颗粒子贡献的光」，不做 alpha 覆盖。

layout(location = 0) in vec4 vColor;
layout(location = 0) out vec4 outColor;

void main()
{
    // 点精灵没有内建圆形遮罩：用 gl_PointCoord 到中心的距离做一次软衰减，
    // 否则 4 万个正方形叠起来会看到明显的方块边缘。
    const vec2 centered = gl_PointCoord * 2.0 - 1.0;
    const float radius2 = dot(centered, centered);

    if (radius2 > 1.0)
    {
        discard;
    }

    const float falloff = 1.0 - radius2;
    outColor = vec4(vColor.rgb * vColor.a * falloff, vColor.a * falloff);
}