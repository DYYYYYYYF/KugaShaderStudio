#version 450

const int kMaxLights = 8;

layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec3 fragColor;
layout(location = 3) in vec2 fragTexCoord;

layout(location = 0) out vec4 outColor;

// 与 PreviewPanel::LightUniform 严格对应（std140，总大小 304 字节）：
//   lightPosType.xyz  = 位置（点光源）或方向（方向光）
//   lightPosType.w    = 0 方向光 / 1 点光源
//   lightColorIntensity.rgb = 颜色，.a = 强度
layout(set = 0, binding = 0, std140) uniform LightBlock
{
    vec4 cameraPos;
    vec4 ambient;
    vec4 lightPosType[kMaxLights];
    vec4 lightColorIntensity[kMaxLights];
    int lightCount;
    int padding[3];
} lights;

// 与 PreviewPanel::MaterialUniform 严格对应（std140，总大小 64 字节）：
//   albedo.rgb        = 基础色（线性空间）
//   pbr.x/y/z/w       = metallic / roughness / ambientOcclusion / emissive
//   textureFlags.xyz  = 反照率 / 法线 / ORM 贴图是否真的加载了磁盘文件（1 = 采样）
layout(set = 0, binding = 1, std140) uniform MaterialBlock
{
    vec4 albedo;
    vec4 pbr;
    vec4 textureFlags;
    vec4 reserved;
} material;

// 三张 combined image sampler。没加载贴图时绑定的是 1x1 默认纹理
// （albedo 白 / normal (0.5,0.5,1) / orm 全 1），所以这里可以无条件采样，
// 由 textureFlags 决定要不要用采样结果替换面板参数。
layout(set = 0, binding = 2) uniform sampler2D albedoTexture;   // 反照率（sRGB）
layout(set = 0, binding = 3) uniform sampler2D normalTexture;   // 切线空间法线（线性）
layout(set = 0, binding = 4) uniform sampler2D ormTexture;      // R=occlusion G=roughness B=metallic

// 交换链是 *_SRGB，采样出来却是 UNORM 的编码值，手动还原到线性空间
vec3 srgbToLinear(vec3 color)
{
    return pow(max(color, vec3(0.0)), vec3(2.2));
}

// 没有切线属性时，用屏幕空间导数重建切线基（Christian Schüler 的 cotangent frame）。
// 立方体每面都有独立法线与 0..1 的 UV，这个近似在这里足够稳。
mat3 cotangentFrame(vec3 normal, vec3 worldPos, vec2 texcoord)
{
    const vec3 dp1 = dFdx(worldPos);
    const vec3 dp2 = dFdy(worldPos);
    const vec2 duv1 = dFdx(texcoord);
    const vec2 duv2 = dFdy(texcoord);

    const vec3 dp2perp = cross(dp2, normal);
    const vec3 dp1perp = cross(normal, dp1);

    const vec3 tangent = dp2perp * duv1.x + dp1perp * duv2.x;
    const vec3 bitangent = dp2perp * duv1.y + dp1perp * duv2.y;

    const float invMax = inversesqrt(max(dot(tangent, tangent), dot(bitangent, bitangent)));

    return mat3(tangent * invMax, bitangent * invMax, normal);
}

// 点光源的软衰减系数：太小会过曝，太大则立方体背面一片死黑
const float kPointFalloff = 0.12;

const float kPi = 3.14159265359;

// GGX / Trowbridge-Reitz 法线分布
float distributionGGX(float nDotH, float roughness)
{
    const float a = roughness * roughness;
    const float a2 = a * a;
    const float denom = nDotH * nDotH * (a2 - 1.0) + 1.0;

    return a2 / max(kPi * denom * denom, 1e-5);
}

// Smith 几何项（Schlick-GGX 近似）
float geometrySmith(float nDotV, float nDotL, float roughness)
{
    const float r = roughness + 1.0;
    const float k = (r * r) / 8.0;

    const float gv = nDotV / (nDotV * (1.0 - k) + k);
    const float gl = nDotL / (nDotL * (1.0 - k) + k);

    return gv * gl;
}

