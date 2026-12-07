#version 450

// Compute 学习示例 A：图像处理
//   binding 0 -> storage image（RGBA8，compute 写、graphics 采样读）
//   binding 1 -> 输入贴图（材质面板当前 Albedo）
//   push_constant 32 字节：mode / width / height / sigma / kernelScale / 3 个 padding
//
// mode: 0 = 灰度, 1 = Sobel 边缘检测, 2 = 5x5 高斯模糊
// 与 HLSL 版 image_filter.comp.hlsl 逐分支等价。

layout(local_size_x = 16, local_size_y = 16, local_size_z = 1) in;

layout(set = 0, binding = 0, rgba8) uniform image2D outputImage;
layout(set = 0, binding = 1) uniform sampler2D inputImage;

layout(push_constant) uniform PushBlock
{
    int   mode;
    int   width;
    int   height;
    float sigma;
    float kernelScale;
    float padding0;
    float padding1;
    float padding2;
} params;

const float kPi = 3.14159265359;

// 贴图按 clamp 采样，所以越界坐标可以直接夹到边缘像素
ivec2 clampToImage(ivec2 pixel)
{
    return ivec2(clamp(pixel, ivec2(0), ivec2(params.width - 1, params.height - 1)));
}

vec3 fetchRgb(ivec2 pixel)
{
    return texelFetch(inputImage, clampToImage(pixel), 0).rgb;
}

float luminanceOf(vec3 color)
{
    return dot(color, vec3(0.2126, 0.7152, 0.0722));
}

// Sobel：3x3 梯度近似，取梯度模长
float sobelMagnitude(ivec2 pixel)
{
    const float kernelX[9] = float[](-1.0, 0.0, 1.0,
                                     -2.0, 0.0, 2.0,
                                     -1.0, 0.0, 1.0);
    const float kernelY[9] = float[](-1.0, -2.0, -1.0,
                                      0.0,  0.0,  0.0,
                                      1.0,  2.0,  1.0);

    float gradientX = 0.0;
    float gradientY = 0.0;
    int index = 0;

    for (int offsetY = -1; offsetY <= 1; ++offsetY)
    {
        for (int offsetX = -1; offsetX <= 1; ++offsetX)
        {
            const float gray = luminanceOf(fetchRgb(pixel + ivec2(offsetX, offsetY)));
            gradientX += gray * kernelX[index];
            gradientY += gray * kernelY[index];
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

// 5x5 高斯：权重归一化后逐项累加
vec3 gaussianBlur(ivec2 pixel, float sigmaValue)
{
    vec3 sum = vec3(0.0);
    float weightSum = 0.0;

    for (int offsetY = -2; offsetY <= 2; ++offsetY)
    {
        for (int offsetX = -2; offsetX <= 2; ++offsetX)
        {
            const float weight = gaussianWeight(float(offsetX * offsetX + offsetY * offsetY), sigmaValue);
            sum += fetchRgb(pixel + ivec2(offsetX, offsetY)) * weight;
            weightSum += weight;
        }
    }

    return weightSum > 0.0 ? sum / weightSum : vec3(0.0);
}

void main()
{
    const ivec2 pixel = ivec2(gl_GlobalInvocationID.xy);

    if (pixel.x >= params.width || pixel.y >= params.height)
    {
        return;
    }

    vec3 result = vec3(0.0);

    if (params.mode == 0)
    {
        const float gray = luminanceOf(fetchRgb(pixel));
        result = vec3(gray);
    }
    else if (params.mode == 1)
    {
        result = vec3(sobelMagnitude(pixel));
    }
    else
    {
        result = gaussianBlur(pixel, params.sigma);
    }

    // mode 2 的强度缩放：kernelScale 默认 1.0，后续可以在面板里做成滑杆
    result = clamp(result * params.kernelScale, vec3(0.0), vec3(1.0));

    imageStore(outputImage, pixel, vec4(result, 1.0));
}