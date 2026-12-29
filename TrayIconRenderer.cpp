#include "pch.h"
#include "TrayIconRenderer.h"
#include "MaterialColor.h"

#include <gdiplus.h>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "gdiplus.lib")

namespace MyFinderBattery
{
    namespace
    {
        using namespace Gdiplus;

        bool EnsureGdiplus()
        {
            static GdiplusStartupInput input;
            static ULONG_PTR token = 0;
            static bool ready = GdiplusStartup(&token, &input, nullptr) == Ok;
            return ready;
        }

        bool SystemUsesLightTheme()
        {
            // 每次重绘都读注册表没必要，主题切换有延迟也能接受。
            static bool cached = false;
            static uint64_t cachedTick = 0;
            uint64_t now = GetTickCount64();
            if (cachedTick != 0 && now - cachedTick < 5000)
            {
                return cached;
            }

            DWORD light = 0;
            DWORD size = sizeof(light);
            cached = RegGetValueW(HKEY_CURRENT_USER,
                L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) == ERROR_SUCCESS &&
                light != 0;
            cachedTick = now;
            return cached;
        }

        Color LevelColor(int percent, bool dark)
        {
            // 托盘图标跟随 M3 主题色：正常=主色，中等=第三色，低电量=错误色。
            auto const& scheme = ::MyFinderBattery::Material::Current(dark);
            auto toColor = [](::MyFinderBattery::Material::Rgba const& c)
            {
                return Color(c.A, c.R, c.G, c.B);
            };
            if (percent < 0)
            {
                return toColor(scheme.OnSurfaceVariant);
            }
            if (percent < 20)
            {
                return toColor(scheme.Error);
            }
            if (percent < 50)
            {
                return toColor(scheme.Tertiary);
            }
            return toColor(scheme.Primary);
        }

        // 与 LevelColor 配对的 on 色（M3 的 onPrimary / onTertiary / onError）。
        Color LevelOnColor(int percent, bool dark)
        {
            auto const& scheme = ::MyFinderBattery::Material::Current(dark);
            auto toColor = [](::MyFinderBattery::Material::Rgba const& c)
            {
                return Color(c.A, c.R, c.G, c.B);
            };
            if (percent < 0)
            {
                // 未知电量：底色是 onSurfaceVariant 的灰，文字用 surface 才看得见。
                return toColor(scheme.Surface);
            }
            if (percent < 20)
            {
                return toColor(scheme.OnError);
            }
            if (percent < 50)
            {
                return toColor(scheme.OnTertiary);
            }
            return toColor(scheme.OnPrimary);
        }

        void AddRoundRect(GraphicsPath& path, float x, float y, float width, float height, float radius)
        {
            float d = std::max(0.01f, std::min(radius * 2.0f, std::min(width, height)));
            path.AddArc(x, y, d, d, 180.0f, 90.0f);
            path.AddArc(x + width - d, y, d, d, 270.0f, 90.0f);
            path.AddArc(x + width - d, y + height - d, d, d, 0.0f, 90.0f);
            path.AddArc(x, y + height - d, d, d, 90.0f, 90.0f);
            path.CloseFigure();
        }

        void FillRoundRect(Graphics& graphics, RectF const& rect, float radius, Color color)
        {
            GraphicsPath path(FillModeAlternate);
            AddRoundRect(path, rect.X, rect.Y, rect.Width, rect.Height, radius);
            SolidBrush brush(color);
            graphics.FillPath(&brush, &path);
        }

        // 用 SourceCopy 把细节挖成透明，保留任务栏/托盘底色，避免猜测背景色。
        void PunchRoundRect(Graphics& graphics, RectF const& rect, float radius)
        {
            GraphicsState state = graphics.Save();
            graphics.SetCompositingMode(CompositingModeSourceCopy);
            GraphicsPath path(FillModeAlternate);
            AddRoundRect(path, rect.X, rect.Y, rect.Width, rect.Height, radius);
            SolidBrush brush(Color(0, 0, 0, 0));
            graphics.FillPath(&brush, &path);
            graphics.Restore(state);
        }