// Schlick 菲涅尔
vec3 fresnelSchlick(float cosTheta, vec3 f0)
{
    return f0 + (vec3(1.0) - f0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

void main()
{
    const bool hasAlbedo = material.textureFlags.x > 0.5;
    const bool hasNormal = material.textureFlags.y > 0.5;
    const bool hasOrm = material.textureFlags.z > 0.5;

    const vec3 geometricNormal = normalize(fragNormal);
    const vec3 viewDir = normalize(lights.cameraPos.xyz - fragWorldPos);

    // 反照率：贴图（sRGB -> 线性）乘面板上的基础色，默认白纹理时等于只留基础色
    vec3 baseColor = material.albedo.rgb;
    if (hasAlbedo)
    {
        baseColor *= srgbToLinear(texture(albedoTexture, fragTexCoord).rgb);
    }

    float metallic = clamp(material.pbr.x, 0.0, 1.0);
    float roughness = clamp(material.pbr.y, 0.045, 1.0);
    float occlusion = clamp(material.pbr.z, 0.0, 1.0);
    const float emissive = max(material.pbr.w, 0.0);

    // 法线贴图：切线空间扰动后再归一化。没有贴图就直接用插值出来的几何法线
    vec3 normal = geometricNormal;
    if (hasNormal)
    {
        const vec3 sampled = texture(normalTexture, fragTexCoord).xyz * 2.0 - 1.0;
        const mat3 tbn = cotangentFrame(geometricNormal, fragWorldPos, fragTexCoord);
        normal = normalize(tbn * normalize(sampled));
    }

    // ORM：occlusion / roughness / metallic 都按「因子 × 贴图」组合（glTF 惯例）
    if (hasOrm)
    {
        const vec3 orm = texture(ormTexture, fragTexCoord).rgb;
        occlusion *= orm.r;
        roughness = clamp(roughness * orm.g, 0.045, 1.0);
        metallic = clamp(metallic * orm.b, 0.0, 1.0);
    }

    const vec3 f0 = mix(vec3(0.04), baseColor, metallic);

    // 环境光垫底，避免没有直射光的面变成纯黑
    vec3 ambientTerm = lights.ambient.rgb * baseColor * mix(vec3(1.0), vec3(occlusion), 0.6);
    vec3 directTerm = vec3(0.0);

    const int count = clamp(lights.lightCount, 0, kMaxLights);

    for (int index = 0; index < kMaxLights; ++index)
    {
        if (index >= count)
        {
            break;
        }

        const vec4 positionType = lights.lightPosType[index];
        const vec4 colorIntensity = lights.lightColorIntensity[index];

        vec3 lightDir;
        float attenuation = 1.0;

        if (positionType.w < 0.5)
        {
            // 方向光：xyz 是光的传播方向，取反得到着色用的入射方向
            lightDir = -normalize(positionType.xyz);
        }
        else
        {
            // 点光源：按距离线性衰减，比 1/d² 更容易看出强度差别
            const vec3 offset = positionType.xyz - fragWorldPos;
            const float distance = length(offset);

            lightDir = (distance > 1e-4) ? offset / distance : vec3(0.0, 1.0, 0.0);
            attenuation = 1.0 / (1.0 + distance * distance * kPointFalloff);
        }

        const float nDotL = max(dot(normal, lightDir), 0.0);
        if (nDotL <= 0.0)
        {
            continue;
        }

        const vec3 halfDir = normalize(lightDir + viewDir);
        const float nDotV = max(dot(normal, viewDir), 1e-4);
        const float nDotH = max(dot(normal, halfDir), 0.0);
        const float hDotV = max(dot(halfDir, viewDir), 0.0);

        const float distribution = distributionGGX(nDotH, roughness);
        const float geometry = geometrySmith(nDotV, nDotL, roughness);
        const vec3 fresnel = fresnelSchlick(hDotV, f0);

        const vec3 specular = (distribution * geometry * fresnel) / max(4.0 * nDotV * nDotL, 1e-4);
        const vec3 diffuse = (vec3(1.0) - fresnel) * (vec3(1.0) - vec3(metallic)) * baseColor / kPi;

        const vec3 radiance = colorIntensity.rgb * colorIntensity.a * attenuation;
        directTerm += (diffuse + specular) * radiance * nDotL;
    }

    // 常量 8.0：环境反射的经验放大，避免金属材质在纯直射下过暗
    vec3 color = ambientTerm + directTerm * 1.0 + baseColor * emissive;
    color = color / (color + vec3(1.0));   // Reinhard 色调映射，抑制高光溢出

    outColor = vec4(color, 1.0);   // 交换链是 B8G8R8A8_SRGB，编码由硬件完成
}
