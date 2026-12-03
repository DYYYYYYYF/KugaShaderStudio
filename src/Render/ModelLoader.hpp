#pragma once

// 预览区的几何数据来源：内置立方体 + 极简 OBJ（只认 v / vn / f，其余行一律忽略）。
//
// 之所以把顶点格式定义在这里：
//   顶点缓冲区、顶点输入属性、OBJ 解析都围绕同一份布局，
//   分散到两处后加一个属性很容易一边改一边忘，表现为「模型画出来了但全是黑的」。

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cctype>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "Core/FileSystem.hpp"
#include "Core/Log.hpp"

namespace vk::engine
{
    // 与着色器 layout(location=0..3) 一一对应：位置 / 法线 / 顶点色 / 纹理坐标
    struct ModelVertex
    {
        float position[3]{ 0.0f, 0.0f, 0.0f };
        float normal[3]{ 0.0f, 0.0f, 1.0f };
        float color[3]{ 1.0f, 1.0f, 1.0f };

        // location 3：贴图采样用。程序化立方体每面按 0..1 铺满，
        // OBJ 有 vt 就取 vt，没有就留 0（贴图会退化成单像素，但不会崩）
        float texcoord[2]{ 0.0f, 0.0f };
    };

    struct MeshData
    {
        std::vector<ModelVertex> vertices;
        std::vector<std::uint32_t> indices;

        // 菜单 / 状态栏展示用
        std::string name = "cube";
        std::string source;

        bool empty() const { return vertices.empty() || indices.empty(); }

        void clear()
        {
            vertices.clear();
            indices.clear();
            name = "cube";
            source.clear();
        }
    };

    namespace mesh_detail
    {
        inline void normalize(float* value)
        {
            const float length = std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
            if (length <= 1.0e-6f)
            {
                value[0] = 0.0f;
                value[1] = 0.0f;
                value[2] = 1.0f;
                return;
            }

            value[0] /= length;
            value[1] /= length;
            value[2] /= length;
        }

        inline void cross(const float* lhs, const float* rhs, float* out)
        {
            out[0] = lhs[1] * rhs[2] - lhs[2] * rhs[1];
            out[1] = lhs[2] * rhs[0] - lhs[0] * rhs[2];
            out[2] = lhs[0] * rhs[1] - lhs[1] * rhs[0];
        }

        inline std::string trim(const std::string& text)
        {
            std::size_t begin = 0;
            while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0)
            {
                ++begin;
            }

            std::size_t end = text.size();
            while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0)
            {
                --end;
            }