        void PunchEllipse(Graphics& graphics, RectF const& rect)
        {
            GraphicsState state = graphics.Save();
            graphics.SetCompositingMode(CompositingModeSourceCopy);
            SolidBrush brush(Color(0, 0, 0, 0));
            graphics.FillEllipse(&brush, rect);
            graphics.Restore(state);
        }

        void DrawDeviceSymbol(Graphics& graphics, std::wstring const& kind, RectF const& rect, Color color)
        {
            GraphicsState state = graphics.Save();
            graphics.TranslateTransform(rect.X, rect.Y);
            graphics.ScaleTransform(rect.Width / 20.0f, rect.Height / 20.0f);

            if (kind == L"mouse")
            {
                // M3E 实心圆角轮廓，滚轮槽用透明镂空。
                FillRoundRect(graphics, RectF(4.0f, 1.5f, 12.0f, 17.0f), 6.0f, color);
                PunchRoundRect(graphics, RectF(9.1f, 3.8f, 1.8f, 3.4f), 0.9f);
            }
            else if (kind == L"headset")
            {
                Pen band(color, 3.2f);
                band.SetStartCap(LineCapRound);
                band.SetEndCap(LineCapRound);
                graphics.DrawArc(&band, 3.0f, 2.0f, 14.0f, 14.0f, 180.0f, 180.0f);
                FillRoundRect(graphics, RectF(2.2f, 8.8f, 4.3f, 8.6f), 2.15f, color);
                FillRoundRect(graphics, RectF(13.5f, 8.8f, 4.3f, 8.6f), 2.15f, color);
            }
            else if (kind == L"keyboard")
            {
                FillRoundRect(graphics, RectF(1.0f, 4.0f, 18.0f, 13.0f), 3.2f, color);
                // 圆心 6/10/14，与键盘主体（中心 10）和空格条同轴。
                for (int column = 0; column < 3; ++column)
                {
                    PunchRoundRect(graphics, RectF(5.1f + column * 4.0f, 7.0f, 1.8f, 1.8f), 0.9f);
                }
                PunchRoundRect(graphics, RectF(5.0f, 12.3f, 10.0f, 1.7f), 0.85f);
            }
            else if (kind == L"gamepad")
            {
                GraphicsPath shape(FillModeAlternate);
                shape.AddBezier(6.0f, 5.0f, 3.5f, 5.0f, 3.0f, 7.0f, 2.5f, 9.0f);
                shape.AddBezier(2.5f, 9.0f, 1.0f, 14.0f, 1.5f, 16.0f, 3.5f, 16.0f);
                shape.AddBezier(3.5f, 16.0f, 5.0f, 16.0f, 6.0f, 13.0f, 7.5f, 13.0f);
                shape.AddLine(7.5f, 13.0f, 12.5f, 13.0f);
                shape.AddBezier(12.5f, 13.0f, 14.0f, 13.0f, 15.0f, 16.0f, 16.5f, 16.0f);
                shape.AddBezier(16.5f, 16.0f, 18.5f, 16.0f, 19.0f, 14.0f, 17.5f, 9.0f);
                shape.AddBezier(17.5f, 9.0f, 17.0f, 7.0f, 16.5f, 5.0f, 14.0f, 5.0f);
                shape.AddBezier(14.0f, 5.0f, 11.0f, 5.8f, 9.0f, 5.8f, 6.0f, 5.0f);
                shape.CloseFigure();
                SolidBrush brush(color);
                graphics.FillPath(&brush, &shape);
                PunchRoundRect(graphics, RectF(4.2f, 8.0f, 4.6f, 1.6f), 0.8f);
                PunchRoundRect(graphics, RectF(5.7f, 6.5f, 1.6f, 4.6f), 0.8f);
                PunchEllipse(graphics, RectF(11.9f, 8.8f, 1.8f, 1.8f));
                PunchEllipse(graphics, RectF(14.4f, 7.0f, 1.8f, 1.8f));
            }
            else
            {
                // 未知设备类型 / 尚无设备：实心电池 + 圆角端点，内部挖一条波浪呼应主图标。
                FillRoundRect(graphics, RectF(1.5f, 5.0f, 15.5f, 10.0f), 3.2f, color);
                FillRoundRect(graphics, RectF(17.3f, 8.0f, 1.7f, 4.0f), 0.85f, color);
                PointF wave[24]{};
                for (int index = 0; index < 24; ++index)
                {
                    float t = index / 23.0f;
                    wave[index] = PointF(4.0f + t * 11.0f,
                        10.0f + 1.7f * std::sin(t * 2.0f * 3.14159265f));
                }
                GraphicsState punch = graphics.Save();
                graphics.SetCompositingMode(CompositingModeSourceCopy);
                Pen wavePen(Color(0, 0, 0, 0), 1.8f);
                wavePen.SetStartCap(LineCapRound);
                wavePen.SetEndCap(LineCapRound);
                graphics.DrawLines(&wavePen, wave, 24);
                graphics.Restore(punch);
            }

            graphics.Restore(state);
        }
    }

