// Compute 学习示例 A：图像处理（HLSL / dxc -T cs_6_0 -spirv，与 GLSL 版等价）
//   注意：采样全部走 SampleLevel，让 dxc 生成 combined image sampler，
//         与 GLSL 的 sampler2D、以及 ComputeImageFilter 的 descriptor 布局一致。
//         若改成 .Load，SPIR-V 会退化成 sampled image，布局就对不上了。

static const uint kGroupSizeX = 16;
static const uint kGroupSizeY = 16;

[[vk::binding(0, 0)]] RWTexture2D<float4> outputImage : register(u0);
[[vk::binding(1, 0)]] Texture2D<float4> inputImage : register(t0);
[[vk::binding(1, 0)]] SamplerState inputSampler : register(s0);

struct FilterParams
{
    int   mode;
    int   width;
    int   height;
    float sigma;
    float kernelScale;
    float padding0;
    float padding1;
    float padding2;
};

[[vk::push_constant]] ConstantBuffer<FilterParams> params : register(b0);

static const float kSobelX[9] =
{
    -1.0, 0.0, 1.0,
    -2.0, 0.0, 2.0,
    -1.0, 0.0, 1.0
};

static const float kSobelY[9] =
{
    -1.0, -2.0, -1.0,
     0.0,  0.0,  0.0,
     1.0,  2.0,  1.0
};

float2 pixelToUv(int2 pixel)
{
    const float2 size = float2(params.width, params.height);
    return (float2(pixel) + 0.5) / size;
}

float3 fetchRgb(int2 pixel)
{
    const int2 clamped = clamp(pixel, int2(0, 0), int2(params.width - 1, params.height - 1));
    return inputImage.SampleLevel(inputSampler, pixelToUv(clamped), 0).rgb;
}

float luminanceOf(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float sobelMagnitude(int2 pixel)
{
    float gradientX = 0.0;
    float gradientY = 0.0;
    int index = 0;

    for (int offsetY = -1; offsetY <= 1; ++offsetY)
    {
        for (int offsetX = -1; offsetX <= 1; ++offsetX)
        {
            const float gray = luminanceOf(fetchRgb(pixel + int2(offsetX, offsetY)));
            gradientX += gray * kSobelX[index];
            gradientY += gray * kSobelY[index];
            ++index;
        }
    }

    return clamp(sqrt(gradientX * gradientX + gradientY * gradientY), 0.0, 1.0);
}

float gaussianWeight(float distance, float sigmaValue)
{
    const float safeSigma = max(sigmaValue, 0.001);
    return exp(-(distance * distance) / (2.0 * safeSigma * safeSigma));
}

float3 gaussianBlur(int2 pixel, float sigmaValue)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    float weightSum = 0.0;

    for (int offsetY = -2; offsetY <= 2; ++offsetY)
    {
        for (int offsetX = -2; offsetX <= 2; ++offsetX)
        {
            const float weight = gaussianWeight(float(offsetX * offsetX + offsetY * offsetY), sigmaValue);
            sum += fetchRgb(pixel + int2(offsetX, offsetY)) * weight;
            weightSum += weight;
        }
    }

    return weightSum > 0.0 ? sum / weightSum : float3(0.0, 0.0, 0.0);
}

[numthreads(kGroupSizeX, kGroupSizeY, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID)
{
    const int2 pixel = int2(dispatchThreadId.xy);

    if (pixel.x >= params.width || pixel.y >= params.height)
    {
        return;
    }

    float3 result = float3(0.0, 0.0, 0.0);

    if (params.mode == 0)
    {
        const float gray = luminanceOf(fetchRgb(pixel));
        result = float3(gray, gray, gray);
    }
    else if (params.mode == 1)
    {
        result = float3(sobelMagnitude(pixel), sobelMagnitude(pixel), sobelMagnitude(pixel));
    }
    else
    {
        result = gaussianBlur(pixel, params.sigma);
    }

    result = clamp(result * params.kernelScale, float3(0.0, 0.0, 0.0), float3(1.0, 1.0, 1.0));

    outputImage[pixel] = float4(result, 1.0);
}