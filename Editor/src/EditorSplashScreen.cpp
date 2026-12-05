#include "EditorSplashScreen.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>

namespace Kite {

#ifdef _WIN32
    namespace {
        constexpr UINT_PTR kSplashTimerId = 1u;
        constexpr UINT kSplashTimerIntervalMs = 30u;
        constexpr UINT kMsgCloseSplash = WM_APP + 101u;
        constexpr int kSplashWidth = 540;
        constexpr int kSplashHeight = 276;

        std::wstring Utf8ToWide(std::string_view text) {
            if (text.empty()) return {};
            const int len = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
            if (len <= 0) return {};
            std::wstring out(static_cast<size_t>(len), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), len);
            return out;
        }

        void FillSolidRectRGB(HDC hdc, const RECT& rc, COLORREF color) {
            HBRUSH brush = CreateSolidBrush(color);
            FillRect(hdc, &rc, brush);
            DeleteObject(brush);
        }

        void DrawRoundedFilledRect(HDC hdc, int x, int y, int w, int h, int radius, COLORREF fill, COLORREF border) {
            HBRUSH brush = CreateSolidBrush(fill);
            HPEN pen = CreatePen(PS_SOLID, 1, border);
            HGDIOBJ oldBrush = SelectObject(hdc, brush);
            HGDIOBJ oldPen = SelectObject(hdc, pen);
            RoundRect(hdc, x, y, x + w, y + h, radius, radius);
            SelectObject(hdc, oldBrush);
            SelectObject(hdc, oldPen);
            DeleteObject(brush);
            DeleteObject(pen);
        }

        COLORREF LerpColor(COLORREF a, COLORREF b, float t) {
            const float c = std::clamp(t, 0.0f, 1.0f);
            const int r = static_cast<int>(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * c);
            const int g = static_cast<int>(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * c);
            const int bl = static_cast<int>(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * c);
            return RGB(std::clamp(r, 0, 255), std::clamp(g, 0, 255), std::clamp(bl, 0, 255));
        }

        struct SplashPaintSnapshot {
            float DisplayedFraction = 0.0f;
            float TargetFraction = 0.0f;
            std::string ProjectLabel;
            std::string BackendLabel;
            std::string StageText;
            std::string DetailText;
            uint64_t CacheHits = 0;
            uint64_t Compiles = 0;
        };

        struct SplashWindowContext {
            EditorSplashScreen* Owner = nullptr;
            std::function<void(SplashPaintSnapshot&)> SnapshotFn;
            std::function<void()> TickAnimationFn;
        };

