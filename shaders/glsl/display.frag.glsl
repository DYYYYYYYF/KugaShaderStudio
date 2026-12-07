#version 450

// Compute 结果的显示片段着色器：只做一次 texture() 采样，把 storage image 铺满预览区。
// set = 0 / binding = 0 —— 与 PreviewPanel 的 compute 显示管线完全对应。
// 与 HLSL 版 display.frag.hlsl 语义等价。

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform sampler2D displayImage;

void main()
{
    outColor = texture(displayImage, vUv);
}