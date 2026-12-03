/*
 * The app icon, drawn with GDI+ exactly like the Ubuntu app's icon
 * (linux/data/icons/.../com.webcamdroid.WebCamDroid.svg): a blue rounded
 * square with the Material Symbols "linked_camera" glyph in white (Apache
 * License 2.0, Google). "live" adds a red dot, for the tray icon while
 * streaming. Used at run time and by mkicon.cpp to build app.ico.
 */
#pragma once

#include <windows.h>
#include <objidl.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
namespace Gdiplus {
using std::max;
using std::min;
}
#include <gdiplus.h>

/* Path data of the glyph on its 24x24 grid, copied from the Ubuntu SVG. */
static const char kLinkedCameraPath[] =
    "M12,13Zm8.65-6q0-1.950-1.350-3.300T16,2.350V1q2.5,0 4.250,1.750T22,7H20.650ZM18,7q0-0.820-0.590-1.410T16,5V3.650"
    "q1.380,0 2.340,0.980T19.350,7H18ZM4,21q-0.820,0-1.410-0.590T2,19V7Q2,6.180 2.590,5.590T4,5H7.150L9,3h6V5H9.880L8.050,"
    "7H4V19H20V8h2V19q0,0.820-0.590,1.410T20,21H4Zm8-3.500q1.880,0 3.190-1.310T16.500,13T15.190,9.810T12,8.500T8.810,9.810"
    "T7.500,13t1.310,3.190T12,17.500Zm0-2q-1.050,0-1.770-0.720T9.500,13t0.730-1.780T12,10.500t1.780,0.720T14.500,13t-0.720,"
    "1.780T12,15.500Z";

/*
 * Appends SVG path data to a GDI+ path. Supports the commands Material icons
 * use here: M L H V Q T Z, absolute and relative. Quadratic curves become
 * cubic Beziers.
 */
inline void AddSvgPath(Gdiplus::GraphicsPath &path, const char *d) {
    using Gdiplus::PointF;
    PointF cur(0, 0), start(0, 0), ctrl(0, 0);
    char cmd = 0, prev = 0;
    bool open = false;
    auto number = [&](float &v) {
        while (*d == ',' || isspace((unsigned char)*d)) d++;
        char *end;
        v = strtof(d, &end);
        bool ok = end != d;
        d = end;
        return ok;
    };
    auto quad = [&](PointF q, PointF p) {
        PointF c1(cur.X + 2.0f / 3 * (q.X - cur.X), cur.Y + 2.0f / 3 * (q.Y - cur.Y));
        PointF c2(p.X + 2.0f / 3 * (q.X - p.X), p.Y + 2.0f / 3 * (q.Y - p.Y));
        path.AddBezier(cur, c1, c2, p);
        ctrl = q;
        cur = p;
    };
    for (;;) {
        while (*d == ',' || isspace((unsigned char)*d)) d++;
        if (!*d) break;
        if (isalpha((unsigned char)*d)) cmd = *d++;
        else if (!cmd) break;
        bool rel = islower((unsigned char)cmd) != 0;
        float ox = rel ? cur.X : 0, oy = rel ? cur.Y : 0, x, y, x1, y1;
        switch (toupper((unsigned char)cmd)) {
        case 'Z':
            if (open) path.CloseFigure();
            open = false;
            cur = start;
            break;
        case 'M':
            if (!number(x) || !number(y)) return;
            path.StartFigure();
            open = true;
            cur = start = PointF(ox + x, oy + y);
            cmd = rel ? 'l' : 'L';   /* further pairs are line-tos */
            break;
        case 'L':
            if (!number(x) || !number(y)) return;
            path.AddLine(cur, PointF(ox + x, oy + y));
            cur = PointF(ox + x, oy + y);
            break;
        case 'H':
            if (!number(x)) return;
            path.AddLine(cur, PointF(ox + x, cur.Y));
            cur.X = ox + x;
            break;
        case 'V':
            if (!number(y)) return;
            path.AddLine(cur, PointF(cur.X, oy + y));
            cur.Y = oy + y;
            break;
        case 'Q':
            if (!number(x1) || !number(y1) || !number(x) || !number(y)) return;
            quad(PointF(ox + x1, oy + y1), PointF(ox + x, oy + y));
            break;
        case 'T': {
            if (!number(x) || !number(y)) return;
            bool smooth = toupper((unsigned char)prev) == 'Q' || toupper((unsigned char)prev) == 'T';
            PointF q = smooth ? PointF(2 * cur.X - ctrl.X, 2 * cur.Y - ctrl.Y) : cur;
            quad(q, PointF(ox + x, oy + y));
            break;
        }
        default: return;   /* not needed by this icon */
        }
        prev = cmd;
    }
}

inline void AddRoundRect(Gdiplus::GraphicsPath &p, float x, float y, float w, float h, float r) {
    float d = r * 2;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}

/* Draws on the SVG's 128-unit grid scaled to size x size pixels. The caller owns the bitmap. */
inline Gdiplus::Bitmap *DrawAppIcon(int size, bool live) {
    using namespace Gdiplus;
    auto *bmp = new Bitmap(size, size, PixelFormat32bppARGB);
    Graphics g(bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.Clear(Color(0, 0, 0, 0));
    g.ScaleTransform(size / 128.0f, size / 128.0f);

    /* Small sizes (tray, title bar) use more of the square so the glyph stays legible. */
    bool tiny = size <= 24;
    float m = tiny ? 2.0f : 8.0f, scale = tiny ? 4.2f : 3.2f;
    GraphicsPath bg;
    AddRoundRect(bg, m, m, 128 - 2 * m, 128 - 2 * m, tiny ? 22.0f : 26.0f);
    LinearGradientBrush grad(PointF(0, m), PointF(0, 128 - m), Color(255, 0x21, 0x96, 0xf3), Color(255, 0x19, 0x76, 0xd2));
    g.FillPath(&grad, &bg);

    GraphicsPath glyph(FillModeWinding);   /* SVG's default nonzero rule */
    AddSvgPath(glyph, kLinkedCameraPath);
    Matrix place;
    if (tiny) place.Translate(64 - 12 * scale, 64 - 11 * scale);   /* centre the glyph's 24x22 extent */
    else place.Translate(25.6f, 28.8f);                            /* as in the SVG */
    place.Scale(scale, scale);
    glyph.Transform(&place);
    SolidBrush white(Color(255, 255, 255, 255));
    g.FillPath(&white, &glyph);

    if (live) {
        SolidBrush ring(Color(255, 255, 255, 255)), dot(Color(255, 0xe5, 0x39, 0x35));
        g.FillEllipse(&ring, 76, 76, 50, 50);
        g.FillEllipse(&dot, 83, 83, 36, 36);
    }
    return bmp;
}

inline HICON MakeAppIcon(int size, bool live) {
    Gdiplus::Bitmap *bmp = DrawAppIcon(size, live);
    HICON icon = nullptr;
    bmp->GetHICON(&icon);
    delete bmp;
    return icon;
}