        void PaintSplash(HDC hdc, const RECT& clientRect, const SplashPaintSnapshot& snap) {
            const int w = clientRect.right - clientRect.left;
            const int h = clientRect.bottom - clientRect.top;

            // Background surface
            FillSolidRectRGB(hdc, clientRect, RGB(18, 19, 24));

            // Top accent gradient bar (4 px)
            const int accentSteps = 48;
            const COLORREF leftAccent = RGB(37, 99, 235);   // #2563EB
            const COLORREF rightAccent = RGB(56, 189, 248); // #38BDF8
            for (int i = 0; i < accentSteps; ++i) {
                const int x0 = (w * i) / accentSteps;
                const int x1 = (w * (i + 1)) / accentSteps;
                const float t = static_cast<float>(i) / static_cast<float>(accentSteps - 1);
                RECT strip{ x0, 0, x1, 4 };
                FillSolidRectRGB(hdc, strip, LerpColor(leftAccent, rightAccent, t));
            }

            // Crisp 1px outer frame
            {
                HPEN borderPen = CreatePen(PS_SOLID, 1, RGB(44, 48, 60));
                HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                HGDIOBJ oldPen = SelectObject(hdc, borderPen);
                Rectangle(hdc, 0, 0, w, h);
                SelectObject(hdc, oldBrush);
                SelectObject(hdc, oldPen);
                DeleteObject(borderPen);
            }

            // Geometric Kite emblem (top-left)
            const int emblemCx = 46;
            const int emblemCy = 52;
            {
                DrawRoundedFilledRect(hdc, emblemCx - 20, emblemCy - 20, 40, 40, 10, RGB(28, 34, 48), RGB(59, 130, 246));

                POINT kiteOuter[4] = {
                    { emblemCx, emblemCy - 13 },
                    { emblemCx + 11, emblemCy - 1 },
                    { emblemCx, emblemCy + 14 },
                    { emblemCx - 11, emblemCy - 1 }
                };
                HBRUSH diamondBrush = CreateSolidBrush(RGB(59, 130, 246));
                HPEN diamondPen = CreatePen(PS_SOLID, 1, RGB(147, 197, 253));
                HGDIOBJ oldBrush = SelectObject(hdc, diamondBrush);
                HGDIOBJ oldPen = SelectObject(hdc, diamondPen);
                Polygon(hdc, kiteOuter, 4);
                SelectObject(hdc, oldBrush);
                SelectObject(hdc, oldPen);
                DeleteObject(diamondBrush);
                DeleteObject(diamondPen);
            }

            SetBkMode(hdc, TRANSPARENT);

            HFONT titleFont = CreateFontW(-26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HFONT badgeFont = CreateFontW(-12, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HFONT subFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HFONT stageFont = CreateFontW(-14, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            HFONT pctFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

            // Title text
            {
                HGDIOBJ oldFont = SelectObject(hdc, titleFont);
                SetTextColor(hdc, RGB(244, 244, 246));
                RECT titleRc{ 82, 28, w - 26, 62 };
                DrawTextW(hdc, L"Kite Engine Editor", -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, oldFont);
            }

            // Subtitle / Project + Backend line
            {
                std::string metaLine = "Project: " + (snap.ProjectLabel.empty() ? std::string("Untitled") : snap.ProjectLabel);
                if (!snap.BackendLabel.empty()) {
                    metaLine += "   |   " + snap.BackendLabel;
                }
                const std::wstring wMeta = Utf8ToWide(metaLine);
                HGDIOBJ oldFont = SelectObject(hdc, subFont);
                SetTextColor(hdc, RGB(161, 168, 184));
                RECT metaRc{ 82, 60, w - 26, 82 };
                DrawTextW(hdc, wMeta.c_str(), -1, &metaRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                SelectObject(hdc, oldFont);
            }

            // Stage label + Percentage readout
            const float clampedFrac = std::clamp(snap.DisplayedFraction, 0.0f, 1.0f);
            const int pctInt = std::clamp(static_cast<int>(std::lround(clampedFrac * 100.0f)), 0, 100);
            wchar_t pctBuf[16]{};
            std::swprintf(pctBuf, 16, L"%d%%", pctInt);

            {
                HGDIOBJ oldFont = SelectObject(hdc, stageFont);
                SetTextColor(hdc, RGB(228, 230, 236));
                const std::wstring wStage = Utf8ToWide(snap.StageText);
                RECT stageRc{ 28, 148, w - 96, 174 };
                DrawTextW(hdc, wStage.c_str(), -1, &stageRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                SelectObject(hdc, oldFont);

                oldFont = SelectObject(hdc, pctFont);
                SetTextColor(hdc, RGB(96, 165, 250));
                RECT pctRc{ w - 94, 142, w - 28, 176 };
                DrawTextW(hdc, pctBuf, -1, &pctRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, oldFont);
            }

            // Progress bar track & gradient fill
            const int barX = 28;
            const int barY = 184;
            const int barW = w - 56;
            const int barH = 12;
            DrawRoundedFilledRect(hdc, barX, barY, barW, barH, 6, RGB(31, 34, 44), RGB(48, 53, 68));

            const int fillW = static_cast<int>(std::lround(static_cast<float>(barW - 2) * clampedFrac));
            if (fillW > 3) {
                const int segments = std::min(fillW, 28);
                for (int i = 0; i < segments; ++i) {
                    const int sx0 = barX + 1 + (fillW * i) / segments;
                    const int sx1 = barX + 1 + (fillW * (i + 1)) / segments;
                    const float t = (segments > 1) ? static_cast<float>(i) / static_cast<float>(segments - 1) : 0.0f;
                    RECT seg{ sx0, barY + 1, std::max(sx0 + 1, sx1), barY + barH - 1 };
                    FillSolidRectRGB(hdc, seg, LerpColor(RGB(37, 99, 235), RGB(56, 189, 248), t));
                }
            }

            // Bottom detail + shader cache summary badge
            {
                HGDIOBJ oldFont = SelectObject(hdc, subFont);
                SetTextColor(hdc, RGB(148, 155, 170));
                const std::wstring wDetail = Utf8ToWide(snap.DetailText);
                RECT detailRc{ 28, 206, w - 28, 228 };
                DrawTextW(hdc, wDetail.c_str(), -1, &detailRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                SelectObject(hdc, oldFont);
            }

            if (snap.CacheHits > 0 || snap.Compiles > 0) {
                char statsBuf[128]{};
                std::snprintf(statsBuf, sizeof(statsBuf),
                              "Shader Cache: %llu cached  |  %llu compiled",
                              static_cast<unsigned long long>(snap.CacheHits),
                              static_cast<unsigned long long>(snap.Compiles));
                const std::wstring wStats = Utf8ToWide(statsBuf);
                HGDIOBJ oldFont = SelectObject(hdc, badgeFont);
                SetTextColor(hdc, RGB(118, 126, 142));
                RECT statsRc{ 28, 238, w - 28, 260 };
                DrawTextW(hdc, wStats.c_str(), -1, &statsRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                SelectObject(hdc, oldFont);
            }

            DeleteObject(titleFont);
            DeleteObject(badgeFont);
            DeleteObject(subFont);
            DeleteObject(stageFont);
            DeleteObject(pctFont);
        }

        LRESULT CALLBACK SplashWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
            auto* ctx = reinterpret_cast<SplashWindowContext*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
            switch (msg) {
                case WM_CREATE: {
                    auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
                    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
                    return 0;
                }
                case WM_ERASEBKGND:
                    return 1;
                case WM_TIMER:
                    if (wParam == kSplashTimerId && ctx && ctx->TickAnimationFn) {
                        ctx->TickAnimationFn();
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                case kMsgCloseSplash:
                    DestroyWindow(hwnd);
                    return 0;
                case WM_PAINT: {
                    PAINTSTRUCT ps{};
                    HDC hdc = BeginPaint(hwnd, &ps);
                    RECT rc{};
                    GetClientRect(hwnd, &rc);
                    const int cw = rc.right - rc.left;
                    const int ch = rc.bottom - rc.top;
                    if (cw > 0 && ch > 0 && ctx && ctx->SnapshotFn) {
                        SplashPaintSnapshot snap{};
                        ctx->SnapshotFn(snap);
                        HDC memDC = CreateCompatibleDC(hdc);
                        HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw, ch);
                        HGDIOBJ oldBmp = SelectObject(memDC, memBmp);
                        PaintSplash(memDC, rc, snap);
                        BitBlt(hdc, 0, 0, cw, ch, memDC, 0, 0, SRCCOPY);
                        SelectObject(memDC, oldBmp);
                        DeleteObject(memBmp);
                        DeleteDC(memDC);
                    }
                    EndPaint(hwnd, &ps);
                    return 0;
                }
                case WM_DESTROY:
                    KillTimer(hwnd, kSplashTimerId);
                    PostQuitMessage(0);
                    return 0;
                default:
                    return DefWindowProcW(hwnd, msg, wParam, lParam);
            }
        }
    } // namespace
#endif

    EditorSplashScreen::~EditorSplashScreen() {
        Close();
    }

    void EditorSplashScreen::Start(std::string_view projectName, std::string_view backendName) {
        if (m_Started.exchange(true)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_State = State{};
            m_State.ProjectLabel = std::string(projectName);
            m_State.BackendLabel = std::string(backendName);
            m_State.StageText = "Initializing Kite Editor...";
            m_State.DetailText = "Starting graphics backend & shader cache...";
        }

#ifdef _WIN32
        m_ThreadReady.store(false, std::memory_order_release);
        m_Thread = std::thread(&EditorSplashScreen::ThreadMain, this);

        std::unique_lock<std::mutex> lock(m_Mutex);
        m_ReadyCv.wait_for(lock, std::chrono::milliseconds(1500), [this]() {
            return m_ThreadReady.load(std::memory_order_acquire);
        });
#endif
    }

    void EditorSplashScreen::SetProgress(float fraction, std::string_view stageText, std::string_view detailText) {
        if (!m_Started.load(std::memory_order_acquire)) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const float clamped = std::clamp(fraction, 0.0f, 1.0f);
            m_State.TargetFraction = std::max(m_State.TargetFraction, clamped);
            if (!stageText.empty()) {
                m_State.StageText = std::string(stageText);
            }
            if (!detailText.empty()) {
                m_State.DetailText = std::string(detailText);
            }
        }
#ifdef _WIN32
        if (HWND hwnd = static_cast<HWND>(m_Hwnd)) {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
#endif
    }

    void EditorSplashScreen::RecordShaderEvent(std::string_view shaderName, std::string_view entryPoint, bool cacheHit) {
        if (!m_Started.load(std::memory_order_acquire)) {
            return;
        }
        std::lock_guard<std::mutex> lock(m_Mutex);
        if (cacheHit) {
            ++m_State.CacheHitCount;
        } else {
            ++m_State.CompiledCount;
        }
        std::string detail = cacheHit ? "Loaded cached shader: " : "Compiled shader: ";
        detail.append(shaderName);
        if (!entryPoint.empty()) {
            detail.append(" (");
            detail.append(entryPoint);
            detail.push_back(')');
        }
        m_State.DetailText = std::move(detail);
    }

    void EditorSplashScreen::Close() {
        if (!m_Started.exchange(false)) {
            return;
        }
#ifdef _WIN32
        HWND hwndToClose = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_State.Closing = true;
            hwndToClose = static_cast<HWND>(m_Hwnd);
        }
        if (hwndToClose) {
            PostMessageW(hwndToClose, kMsgCloseSplash, 0, 0);
        }
        if (m_Thread.joinable()) {
            m_Thread.join();
        }
        m_Hwnd = nullptr;
#endif
    }

    void EditorSplashScreen::ThreadMain() {
#ifdef _WIN32
        const HINSTANCE hInst = GetModuleHandleW(nullptr);
        constexpr const wchar_t* kClassName = L"KiteEditorStartupSplashClass";

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DROPSHADOW;
        wc.lpfnWndProc = SplashWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorA(nullptr, IDC_APPSTARTING);
        wc.lpszClassName = kClassName;
        RegisterClassExW(&wc);

        SplashWindowContext ctx{};
        ctx.Owner = this;
        ctx.SnapshotFn = [this](SplashPaintSnapshot& outSnap) {
            std::lock_guard<std::mutex> lock(m_Mutex);
            outSnap.DisplayedFraction = m_State.DisplayedFraction;
            outSnap.TargetFraction = m_State.TargetFraction;
            outSnap.ProjectLabel = m_State.ProjectLabel;
            outSnap.BackendLabel = m_State.BackendLabel;
            outSnap.StageText = m_State.StageText;
            outSnap.DetailText = m_State.DetailText;
            outSnap.CacheHits = m_State.CacheHitCount;
            outSnap.Compiles = m_State.CompiledCount;
        };
        ctx.TickAnimationFn = [this]() {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const float diff = m_State.TargetFraction - m_State.DisplayedFraction;
            if (diff > 0.002f) {
                m_State.DisplayedFraction += std::max(0.004f, diff * 0.25f);
                if (m_State.DisplayedFraction > m_State.TargetFraction) {
                    m_State.DisplayedFraction = m_State.TargetFraction;
                }
            } else {
                m_State.DisplayedFraction = m_State.TargetFraction;
            }
        };

        const int screenW = GetSystemMetrics(SM_CXSCREEN);
        const int screenH = GetSystemMetrics(SM_CYSCREEN);
        const int posX = std::max(0, (screenW - kSplashWidth) / 2);
        const int posY = std::max(0, (screenH - kSplashHeight) / 2);

        HWND hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            kClassName,
            L"Kite Engine Editor",
            WS_POPUP | WS_VISIBLE,
            posX, posY, kSplashWidth, kSplashHeight,
            nullptr, nullptr, hInst, &ctx);

        if (hwnd) {
            if (HMODULE dwmapi = LoadLibraryA("dwmapi.dll")) {
                using PFN_DwmSetWindowAttribute = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
                auto setAttr = reinterpret_cast<PFN_DwmSetWindowAttribute>(
                    GetProcAddress(dwmapi, "DwmSetWindowAttribute"));
                if (setAttr) {
                    constexpr DWORD kDwmwaWindowCornerPreference = 33;
                    constexpr DWORD kDwmwcpRound = 2;
                    const DWORD pref = kDwmwcpRound;
                    setAttr(hwnd, kDwmwaWindowCornerPreference, &pref, sizeof(pref));
                }
                FreeLibrary(dwmapi);
            }

            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Hwnd = hwnd;
            }
            ShowWindow(hwnd, SW_SHOWNORMAL);
            UpdateWindow(hwnd);
            SetTimer(hwnd, kSplashTimerId, kSplashTimerIntervalMs, nullptr);
        }

        m_ThreadReady.store(true, std::memory_order_release);
        m_ReadyCv.notify_all();

        if (!hwnd) {
            UnregisterClassW(kClassName, hInst);
            return;
        }

        bool alreadyClosing = false;
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            alreadyClosing = m_State.Closing;
        }
        if (alreadyClosing) {
            DestroyWindow(hwnd);
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Hwnd = nullptr;
        }
        UnregisterClassW(kClassName, hInst);
#endif
    }

} // namespace Kite
