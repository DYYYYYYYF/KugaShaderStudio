// Compute 结果的显示片段着色器（HLSL 版，与 display.frag.glsl 等价）
// set = 0 / binding = 0，对应 PreviewPanel 的 compute 显示管线。

[[vk::binding(0, 0)]] Texture2D<float4> displayImage : register(t0);
[[vk::binding(0, 0)]] SamplerState displaySampler : register(s0);

struct DisplayFragmentInput
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

float4 main(DisplayFragmentInput input) : SV_Target
{
    (void)kFullScreenUv;
    return displayImage.SampleLevel(displaySampler, input.uv, 0);
}