    namespace
    {
        // -1 = 跟随系统，0 = 浅色，1 = 深色。由 MainWindow 按 ThemeMode 设置。
        int g_trayDarkMode = -1;

        bool TrayDark()
        {
            return g_trayDarkMode < 0 ? !SystemUsesLightTheme() : g_trayDarkMode == 1;
        }
    }

    void SetTrayDarkMode(int mode)
    {
        g_trayDarkMode = mode < 0 ? -1 : (mode > 0 ? 1 : 0);
    }

    bool SystemUsesLightThemeCached()
    {
        return !TrayDark();
    }

    HICON RenderTrayDeviceIcon(std::wstring const& kind, int percent, bool charging)
    {
        return RenderTrayDeviceIconSized(kind, percent, charging,
            static_cast<int>(GetSystemMetrics(SM_CXSMICON)));
    }

    HICON RenderTrayDeviceIconSized(std::wstring const& kind, int percent, bool charging, int requestedSize)
    {
        if (!EnsureGdiplus())
        {
            return nullptr;
        }

        const int size = std::max(16, std::min(256, requestedSize));
        const int canvas = size * 4;
        const bool dark = TrayDark();
        const Color gray = LevelColor(-1, dark);

        Bitmap large(canvas, canvas, PixelFormat32bppPARGB);
        {
            Graphics graphics(&large);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            graphics.SetPixelOffsetMode(PixelOffsetModeHighQuality);
            graphics.Clear(Color(0, 0, 0, 0));
            graphics.ScaleTransform(static_cast<REAL>(canvas) / 32.0f, static_cast<REAL>(canvas) / 32.0f);

            const Color foreground = dark ? Color(244, 246, 248) : Color(27, 36, 48);
            const Color symbol = percent >= 0 ? foreground : gray;

            // 去掉底部电量条后，设备图形可以放大到接近整宽。
            DrawDeviceSymbol(graphics, kind, RectF(1.8f, 0.5f, 28.4f, 25.0f), symbol);

            if (charging)
            {
                // 小尺寸下圆环和闪电都读不出来，只留一颗实心电量色圆点。
                SolidBrush marker(LevelColor(percent, dark));
                graphics.FillEllipse(&marker, 24.2f, 1.6f, 6.0f, 6.0f);
            }
        }

        Bitmap result(size, size, PixelFormat32bppPARGB);
        {
            Graphics graphics(&result);
            graphics.SetCompositingMode(CompositingModeSourceCopy);
            graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            graphics.SetPixelOffsetMode(PixelOffsetModeHighQuality);
            ImageAttributes attributes;
            attributes.SetWrapMode(WrapModeTileFlipXY);
            graphics.DrawImage(&large, Rect(0, 0, size, size), 0, 0, canvas, canvas, UnitPixel, &attributes);

            graphics.SetCompositingMode(CompositingModeSourceOver);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);

            if (kind.empty())
            {
                // 电池轮廓里已经有三颗圆点，底部不再叠加状态点。
            }
            else if (percent < 0)
            {
                // 未知电量：不再画一条空轨道横线（小尺寸下像把设备“切断”），
                // 改用设备下方的三颗圆点，表达“尚未读到电量”。
                SolidBrush dotBrush(gray);
                const float dot = std::max(1.4f, static_cast<float>(size) * 0.10f);
                const float step = dot * 2.05f;
                const float centerX = size / 2.0f;
                const float centerY = static_cast<float>(size - 1) - dot / 2.0f;
                for (int index = -1; index <= 1; ++index)
                {
                    const float x = centerX + index * step - dot / 2.0f;
                    graphics.FillEllipse(&dotBrush, x, centerY - dot / 2.0f, dot, dot);
                }
            }
            else
            {
                // 底部胶囊电量条：12% 高（16px 下 2px），轨道更淡让电量色突出。
                const float barHeight = std::max(2.0f, std::min(4.0f,
                    static_cast<float>(std::lround(size * 0.12f))));
                const float barWidth = static_cast<float>(size - 2);
                const float barTop = static_cast<float>(size - 1) - barHeight;
                const float barRadius = barHeight / 2.0f;
                GraphicsPath track(FillModeAlternate);
                AddRoundRect(track, 1.0f, barTop, barWidth, barHeight, barRadius);
                SolidBrush trackBrush(Color(64, gray.GetR(), gray.GetG(), gray.GetB()));
                graphics.FillPath(&trackBrush, &track);

                if (percent > 0)
                {
                    const float filled = std::max(1.0f, barWidth * std::min(100, percent) / 100.0f);
                    GraphicsPath fill(FillModeAlternate);
                    AddRoundRect(fill, 1.0f, barTop, filled, barHeight, barRadius);
                    Color level = LevelColor(percent, dark);
                    SolidBrush fillBrush(level);
                    graphics.FillPath(&fillBrush, &fill);
                }
            }
        }

