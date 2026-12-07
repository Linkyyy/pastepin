#include "pastepin.hpp"

#include <shobjidl.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>

namespace pastepin {
namespace {

void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        throw std::runtime_error(operation);
    }
}

template<class T>
struct ReleaseCom {
    void operator()(T* object) const { object->Release(); }
};

template<class T>
using Com = std::unique_ptr<T, ReleaseCom<T>>;

class Apartment {
public:
    Apartment() : result_(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {
        if (result_ != RPC_E_CHANGED_MODE) {
            check(result_, "无法初始化 Windows 图像组件。");
        }
    }

    ~Apartment() {
        if (SUCCEEDED(result_)) {
            CoUninitialize();
        }
    }

    Apartment(const Apartment&) = delete;
    Apartment& operator=(const Apartment&) = delete;

private:
    HRESULT result_;
};

class Clipboard {
public:
    Clipboard() {
        window_ = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0,
                                  HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window_) {
            throw std::runtime_error("无法打开剪贴板。");
        }
        for (int attempt = 0; attempt < 4; ++attempt) {
            if (OpenClipboard(window_)) {
                return;
            }
            if (attempt < 3) {
                Sleep(30);
            }
        }
        DestroyWindow(window_);
        throw std::runtime_error("剪贴板正在使用中，请稍后再试。");
    }

    ~Clipboard() {
        CloseClipboard();
        DestroyWindow(window_);
    }

    Clipboard(const Clipboard&) = delete;
    Clipboard& operator=(const Clipboard&) = delete;

private:
    HWND window_ = nullptr;
};

struct FreeGlobal {
    void operator()(void* value) const { GlobalFree(value); }
};

using ClipboardMemory = std::unique_ptr<void, FreeGlobal>;

ClipboardMemory allocate_clipboard(size_t bytes) {
    ClipboardMemory memory(GlobalAlloc(GMEM_MOVEABLE, bytes));
    if (!memory) {
        throw std::runtime_error("无法分配剪贴板内存。");
    }
    return memory;
}

void put_clipboard(UINT format, ClipboardMemory memory) {
    Clipboard clipboard;
    if (!EmptyClipboard() || !SetClipboardData(format, memory.get())) {
        throw std::runtime_error("无法写入剪贴板。");
    }
    memory.release();
}

size_t pixel_count(const Image& image) {
    if (image.width <= 0 || image.height <= 0) {
        throw std::runtime_error("图像尺寸无效。");
    }
    const size_t count = size_t(image.width) * image.height;
    if (count != image.pixels.size() || count > std::numeric_limits<UINT>::max() / sizeof(uint32_t)) {
        throw std::runtime_error("图像尺寸无效或超出保存限制。");
    }
    return count;
}

struct OutputFile {
    std::wstring name;
    bool png = true;
};

OutputFile choose_output(HWND owner, bool png_only) {
    IFileSaveDialog* raw_dialog = nullptr;
    check(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER,
                           IID_IFileSaveDialog, reinterpret_cast<void**>(&raw_dialog)),
          "无法打开保存对话框。");
    Com<IFileSaveDialog> dialog(raw_dialog);

    const COMDLG_FILTERSPEC formats[] = {{L"PNG 图像", L"*.png"}, {L"JPEG 图像", L"*.jpg;*.jpeg"}};
    check(dialog->SetFileTypes(png_only ? 1 : 2, formats), "无法设置图像文件格式。");
    check(dialog->SetDefaultExtension(L"png"), "无法设置图像文件扩展名。");
    check(dialog->SetOptions(FOS_FORCEFILESYSTEM | FOS_STRICTFILETYPES | FOS_PATHMUSTEXIST |
                             FOS_OVERWRITEPROMPT | FOS_NOCHANGEDIR), "无法配置保存对话框。");
    check(dialog->SetTitle(L"保存图像"), "无法配置保存对话框。");

    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t default_name[48]{};
    std::swprintf(default_name, 48, L"Pastepin-%04u%02u%02u-%02u%02u%02u",
                  unsigned(now.wYear), unsigned(now.wMonth), unsigned(now.wDay),
                  unsigned(now.wHour), unsigned(now.wMinute), unsigned(now.wSecond));
    check(dialog->SetFileName(default_name), "无法设置默认文件名。");
    const auto show = dialog->Show(owner);
    if (show == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
        return {};
    }
    check(show, "无法完成保存对话框。");

    IShellItem* raw_item = nullptr;
    check(dialog->GetResult(&raw_item), "无法获取保存路径。");
    Com<IShellItem> item(raw_item);
    wchar_t* raw_path = nullptr;
    check(item->GetDisplayName(SIGDN_FILESYSPATH, &raw_path), "无法获取保存路径。");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw_path, CoTaskMemFree);
    std::wstring name(path.get());
    std::wstring extension;
    if (const auto dot = name.find_last_of(L'.'); dot != std::wstring::npos) {
        extension = name.substr(dot);
        std::transform(extension.begin(), extension.end(), extension.begin(), [](wchar_t letter) {
            return static_cast<wchar_t>(std::towlower(letter));
        });
    }
    const bool png = png_only || (extension != L".jpg" && extension != L".jpeg");
    return {std::move(name), png};
}

class PendingImageFile {
public:
    explicit PendingImageFile(const std::wstring& target) {
        GUID id{};
        check(CoCreateGuid(&id), "无法创建图像临时文件。");
        wchar_t guid[40]{};
        if (!StringFromGUID2(id, guid, 40)) {
            throw std::runtime_error("无法创建图像临时文件。");
        }
        const auto separator = target.find_last_of(L"\\/");
        if (separator != std::wstring::npos) path_.assign(target, 0, separator + 1);
        path_.append(L".Pastepin-").append(guid).append(L".tmp");
        const HANDLE handle = CreateFileW(path_.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                          FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) {
            throw std::runtime_error("无法创建图像临时文件。请检查目标目录权限。");
        }
        CloseHandle(handle);
    }

