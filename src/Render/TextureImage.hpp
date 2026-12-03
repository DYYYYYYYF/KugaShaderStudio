#pragma once

// 贴图解码：只用系统自带的 WIC（windowscodecs.lib），不引入任何第三方库。
//
// 解码结果统一成 RGBA8、行紧密排列，交给 PreviewPanel 直接
// vkCmdCopyBufferToImage 上传即可（R8G8B8A8_UNORM 与内存布局一一对应）。

#include <cstdint>
#include <string>
#include <vector>

namespace vk::engine
{
    struct DecodedImage
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::vector<std::uint8_t> pixels;   // RGBA8，width * height * 4

        bool valid() const
        {
            return width > 0 && height > 0 &&
                   pixels.size() == static_cast<std::size_t>(width) * height * 4;
        }
    };

    // 支持 PNG / JPG / BMP / GIF 等系统编解码器认识的格式。
    // 失败时返回 false 并填 error（UTF-8，可直接进日志）。
    bool decodeImageFile(const std::string& utf8Path, DecodedImage& image, std::string& error);

    // 文件头里的像素尺寸，不解码、不分配缓冲。用于解码前的保护，失败返回 false。
    bool probeImageSize(const std::string& utf8Path, std::uint32_t& width, std::uint32_t& height);
} // namespace vk::engine