            return text.substr(begin, end - begin);
        }

        // "12", "-3", "12/4/7" 都只关心第 component 段：OBJ 允许只给顶点索引
        inline int parseIndex(const std::string& token, std::size_t component)
        {
            std::size_t begin = 0;

            for (std::size_t current = 0; current <= component; ++current)
            {
                const std::size_t end = token.find('/', begin);
                const std::string piece = token.substr(begin, end == std::string::npos ? std::string::npos : end - begin);

                if (current == component)
                {
                    if (piece.empty())
                    {
                        return 0;
                    }
                    return std::atoi(piece.c_str());
                }

                if (end == std::string::npos)
                {
                    return 0;
                }

                begin = end + 1;
            }

            return 0;
        }

        // OBJ 索引从 1 开始，负数表示相对末尾
        inline bool resolveIndex(int raw, std::size_t containerSize, std::size_t& out)
        {
            if (raw == 0 || containerSize == 0)
            {
                return false;
            }

            long long index = raw;
            if (index < 0)
            {
                index = static_cast<long long>(containerSize) + index + 1;
            }

            if (index <= 0 || static_cast<long long>(index) > static_cast<long long>(containerSize))
            {
                return false;
            }

            out = static_cast<std::size_t>(index - 1);
            return true;
        }

        // 模型可能大到几十、小到零点几，统一缩放到单位球并居中，保证相机固定也看得见
        inline void normalizeMesh(MeshData& mesh)
        {
            if (mesh.vertices.empty())
            {
                return;
            }

            float minimum[3]{ mesh.vertices.front().position[0],
                              mesh.vertices.front().position[1],
                              mesh.vertices.front().position[2] };
            float maximum[3]{ minimum[0], minimum[1], minimum[2] };

            for (const ModelVertex& vertex : mesh.vertices)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    minimum[axis] = std::min(minimum[axis], vertex.position[axis]);
                    maximum[axis] = std::max(maximum[axis], vertex.position[axis]);
                }
            }

            float center[3]{};
            for (int axis = 0; axis < 3; ++axis)
            {
                center[axis] = (minimum[axis] + maximum[axis]) * 0.5f;
            }

            float radius = 0.0f;
            for (const ModelVertex& vertex : mesh.vertices)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    radius = std::max(radius, std::fabs(vertex.position[axis] - center[axis]));
                }
            }

            const float scale = radius > 1.0e-6f ? (0.85f / radius) : 1.0f;

            for (ModelVertex& vertex : mesh.vertices)
            {
                for (int axis = 0; axis < 3; ++axis)
                {
                    vertex.position[axis] = (vertex.position[axis] - center[axis]) * scale;
                }
                normalize(vertex.normal);
            }
        }
    } // namespace mesh_detail

    // 程序化立方体：6 个面各自 4 顶点 + 独立法线，索引 36。
    // 每个面一个颜色，转动时一眼能看出朝向是否对。
    inline MeshData makeCubeMesh()
    {
        struct Face
        {
            float normal[3];
            float corner[4][3];
            float color[3];
        };

        const float halfSize = 0.75f;

        const Face faces[6] = {
            // +X
            { { 1.0f, 0.0f, 0.0f },
              { { halfSize, -halfSize, halfSize }, { halfSize, -halfSize, -halfSize },
                { halfSize, halfSize, -halfSize }, { halfSize, halfSize, halfSize } },
              { 0.92f, 0.34f, 0.34f } },
            // -X
            { { -1.0f, 0.0f, 0.0f },
              { { -halfSize, -halfSize, -halfSize }, { -halfSize, -halfSize, halfSize },
                { -halfSize, halfSize, halfSize }, { -halfSize, halfSize, -halfSize } },
              { 0.34f, 0.86f, 0.42f } },
            // +Y
            { { 0.0f, 1.0f, 0.0f },
              { { -halfSize, halfSize, halfSize }, { halfSize, halfSize, halfSize },
                { halfSize, halfSize, -halfSize }, { -halfSize, halfSize, -halfSize } },
              { 0.36f, 0.58f, 0.95f } },
            // -Y
            { { 0.0f, -1.0f, 0.0f },
              { { -halfSize, -halfSize, -halfSize }, { halfSize, -halfSize, -halfSize },
                { halfSize, -halfSize, halfSize }, { -halfSize, -halfSize, halfSize } },
              { 0.95f, 0.78f, 0.32f } },
            // +Z
            { { 0.0f, 0.0f, 1.0f },
              { { -halfSize, -halfSize, halfSize }, { halfSize, -halfSize, halfSize },
                { halfSize, halfSize, halfSize }, { -halfSize, halfSize, halfSize } },
              { 0.36f, 0.86f, 0.90f } },
            // -Z
            { { 0.0f, 0.0f, -1.0f },
              { { halfSize, -halfSize, -halfSize }, { -halfSize, -halfSize, -halfSize },
                { -halfSize, halfSize, -halfSize }, { halfSize, halfSize, -halfSize } },
              { 0.82f, 0.48f, 0.95f } },
        };

        MeshData mesh;
        mesh.name = "cube";
        mesh.vertices.reserve(24);
        mesh.indices.reserve(36);

        for (const Face& face : faces)
        {
            const std::uint32_t base = static_cast<std::uint32_t>(mesh.vertices.size());

            // 每个面自己一套 0..1 的 UV：贴图在 6 个面上分别铺满，Repeat 寻址下也不会串边
            static const float kCornerUV[4][2] = {
                { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
            };

            for (int corner = 0; corner < 4; ++corner)
            {
                ModelVertex vertex;
                for (int axis = 0; axis < 3; ++axis)
                {
                    vertex.position[axis] = face.corner[corner][axis];
                    vertex.normal[axis] = face.normal[axis];
                    vertex.color[axis] = face.color[axis];
                }
                vertex.texcoord[0] = kCornerUV[corner][0];
                vertex.texcoord[1] = kCornerUV[corner][1];
                mesh.vertices.push_back(vertex);
            }

            // 四边形拆两个三角形；面顺序无所谓（预览管线 CullMode=None），
            // 关键是法线独立给出、不做平均，棱边才是硬的
            mesh.indices.push_back(base + 0);
            mesh.indices.push_back(base + 1);
            mesh.indices.push_back(base + 2);
            mesh.indices.push_back(base + 0);
            mesh.indices.push_back(base + 2);
            mesh.indices.push_back(base + 3);
        }

        return mesh;
    }

    // 只解析 v / vn / f：
    //   v  x y z          （w 与顶点色忽略）
    //   vn x y z
    //   f  v/vt/vn ...    （允许 v、v//vn、v/vt/vn）
    // 缺少 vn 时用面片叉积兜底，颜色统一灰白，层次靠光照拉出来。
    inline bool loadObjMesh(const Path& filePath, MeshData& mesh, std::string& error)
    {
        if (!pathExists(filePath))
        {
            error = "OBJ 文件不存在：" + displayPath(filePath);
            return false;
        }

        const std::string raw = readTextFile(filePath);
        if (raw.empty())
        {
            error = "OBJ 文件为空或不可读：" + displayPath(filePath);
            return false;
        }

        std::vector<std::array<float, 3>> positions;
        std::vector<std::array<float, 3>> normals;
        std::vector<std::array<float, 2>> texcoords;   // vt：贴图采样用，缺失就填 0
        MeshData built;

        std::istringstream stream(raw);
        std::string line;
        int triangleCount = 0;

        while (std::getline(stream, line))
        {
            const std::string trimmed = mesh_detail::trim(line);
            if (trimmed.empty() || trimmed[0] == '#')
            {
                continue;
            }

            std::istringstream tokens(trimmed);
            std::string keyword;
            tokens >> keyword;

            if (keyword == "v")
            {
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                tokens >> x >> y >> z;
                positions.push_back({ x, y, z });
            }
            else if (keyword == "vn")
            {
                float x = 0.0f;
                float y = 0.0f;
                float z = 0.0f;
                tokens >> x >> y >> z;
                normals.push_back({ x, y, z });
            }
            else if (keyword == "vt")
            {
                // 只取 u / v：w 与 3D 纹理坐标在这个预览器里没有意义
                float u = 0.0f;
                float v = 0.0f;
                tokens >> u >> v;
                texcoords.push_back({ u, v });
            }
            else if (keyword == "f")
            {
                struct Corner
                {
                    std::size_t position = 0;
                    std::size_t normal = 0;
                    std::size_t texcoord = 0;
                    bool hasNormal = false;
                    bool hasTexcoord = false;
                };

                std::vector<Corner> corners;
                std::string token;

                while (tokens >> token)
                {
                    Corner corner;
                    const int rawPosition = mesh_detail::parseIndex(token, 0);
                    if (!mesh_detail::resolveIndex(rawPosition, positions.size(), corner.position))
                    {
                        continue;
                    }

                    const int rawNormal = mesh_detail::parseIndex(token, 2);
                    std::size_t resolvedNormal = 0;
                    if (mesh_detail::resolveIndex(rawNormal, normals.size(), resolvedNormal))
                    {
                        corner.normal = resolvedNormal;
                        corner.hasNormal = true;
                    }

                    // 第 1 段就是 vt：v/vt/vn 与 v/vt 都能取到
                    const int rawTexcoord = mesh_detail::parseIndex(token, 1);
                    std::size_t resolvedTexcoord = 0;
                    if (mesh_detail::resolveIndex(rawTexcoord, texcoords.size(), resolvedTexcoord))
                    {
                        corner.texcoord = resolvedTexcoord;
                        corner.hasTexcoord = true;
                    }

                    corners.push_back(corner);
                }

                if (corners.size() < 3)
                {
                    continue;
                }

                // 面法线：三个顶点的叉积兜底（OBJ 常见不带法线）
                float fallbackNormal[3]{ 0.0f, 0.0f, 1.0f };
                {
                    const std::array<float, 3>& a = positions[corners[0].position];
                    const std::array<float, 3>& b = positions[corners[1].position];
                    const std::array<float, 3>& c = positions[corners[2].position];

                    const float edge1[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
                    const float edge2[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
                    mesh_detail::cross(edge1, edge2, fallbackNormal);
                    mesh_detail::normalize(fallbackNormal);
                }

                for (std::size_t index = 1; index + 1 < corners.size(); ++index)
                {
                    const Corner triangle[3]{ corners[0], corners[index], corners[index + 1] };

                    for (int corner = 0; corner < 3; ++corner)
                    {
                        const std::array<float, 3>& position = positions[triangle[corner].position];

                        ModelVertex vertex;
                        vertex.position[0] = position[0];
                        vertex.position[1] = position[1];
                        vertex.position[2] = position[2];

                        if (triangle[corner].hasNormal)
                        {
                            const std::array<float, 3>& normal = normals[triangle[corner].normal];
                            vertex.normal[0] = normal[0];
                            vertex.normal[1] = normal[1];
                            vertex.normal[2] = normal[2];
                        }
                        else
                        {
                            vertex.normal[0] = fallbackNormal[0];
                            vertex.normal[1] = fallbackNormal[1];
                            vertex.normal[2] = fallbackNormal[2];
                        }
                        mesh_detail::normalize(vertex.normal);

                        // OBJ 不带顶点色：给中性灰白，明暗全靠光照
                        vertex.color[0] = 0.86f;
                        vertex.color[1] = 0.87f;
                        vertex.color[2] = 0.90f;

                        // v/vt/vn 里第 1 段；没有 vt 就留 0（贴图取到同一个像素，不会崩）
                        if (triangle[corner].hasTexcoord)
                        {
                            const std::array<float, 2>& uv = texcoords[triangle[corner].texcoord];
                            vertex.texcoord[0] = uv[0];
                            vertex.texcoord[1] = uv[1];
                        }

                        built.indices.push_back(static_cast<std::uint32_t>(built.vertices.size()));
                        built.vertices.push_back(vertex);
                    }

                    ++triangleCount;
                }
            }
        }

        if (built.vertices.empty() || built.indices.empty())
        {
            error = "OBJ 里没有可用的面（只支持 v / vn / f）";
            return false;
        }

        mesh_detail::normalizeMesh(built);

        built.name = toUtf8(filePath.filename().wstring());
        built.source = filePath.string();

        mesh = std::move(built);

        logInfo("OBJ 模型已载入：%s（%zu 顶点 / %zu 索引 / %d 三角形）",
                displayPath(filePath).c_str(), mesh.vertices.size(), mesh.indices.size(), triangleCount);
        return true;
    }

} // namespace vk::engine