// Kuga Shader Studio · HLSL 片元着色器
// 与 shaders/glsl/base.frag.glsl 逐项对应：Cook-Torrance GGX 高光 + Smith 几何项
// + Schlick 菲涅尔 + Lambert 漫反射。两套 UBO：
//   set 0 / binding 0 = LightBlock     （304 字节，与 PreviewPanel::LightUniform 一致）
//   set 0 / binding 1 = MaterialBlock  （64 字节，与 PreviewPanel::MaterialUniform 一致）

static const int kMaxLights = 8;
static const float kPi = 3.14159265359;
static const float kPointFalloff = 0.12;

struct LightBlock
{
    float4 cameraPos;
    float4 ambient;
    float4 lightPosType[kMaxLights];        // xyz 位置 / 方向，w 0=方向光 1=点光
    float4 lightColorIntensity[kMaxLights]; // rgb 颜色，a 强度
    int lightCount;
    int3 padding;
};

struct MaterialBlock
{
    float4 albedo;
    float4 pbr;          // x metallic · y roughness · z occlusion · w emissive
    float4 textureFlags; // xyz = albedo / normal / orm 是否真的加载了磁盘文件（1 = 采样）
    float4 reserved;
};

[[vk::binding(0, 0)]] ConstantBuffer<LightBlock> lights : register(b0, space0);
[[vk::binding(1, 0)]] ConstantBuffer<MaterialBlock> material : register(b1, space0);

// 三组 combined image sampler：Texture2D 与 SamplerState 共用 binding 号，
// 与 GLSL 的 sampler2D 完全等价。没贴图时绑定 1x1 默认纹理，永远可以采样。
[[vk::binding(2, 0)]] Texture2D albedoTexture : register(t2, space0);
[[vk::binding(2, 0)]] SamplerState albedoSampler : register(s2, space0);

[[vk::binding(3, 0)]] Texture2D normalTexture : register(t3, space0);
[[vk::binding(3, 0)]] SamplerState normalSampler : register(s3, space0);

[[vk::binding(4, 0)]] Texture2D ormTexture : register(t4, space0);
[[vk::binding(4, 0)]] SamplerState ormSampler : register(s4, space0);

struct FSInput
{
    float4 position : SV_Position;
    [[vk::location(0)]] float3 worldPos : COLOR0;
    [[vk::location(1)]] float3 normal : COLOR1;
    [[vk::location(2)]] float3 color : COLOR2;
    [[vk::location(3)]] float2 texcoord : TEXCOORD3;
};

// 交换链是 *_SRGB，但贴图是 UNORM 的编码值，采样后手动还原到线性空间
float3 SRGBToLinear(float3 color)
{
    return pow(max(color, 0.0), 2.2);
}

// 与 GLSL 的 cotangentFrame 等价：没有切线属性时用屏幕空间导数重建切线基。
// 注意 GLSL mat3(T,B,N) 是列主序，这里同样返回「行 = T/B/N」的矩阵，
// 调用方用 mul(v, M) 实现 T*v.x + B*v.y + N*v.z。
float3x3 CotangentFrame(float3 n, float3 worldPos, float2 texcoord)
{
    const float3 dp1 = ddx(worldPos);
    const float3 dp2 = ddy(worldPos);
    const float2 duv1 = ddx(texcoord);
    const float2 duv2 = ddy(texcoord);

    const float3 dp2Perp = cross(dp2, n);
    const float3 dp1Perp = cross(n, dp1);

    const float3 tangent = dp2Perp * duv1.x + dp1Perp * duv2.x;
    const float3 bitangent = dp2Perp * duv1.y + dp1Perp * duv2.y;

    const float invMax = rsqrt(max(dot(tangent, tangent), dot(bitangent, bitangent)));

    return float3x3(tangent * invMax, bitangent * invMax, n);
}

float DistributionGGX(float nDotH, float roughness)
{
    const float a = roughness * roughness;
    const float a2 = a * a;
    const float denom = nDotH * nDotH * (a2 - 1.0) + 1.0;
    return a2 / max(kPi * denom * denom, 1e-6);
}

float GeometrySchlickGGX(float nDotV, float roughness)
{
    const float r = roughness + 1.0;
    const float k = (r * r) / 8.0;
    return nDotV / max(nDotV * (1.0 - k) + k, 1e-6);
}

