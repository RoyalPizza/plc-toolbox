#include "screenshot.hpp"

#include "log.hpp"
#include "utf8.hpp"

#include <cstdint>
#include <cstdio>
#include <vector>

constexpr uint16_t BMP_MAGIC = 0x4D42; // "BM"
constexpr int BYTES_PER_PIXEL = 4;

static bool write_bmp(const char* path, const uint8_t* pixels, int width, int height, int pitch);

bool screenshot_save(ID3D11Device* device, ID3D11DeviceContext* context,
                     IDXGISwapChain* swap_chain, const char* path)
{
    ID3D11Texture2D* back_buffer = nullptr;
    if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
    {
        log_error("screenshot: can't get the back buffer");
        return false;
    }
    D3D11_TEXTURE2D_DESC description;
    back_buffer->GetDesc(&description);
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    if (FAILED(device->CreateTexture2D(&description, nullptr, &staging)))
    {
        back_buffer->Release();
        log_error("screenshot: can't create a staging texture");
        return false;
    }
    context->CopyResource(staging, back_buffer);
    back_buffer->Release();

    D3D11_MAPPED_SUBRESOURCE mapped;
    if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
    {
        staging->Release();
        log_error("screenshot: can't read the staging texture");
        return false;
    }
    bool saved = write_bmp(path, (const uint8_t*)mapped.pData, (int)description.Width,
                           (int)description.Height, (int)mapped.RowPitch);
    context->Unmap(staging, 0);
    staging->Release();
    return saved;
}

// RGBA rows, top first, as a 32-bit BMP (BGRA, bottom-up).
static bool write_bmp(const char* path, const uint8_t* pixels, int width, int height, int pitch)
{
    FILE* file = _wfopen(utf8_to_wide(path).c_str(), L"wb");
    if (file == nullptr)
    {
        log_error("screenshot: can't write %s", path);
        return false;
    }

    BITMAPINFOHEADER info = {};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = height;
    info.biPlanes = 1;
    info.biBitCount = BYTES_PER_PIXEL * 8;
    info.biCompression = BI_RGB;
    BITMAPFILEHEADER header = {};
    header.bfType = BMP_MAGIC;
    header.bfOffBits = sizeof(header) + sizeof(info);
    header.bfSize = header.bfOffBits + (DWORD)(width * height * BYTES_PER_PIXEL);

    bool ok = fwrite(&header, sizeof(header), 1, file) == 1;
    ok = fwrite(&info, sizeof(info), 1, file) == 1 && ok;
    std::vector<uint8_t> row((size_t)(width * BYTES_PER_PIXEL));
    for (int y = height - 1; y >= 0; y--)
    {
        const uint8_t* source = pixels + (size_t)y * (size_t)pitch;
        for (int x = 0; x < width * BYTES_PER_PIXEL; x += BYTES_PER_PIXEL)
        {
            row[x] = source[x + 2];
            row[x + 1] = source[x + 1];
            row[x + 2] = source[x];
            row[x + 3] = 255;
        }
        ok = fwrite(row.data(), row.size(), 1, file) == 1 && ok;
    }
    ok = fclose(file) == 0 && ok;
    if (!ok)
    {
        log_error("screenshot: can't write all of %s", path);
    }
    return ok;
}
