#include "Render/TextureImage.hpp"

#include <Windows.h>
#include <wincodec.h>

#include <cstdio>
#include <filesystem>
#include <string>

#include "Core/Log.hpp"

namespace vk::engine
{
    namespace
    {
        template <typename T>
        void releaseCom(T*& pointer)
        {
            if (pointer != nullptr)
            {
                pointer->Release();
                pointer = nullptr;
            }
        }

        // HRESULT 转成人能看懂的日志文本
        std::string describeHResult(HRESULT value)
        {
            char buffer[32]{};
            std::snprintf(buffer, sizeof(buffer), "0x%08lX",
                          static_cast<unsigned long>(static_cast<std::uint32_t>(value)));
            return buffer;
        }

        // CoInitializeEx 的配对释放：只有真正完成初始化（S_OK）才 CoUninitialize，
        // S_FALSE 表示本线程之前已初始化（此时不能再减计数），RPC_E_CHANGED_MODE 表示模式冲突。
        class ComScope
        {
        public:
            ComScope()
            {
                const HRESULT result = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                m_shouldUninitialize = (result == S_OK);
            }

            ~ComScope()
            {
                if (m_shouldUninitialize)
                {
                    ::CoUninitialize();
                }
            }

            ComScope(const ComScope&) = delete;
            ComScope& operator=(const ComScope&) = delete;

        private:
            bool m_shouldUninitialize = false;
        };

        bool createFactory(IWICImagingFactory*& factory, std::string& error)
        {
            const HRESULT result = ::CoCreateInstance(CLSID_WICImagingFactory,
                                                      nullptr,
                                                      CLSCTX_INPROC_SERVER,
                                                      IID_PPV_ARGS(&factory));
            if (FAILED(result) || factory == nullptr)
            {
                error = "WIC 工厂创建失败（HRESULT " + describeHResult(result) + "）";
                return false;
            }
            return true;
        }

        bool createFrame(const std::filesystem::path& path,
                         IWICImagingFactory* factory,
                         IWICBitmapFrameDecode*& frame,
                         std::string& error)
        {
            IWICBitmapDecoder* decoder = nullptr;
            HRESULT result = factory->CreateDecoderFromFilename(path.c_str(),
                                                                 nullptr,
                                                                 GENERIC_READ,
                                                                 WICDecodeMetadataCacheOnLoad,
                                                                 &decoder);
            if (FAILED(result) || decoder == nullptr)
            {
                error = "WIC 打开图片失败（HRESULT " + describeHResult(result) +
                        "）：" + path.filename().string();
                releaseCom(decoder);
                return false;
            }

            result = decoder->GetFrame(0, &frame);
            releaseCom(decoder);

            if (FAILED(result) || frame == nullptr)
            {
                error = "WIC 取首帧失败（HRESULT " + describeHResult(result) + "）";
                return false;
            }
            return true;
        }
    } // namespace

    bool decodeImageFile(const std::string& utf8Path, DecodedImage& image, std::string& error)
    {
        image = DecodedImage{};
        error.clear();

        if (utf8Path.empty())
        {
            error = "贴图路径为空";
            return false;
        }

        std::error_code fileError;
        const std::filesystem::path path = std::filesystem::u8path(utf8Path);
        if (!std::filesystem::exists(path, fileError))
        {
            error = "贴图文件不存在";
            return false;
        }

        ComScope com;
        IWICImagingFactory* factory = nullptr;
        if (!createFactory(factory, error))
        {
            return false;
        }

        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;

        auto cleanup = [&]()
        {
            releaseCom(converter);
            releaseCom(frame);
            releaseCom(factory);
        };

        if (!createFrame(path, factory, frame, error))
        {
            cleanup();
            return false;
        }

        UINT width = 0;
        UINT height = 0;
        HRESULT result = frame->GetSize(&width, &height);
        if (FAILED(result) || width == 0 || height == 0)
        {
            error = "WIC 取尺寸失败（HRESULT " + describeHResult(result) + "）";
            cleanup();
            return false;
        }

        // 上限保护：这类 2D 预览没必要支持超大图，超过就当作失败走默认纹理
        constexpr UINT kMaxDimension = 8192;
        if (width > kMaxDimension || height > kMaxDimension)
        {
            error = "图片尺寸超出预览上限（8192）";
            cleanup();
            return false;
        }

        result = factory->CreateFormatConverter(&converter);
        if (FAILED(result) || converter == nullptr)
        {
            error = "WIC 创建格式转换器失败（HRESULT " + describeHResult(result) + "）";
            cleanup();
            return false;
        }

        // 统一到 32bpp RGBA：与 vk::Format::eR8G8B8A8Unorm 的内存布局一致，不需要再换像素
        result = converter->Initialize(frame,
                                       GUID_WICPixelFormat32bppRGBA,
                                       WICBitmapDitherTypeNone,
                                       nullptr,
                                       0.0,
                                       WICBitmapPaletteTypeCustom);
        if (FAILED(result))
        {
            error = "WIC 像素格式转换初始化失败（HRESULT " + describeHResult(result) + "）";
            cleanup();
            return false;
        }

        image.width = static_cast<std::uint32_t>(width);
        image.height = static_cast<std::uint32_t>(height);
        image.pixels.resize(static_cast<std::size_t>(width) * height * 4);

        result = converter->CopyPixels(nullptr,
                                       width * 4,
                                       static_cast<UINT>(image.pixels.size()),
                                       image.pixels.data());
        cleanup();

        if (FAILED(result))
        {
            error = "WIC 拷贝像素失败（HRESULT " + describeHResult(result) + "）";
            image = DecodedImage{};
            return false;
        }

        return image.valid();
    }

    bool probeImageSize(const std::string& utf8Path, std::uint32_t& width, std::uint32_t& height)
    {
        width = 0;
        height = 0;

        DecodedImage probe;
        std::string error;
        if (!decodeImageFile(utf8Path, probe, error))
        {
            return false;
        }

        width = probe.width;
        height = probe.height;
        return true;
    }
} // namespace vk::engine