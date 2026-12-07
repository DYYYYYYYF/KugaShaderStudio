#version 450

// 全屏三角形的顶点着色器：不读任何顶点缓冲，靠 gl_VertexIndex 直接算位置。
//   index 0 -> (-1, -1)
//   index 1 -> ( 3, -1)
//   index 2 -> (-1,  3)
// 三角形超出屏幕的部分由光栅化裁掉，正好铺满视口。
// 与 HLSL 版 display.vert.hlsl 语义等价。

layout(location = 0) out vec2 vUv;

void main()
{
    vec2 positions[3] = vec2[](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );

    const vec2 position = positions[gl_VertexIndex];

    // 裁剪空间 [-1, 1] -> 纹理坐标 [0, 1]
    vUv = position * 0.5 + 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
}