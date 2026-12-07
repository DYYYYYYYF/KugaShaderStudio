// Compute 示例 B —— 片元阶段（HLSL）
// 加法混合下输出即「这一颗粒子贡献的光」。
// 注意：gl_PointCoord 是 GLSL 内建，HLSL 没有对应语义（DXIL 不暴露 PointCoord），
// 因此这里不做圆形软衰减——HLSL 版看到的是更硬的小方点，参数与 GLSL 版一致。

struct PixelIn
{
    float4 color : COLOR0;
};

float4 main(PixelIn input) : SV_Target
{
    return float4(input.color.rgb * input.color.a, input.color.a);
}