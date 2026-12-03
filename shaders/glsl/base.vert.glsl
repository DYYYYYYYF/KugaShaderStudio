#version 450

// 顶点输入与 PreviewPanel 的 ModelVertex 一一对应：
//   location 0 = position，1 = normal，2 = color 都是 R32G32B32_SFLOAT
//   location 3 = texcoord 是 R32G32_SFLOAT
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec2 inTexCoord;

// push_constant 共 128 字节，必须与 PreviewPanel::PushConstants 逐字节一致：
//   offset 0  mat4 mvp    （projection * view * model）
//   offset 64 mat4 model  （只用于把法线与世界坐标挪到模型空间，光照在世界空间算）
layout(push_constant) uniform PushConstants
{
    mat4 mvp;
    mat4 model;
} pc;

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragColor;
layout(location = 3) out vec2 fragTexCoord;

void main()
{
    vec4 world = pc.model * vec4(inPosition, 1.0);

    gl_Position = pc.mvp * vec4(inPosition, 1.0);

    fragWorldPos = world.xyz;
    // 模型只有旋转与等比缩放，直接取 model 的 3x3 变换法线即可（无需逆转置矩阵）
    fragNormal = mat3(pc.model) * inNormal;
    fragColor = inColor;
    fragTexCoord = inTexCoord;
}