float GeometrySmith(float nDotV, float nDotL, float roughness)
{
    return GeometrySchlickGGX(nDotV, roughness) * GeometrySchlickGGX(nDotL, roughness);
}

float3 FresnelSchlick(float cosTheta, float3 f0)
{
    return f0 + (float3(1.0, 1.0, 1.0) - f0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float4 main(FSInput input) : SV_Target
{
    const float2 texcoord = input.texcoord;
    const float3 worldPos = input.worldPos;
    const float3 geometricNormal = normalize(input.normal);

    const bool hasAlbedo = material.textureFlags.x > 0.5;
    const bool hasNormal = material.textureFlags.y > 0.5;
    const bool hasOrm = material.textureFlags.z > 0.5;

    // 反照率：贴图（sRGB -> 线性）乘面板基础色；默认白纹理时等于只剩基础色
    float3 baseColor = material.albedo.rgb;
    if (hasAlbedo)
    {
        baseColor *= SRGBToLinear(albedoTexture.Sample(albedoSampler, texcoord).rgb);
    }

    float metallic = saturate(material.pbr.x);
    float roughness = clamp(material.pbr.y, 0.04, 1.0);
    float occlusion = saturate(material.pbr.z);
    const float emissive = max(material.pbr.w, 0.0);

    // 法线贴图：切线空间扰动；没有贴图就直接用几何法线
    float3 n = geometricNormal;
    if (hasNormal)
    {
        const float3 sampled = normalTexture.Sample(normalSampler, texcoord).xyz * 2.0 - 1.0;
        const float3x3 tbn = CotangentFrame(geometricNormal, worldPos, texcoord);
        n = normalize(mul(normalize(sampled), tbn));
    }

    // ORM：occlusion / roughness / metallic 都按「因子 × 贴图」组合（glTF 惯例）
    if (hasOrm)
    {
        const float3 orm = ormTexture.Sample(ormSampler, texcoord).rgb;
        occlusion *= orm.r;
        roughness = clamp(roughness * orm.g, 0.04, 1.0);
        metallic = saturate(metallic * orm.b);
    }
    const float3 view = normalize(lights.cameraPos.xyz - worldPos);

    const float nDotV = max(dot(n, view), 1e-4);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);

    // 环境光：只铺底，避免背光面全黑
    const float3 ambientTerm = lights.ambient.rgb * baseColor * lerp(1.0, occlusion, 0.6);
    float3 color = ambientTerm;

    const int count = min(lights.lightCount, kMaxLights);

    for (int index = 0; index < count; ++index)
    {
        const float4 posType = lights.lightPosType[index];
        const float4 colorIntensity = lights.lightColorIntensity[index];

        float3 lightVector;
        float attenuation = 1.0;

        if (posType.w < 0.5)
        {
            // 方向光：沿光线行进方向的反方向取入射
            lightVector = -normalize(posType.xyz);
        }
        else
        {
            const float3 offset = posType.xyz - worldPos;
            const float distance = length(offset);
            lightVector = (distance > 1e-5) ? offset / distance : float3(0.0, 1.0, 0.0);
            attenuation = 1.0 / (1.0 + distance * distance * kPointFalloff);
        }

        const float3 radiance = colorIntensity.rgb * colorIntensity.a * attenuation;
        const float3 halfWay = normalize(lightVector + view);

        const float nDotL = max(dot(n, lightVector), 1e-4);
        const float nDotH = max(dot(n, halfWay), 0.0);
        const float hDotV = max(dot(halfWay, view), 0.0);

        const float distribution = DistributionGGX(nDotH, roughness);
        const float geometry = GeometrySmith(nDotV, nDotL, roughness);
        const float3 fresnel = FresnelSchlick(hDotV, f0);

        const float3 specular = (distribution * geometry * fresnel) /
                                max(4.0 * nDotV * nDotL, 1e-4);

        const float3 kd = (float3(1.0, 1.0, 1.0) - fresnel) * (1.0 - metallic);
        const float3 diffuse = kd * baseColor / kPi;

        color += (diffuse + specular) * radiance * nDotL;
    }

    // 顶点色当自发光兜底：贴图未接前仍能看清几何
    color += material.albedo.rgb * emissive;

    // Reinhard 色调映射，避免高强度点光源直接爆白
    color = color / (color + float3(1.0, 1.0, 1.0));
    return float4(color, 1.0);
}