    ~PendingImageFile() {
        if (!path_.empty()) {
            DeleteFileW(path_.c_str());
        }
    }

    PendingImageFile(const PendingImageFile&) = delete;
    PendingImageFile& operator=(const PendingImageFile&) = delete;

    const std::wstring& path() const { return path_; }

    void move_to(const std::wstring& target) {
        if (!MoveFileExW(path_.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw std::runtime_error("无法写入所选文件。请检查文件占用和目标目录权限。");
        }
        path_.clear();
    }

private:
    std::wstring path_;
};

void encode_image(const std::wstring& path, const Image& image, UINT count, bool png) {
    IWICImagingFactory* raw_factory = nullptr;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                           IID_IWICImagingFactory, reinterpret_cast<void**>(&raw_factory)),
          "无法初始化 Windows 图像编码器。");
    Com<IWICImagingFactory> factory(raw_factory);

    IWICStream* raw_stream = nullptr;
    check(factory->CreateStream(&raw_stream), "无法创建图像文件流。");
    Com<IWICStream> stream(raw_stream);
    check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "无法打开图像文件流。");

    IWICBitmapEncoder* raw_encoder = nullptr;
    check(factory->CreateEncoder(png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, &raw_encoder),
          "无法创建图像编码器。");
    Com<IWICBitmapEncoder> encoder(raw_encoder);
    check(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache), "无法启动图像编码器。");

    IWICBitmapFrameEncode* raw_frame = nullptr;
    IPropertyBag2* raw_options = nullptr;
    check(encoder->CreateNewFrame(&raw_frame, &raw_options), "无法创建图像帧。");
    Com<IWICBitmapFrameEncode> frame(raw_frame);
    Com<IPropertyBag2> options(raw_options);
    if (!png && options) {
        PROPBAG2 property{};
        wchar_t quality_name[] = L"ImageQuality";
        property.pstrName = quality_name;
        VARIANT quality{};
        quality.vt = VT_R4;
        quality.fltVal = 0.92f;
        check(options->Write(1, &property, &quality), "无法设置 JPEG 质量。");
    }
    check(frame->Initialize(options.get()), "无法启动图像帧编码。");
    check(frame->SetSize(image.width, image.height), "无法设置图像尺寸。");
    auto format = GUID_WICPixelFormat24bppBGR;
    check(frame->SetPixelFormat(&format), "不支持图像编码像素格式。");

    IWICBitmap* raw_bitmap = nullptr;
    check(factory->CreateBitmapFromMemory(image.width, image.height, GUID_WICPixelFormat32bppBGR,
                                          UINT(image.width) * sizeof(uint32_t), count * sizeof(uint32_t),
                                          reinterpret_cast<BYTE*>(const_cast<uint32_t*>(image.pixels.data())),
                                          &raw_bitmap), "无法读取图像像素。");
    Com<IWICBitmap> bitmap(raw_bitmap);

    IWICFormatConverter* raw_converter = nullptr;
    check(factory->CreateFormatConverter(&raw_converter), "无法创建像素格式转换器。");
    Com<IWICFormatConverter> converter(raw_converter);
    check(converter->Initialize(bitmap.get(), format, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom), "无法转换图像像素。");
    check(frame->WriteSource(converter.get(), nullptr), "无法写入图像帧。");
    check(frame->Commit(), "无法完成图像帧编码。");
    check(encoder->Commit(), "无法完成图像文件保存。");
}

} // namespace

void copy_image(const Image& image) {
    const size_t count = pixel_count(image);
    auto memory = allocate_clipboard(sizeof(BITMAPINFOHEADER) + count * sizeof(uint32_t));
    auto* buffer = static_cast<BYTE*>(GlobalLock(memory.get()));
    if (!buffer) {
        throw std::runtime_error("无法写入剪贴板内存。");
    }

    BITMAPINFOHEADER header{};
    header.biSize = sizeof(header);
    header.biWidth = image.width;
    header.biHeight = image.height;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(count * sizeof(uint32_t));
    std::memcpy(buffer, &header, sizeof(header));
    const size_t stride = size_t(image.width) * sizeof(uint32_t);
    for (int y = 0; y < image.height; ++y) {
        std::memcpy(buffer + sizeof(header) + size_t(y) * stride,
                    image.pixels.data() + size_t(image.height - 1 - y) * image.width, stride);
    }
    GlobalUnlock(memory.get());
    put_clipboard(CF_DIB, std::move(memory));
}

void copy_text(const std::wstring& text) {
    const size_t size = (text.size() + 1) * sizeof(wchar_t);
    auto memory = allocate_clipboard(size);
    auto* buffer = GlobalLock(memory.get());
    if (!buffer) {
        throw std::runtime_error("无法写入剪贴板内存。");
    }
    std::memcpy(buffer, text.c_str(), size);
    GlobalUnlock(memory.get());
    put_clipboard(CF_UNICODETEXT, std::move(memory));
}

bool save_image(HWND owner, const Image& image, bool png_only) {
    const auto count = pixel_count(image);
    Apartment apartment;
    const auto output = choose_output(owner, png_only);
    if (output.name.empty()) {
        return false;
    }
    PendingImageFile pending(output.name);
    encode_image(pending.path(), image, static_cast<UINT>(count), output.png);
    pending.move_to(output.name);
    return true;
}

} // namespace pastepin