        for (int pixel = 0; pixel < size; ++pixel)
        {
            result.SetPixel(pixel, 0, Color(0, 0, 0, 0));
            result.SetPixel(pixel, size - 1, Color(0, 0, 0, 0));
            result.SetPixel(0, pixel, Color(0, 0, 0, 0));
            result.SetPixel(size - 1, pixel, Color(0, 0, 0, 0));
        }

        HICON icon = nullptr;
        result.GetHICON(&icon);
        return icon;
    }

    HICON RenderTrayNumberIcon(int percent, bool approximate, bool charging, bool wavy)
    {
        if (!EnsureGdiplus())
        {
            return nullptr;
        }

        const int size = std::max(16, std::min(64, static_cast<int>(GetSystemMetrics(SM_CXSMICON))));
        const int canvas = size * 4;
        const bool dark = TrayDark();
        const Color level = LevelColor(percent, dark);
        const Color onLevel = LevelOnColor(percent, dark);

        Bitmap large(canvas, canvas, PixelFormat32bppPARGB);
        {
            Graphics graphics(&large);
            graphics.SetSmoothingMode(SmoothingModeAntiAlias);
            graphics.SetPixelOffsetMode(PixelOffsetModeHighQuality);
            graphics.Clear(Color(0, 0, 0, 0));
            graphics.ScaleTransform(static_cast<REAL>(canvas) / 32.0f, static_cast<REAL>(canvas) / 32.0f);

            // 波形模式下外缘是一圈正弦起伏的实心饼；圆形模式振幅为 0。
            constexpr double center = 16.0;
            constexpr double radius = 13.4;
            const double amplitude = wavy ? 0.85 : 0.0;
            constexpr double kPi = 3.14159265358979323846;

            GraphicsPath pie;
            {
                constexpr int steps = 160;
                std::vector<PointF> points(steps);
                for (int index = 0; index < steps; ++index)
                {
                    double angle = -kPi / 2.0 + 2.0 * kPi * index / steps;
                    double r = radius + amplitude * std::sin(7.0 * angle);
                    points[static_cast<size_t>(index)] = PointF(
                        static_cast<REAL>(center + r * std::cos(angle)),
                        static_cast<REAL>(center + r * std::sin(angle)));
                }
                pie.AddLines(points.data(), steps);
                pie.CloseFigure();
            }

            SolidBrush pieBrush(level);
            graphics.FillPath(&pieBrush, &pie);

            if (percent < 0)
            {
                Pen dash(onLevel, 2.3f);
                dash.SetStartCap(LineCapRound);
                dash.SetEndCap(LineCapRound);
                graphics.DrawLine(&dash, 9.5f, 16.2f, 13.5f, 16.2f);
                graphics.DrawLine(&dash, 18.5f, 16.2f, 22.5f, 16.2f);
            }
            else
            {
                std::wstring text = (approximate ? L"~" : L"") + std::to_wstring(percent);
                wchar_t const* familyName = L"Bahnschrift";
                {
                    FontFamily probe(L"Bahnschrift");
                    if (!probe.IsAvailable())
                    {
                        familyName = L"Segoe UI";
                    }
                }
                FontFamily family(familyName);
                StringFormat format;
                format.SetFormatFlags(StringFormatFlagsNoWrap);
                // 必须用 Winding：Alternate（奇偶）规则下，数字笔画自交的位置
                // 会被当成"洞"挖空，小尺寸下表现为局部缺色。
                GraphicsPath path(FillModeWinding);
                if (path.AddString(text.c_str(), static_cast<INT>(text.size()), &family,
                        FontStyleBold, 100.0f, PointF(0.0f, 0.0f), &format) == Ok)
                {
                    RectF bounds;
                    if (path.GetBounds(&bounds) == Ok && bounds.Width > 0 && bounds.Height > 0)
                    {
                        float targetHeight = text.size() >= 3 ? 11.0f : 14.0f;
                        float sy = targetHeight / bounds.Height;
                        float sx = std::min(sy, (text.size() >= 3 ? 20.0f : 18.0f) / bounds.Width);
                        float cx = charging ? 14.8f : 16.0f;
                        Matrix matrix;
                        matrix.Translate(cx, 16.2f);
                        matrix.Scale(sx, sy);
                        matrix.Translate(-bounds.X - bounds.Width / 2.0f, -bounds.Y - bounds.Height / 2.0f);
                        path.Transform(&matrix);
                        SolidBrush brush(onLevel);
                        graphics.FillPath(&brush, &path);
                    }
                }
            }

            if (charging)
            {
                // 充电标记：onColor 圆底 + 角色色闪电。
                SolidBrush marker(onLevel);
                graphics.FillEllipse(&marker, 24.8f, 1.2f, 7.2f, 7.2f);
                PointF bolt[] = {
                    { 29.0f, 2.1f }, { 26.0f, 6.0f }, { 28.0f, 6.0f },
                    { 27.1f, 9.0f }, { 30.2f, 5.0f }, { 28.2f, 5.0f },
                };
                SolidBrush boltBrush(level);
                graphics.FillPolygon(&boltBrush, bolt, 6);
            }
        }

        Bitmap result(size, size, PixelFormat32bppPARGB);
        {
            Graphics graphics(&result);
            graphics.SetCompositingMode(CompositingModeSourceCopy);
            graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            graphics.SetPixelOffsetMode(PixelOffsetModeHighQuality);
            ImageAttributes attributes;
            attributes.SetWrapMode(WrapModeTileFlipXY);
            graphics.DrawImage(&large, Rect(0, 0, size, size), 0, 0, canvas, canvas, UnitPixel, &attributes);
        }

        for (int pixel = 0; pixel < size; ++pixel)
        {
            result.SetPixel(pixel, 0, Color(0, 0, 0, 0));
            result.SetPixel(pixel, size - 1, Color(0, 0, 0, 0));
            result.SetPixel(0, pixel, Color(0, 0, 0, 0));
            result.SetPixel(size - 1, pixel, Color(0, 0, 0, 0));
        }

        HICON icon = nullptr;
        result.GetHICON(&icon);
        return icon;
    }
}
