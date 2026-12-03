#version 450

// 透传几何着色器示例：只把顶点原样搬给片元阶段，
// 用来验证「有 .geom 文件就启用几何阶段，没有就保持两段管线」这套开关是否可靠。
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

layout(location = 0) in vec3 inWorldPos[];
layout(location = 1) in vec3 inNormal[];
layout(location = 2) in vec3 inColor[];
layout(location = 3) in vec2 inTexCoord[];

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragColor;
layout(location = 3) out vec2 fragTexCoord;

void main()
{
    for (int index = 0; index < 3; ++index)
    {
        gl_Position = gl_in[index].gl_Position;

        fragWorldPos = inWorldPos[index];
        fragNormal = inNormal[index];
        fragColor = inColor[index];
        fragTexCoord = inTexCoord[index];

        EmitVertex();
    }

    EndPrimitive();
}