/* Build tool: writes app.ico (PNG images at the usual Windows icon sizes) from icon.h. */
#include "icon.h"

#include <cstdio>
#include <vector>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "ole32.lib")

static bool PngEncoder(CLSID *clsid) {
    UINT n = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&n, &size);
    std::vector<BYTE> buf(size);
    auto *codecs = (Gdiplus::ImageCodecInfo *)buf.data();
    if (!size || Gdiplus::GetImageEncoders(n, size, codecs) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < n; i++)
        if (!wcscmp(codecs[i].MimeType, L"image/png")) {
            *clsid = codecs[i].Clsid;
            return true;
        }
    return false;
}

static bool Png(int size, CLSID enc, std::vector<BYTE> &out) {
    Gdiplus::Bitmap *bmp = DrawAppIcon(size, false);
    IStream *stream = nullptr;
    bool ok = SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) && bmp->Save(stream, &enc) == Gdiplus::Ok;
    delete bmp;
    if (ok) {
        STATSTG st;
        LARGE_INTEGER zero = {};
        ok = SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) && SUCCEEDED(stream->Seek(zero, STREAM_SEEK_SET, nullptr));
        ULONG got = 0;
        if (ok) {
            out.resize((size_t)st.cbSize.QuadPart);
            ok = SUCCEEDED(stream->Read(out.data(), (ULONG)out.size(), &got)) && got == out.size();
        }
    }
    if (stream) stream->Release();
    return ok;
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 2 && argc != 3) {
        fwprintf(stderr, L"usage: mkicon <out.ico> [preview.png]\n");
        return 2;
    }
    ULONG_PTR token;
    Gdiplus::GdiplusStartupInput input;
    Gdiplus::GdiplusStartup(&token, &input, nullptr);
    CLSID enc;
    if (argc == 3 && PngEncoder(&enc)) {   /* every size, then the live tray variants, on grey */
        Gdiplus::Bitmap sheet(560, 270, PixelFormat32bppARGB);
        {
            Gdiplus::Graphics g(&sheet);
            g.Clear(Gdiplus::Color(255, 0xe8, 0xe8, 0xe8));
            int x = 4;
            for (int s : { 256, 64, 48, 32, 24, 16 }) {
                Gdiplus::Bitmap *b = DrawAppIcon(s, false);
                g.DrawImage(b, x, 4, s, s);
                delete b;
                x += s + 8;
            }
            x = 268;
            for (int s : { 32, 24, 16 }) {
                Gdiplus::Bitmap *b = DrawAppIcon(s, true);
                g.DrawImage(b, x, 80, s, s);
                delete b;
                x += s + 8;
            }
        }
        sheet.Save(argv[2], &enc);
    }
    const int sizes[] = { 16, 20, 24, 32, 40, 48, 64, 256 };
    const int count = (int)(sizeof sizes / sizeof sizes[0]);
    std::vector<std::vector<BYTE>> images(count);
    bool ok = PngEncoder(&enc);
    for (int i = 0; ok && i < count; i++) ok = Png(sizes[i], enc, images[i]);
    Gdiplus::GdiplusShutdown(token);
    if (!ok) {
        fwprintf(stderr, L"mkicon: could not render the icon\n");
        return 1;
    }

    FILE *f = nullptr;
    if (_wfopen_s(&f, argv[1], L"wb") || !f) {
        fwprintf(stderr, L"mkicon: cannot write %s\n", argv[1]);
        return 1;
    }
    auto u16 = [&](unsigned v) { fputc(v & 0xff, f); fputc(v >> 8 & 0xff, f); };
    auto u32 = [&](unsigned v) { u16(v & 0xffff); u16(v >> 16); };
    u16(0);   /* ICONDIR */
    u16(1);
    u16(count);
    unsigned offset = 6 + 16 * count;
    for (int i = 0; i < count; i++) {   /* ICONDIRENTRY: 256 is written as 0 */
        fputc(sizes[i] & 0xff, f);
        fputc(sizes[i] & 0xff, f);
        fputc(0, f);
        fputc(0, f);
        u16(1);
        u16(32);
        u32((unsigned)images[i].size());
        u32(offset);
        offset += (unsigned)images[i].size();
    }
    for (auto &img : images) fwrite(img.data(), 1, img.size(), f);
    return fclose(f) ? 1 : 0;
}
