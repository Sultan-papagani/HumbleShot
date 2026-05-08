#include <windows.h>
#include <shellapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>   
#include <shobjidl.h>   
#include <vector>
#include <string>
#include <windowsx.h>
#include <math.h>
#include <commdlg.h> 
#include <commctrl.h>
#include "resource.h"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comctl32.lib")

#define WM_TRAYICON (WM_USER + 1)

#define IDI_APPICON IDI_ICON1 
#define ID_TRAY_SETTINGS 2001
#define ID_TRAY_QUIT 2002
#define HOTKEY_ID 1
#define ID_BTN_SAVE_SETTINGS 3001
#define ID_SLIDER_SAFEAREA 3002 

HWND g_hHiddenWnd = NULL;
HWND g_hOverlayWnd = NULL;
HWND g_hSettingsWnd = NULL;
NOTIFYICONDATA g_nid = {};

UINT g_HotKey_VK = 0x5A;
UINT g_HotKey_Mods = MOD_ALT | MOD_NOREPEAT;
int g_SafeAreaPercent = 5;

ID2D1Factory* g_pD2DFactory = nullptr;
ID2D1HwndRenderTarget* g_pRenderTarget = nullptr;
ID2D1Bitmap* g_pBackgroundBitmap = nullptr;
ID2D1SolidColorBrush* g_pDimBrush = nullptr;
ID2D1SolidColorBrush* g_pBorderBrush = nullptr;
ID2D1SolidColorBrush* g_pButtonBrush = nullptr;
ID2D1SolidColorBrush* g_pTextBrush = nullptr;
ID2D1StrokeStyle* g_pStrokeStyle = nullptr;
ID2D1Layer* g_pHighlightLayer = nullptr;

IDWriteFactory* g_pDWriteFactory = nullptr;
IDWriteTextFormat* g_pTextFormatUI = nullptr;
IDWriteTextFormat* g_pTextFormatDraw = nullptr;

IWICImagingFactory* g_pWICFactory = nullptr;

std::vector<BYTE> g_RawPixels;
UINT g_RawWidth = 0;
UINT g_RawHeight = 0;

enum AppState { WAITING, SELECTING, SELECTED, RESIZING, DRAWING };
AppState g_State = WAITING;

enum ResizeEdge { EDGE_NONE, EDGE_TL, EDGE_T, EDGE_TR, EDGE_R, EDGE_BR, EDGE_B, EDGE_BL, EDGE_L };
ResizeEdge g_DragEdge = EDGE_NONE;

enum DrawTool { TOOL_PEN, TOOL_LINE, TOOL_ARROW, TOOL_RECT, TOOL_HIGHLIGHT, TOOL_TEXT };
DrawTool g_CurrentTool = TOOL_PEN;

bool g_IsToolActive = false;

POINT g_ptStart = { 0, 0 };
POINT g_ptEnd = { 0, 0 };
bool g_IsCheckingNewSelection = false;
POINT g_ptClickStart = { 0, 0 };

float g_PenThickness = 3.0f;

struct Stroke {
    DrawTool tool;
    D2D1_COLOR_F color;
    float thickness;
    std::vector<D2D1_POINT_2F> points;
    std::wstring text;
};

std::vector<Stroke> g_Strokes;
std::vector<Stroke> g_RedoStrokes;
Stroke g_CurrentStroke;
bool g_IsDrawingStroke = false;

// Text Entry specific
HWND g_hEditCtrl = NULL;
WNDPROC g_OriginalEditProc = NULL;
D2D1_POINT_2F g_TextStartPt = { 0, 0 };

COLORREF g_WinColor = RGB(255, 0, 0);
D2D1_COLOR_F g_CurrentColor = D2D1::ColorF(1.0f, 0.0f, 0.0f, 1.0f);
COLORREF g_CustomColors[16] = { 0 };

enum ButtonID {
    BTN_NONE, BTN_SAVE, BTN_COPY, BTN_BACK,
    BTN_TOOL_PEN, BTN_TOOL_LINE, BTN_TOOL_ARROW, BTN_TOOL_RECT, BTN_TOOL_HIGHLIGHT, BTN_TOOL_TEXT, BTN_COLOR
};
struct UI_Button { ButtonID id; D2D1_RECT_F rect; const wchar_t* text; bool isTool; };
std::vector<UI_Button> g_Buttons;

template <class T> void SafeRelease(T** ppT) { if (*ppT) { (*ppT)->Release(); *ppT = nullptr; } }

// --- Helpers ---
float GetDPIScale() {
    if (!g_hOverlayWnd) return 1.0f;
    UINT dpi = GetDpiForWindow(g_hOverlayWnd);
    return (dpi == 0) ? 1.0f : ((float)dpi / 96.0f);
}

void DrawArrow(ID2D1RenderTarget* pRT, D2D1_POINT_2F pt1, D2D1_POINT_2F pt2, ID2D1SolidColorBrush* pBrush, float thickness) {
    pRT->DrawLine(pt1, pt2, pBrush, thickness, g_pStrokeStyle);
    float angle = atan2(pt2.y - pt1.y, pt2.x - pt1.x);
    float arrowLen = 12.0f * (thickness / 2.5f);
    D2D1_POINT_2F pA = { pt2.x - arrowLen * cos(angle - 0.5f), pt2.y - arrowLen * sin(angle - 0.5f) };
    D2D1_POINT_2F pB = { pt2.x - arrowLen * cos(angle + 0.5f), pt2.y - arrowLen * sin(angle + 0.5f) };
    pRT->DrawLine(pt2, pA, pBrush, thickness, g_pStrokeStyle);
    pRT->DrawLine(pt2, pB, pBrush, thickness, g_pStrokeStyle);
}

void RenderSingleStroke(ID2D1RenderTarget* pRT, const Stroke& stroke) {
    if (stroke.points.empty()) return;

    ID2D1SolidColorBrush* pBrush = nullptr;
    pRT->CreateSolidColorBrush(D2D1::ColorF(stroke.color.r, stroke.color.g, stroke.color.b, 1.0f), &pBrush);

    if (stroke.tool == TOOL_HIGHLIGHT && g_pHighlightLayer) {
        D2D1_LAYER_PARAMETERS layerParams = D2D1::LayerParameters();
        layerParams.opacity = 0.4f;
        pRT->PushLayer(layerParams, g_pHighlightLayer);
    }

    if (stroke.tool == TOOL_PEN || stroke.tool == TOOL_HIGHLIGHT) {
        for (size_t i = 1; i < stroke.points.size(); ++i) {
            pRT->DrawLine(stroke.points[i - 1], stroke.points[i], pBrush, stroke.thickness, g_pStrokeStyle);
        }
    }
    else if (stroke.tool == TOOL_LINE && stroke.points.size() >= 2) {
        pRT->DrawLine(stroke.points.front(), stroke.points.back(), pBrush, stroke.thickness, g_pStrokeStyle);
    }
    else if (stroke.tool == TOOL_ARROW && stroke.points.size() >= 2) {
        DrawArrow(pRT, stroke.points.front(), stroke.points.back(), pBrush, stroke.thickness);
    }
    else if (stroke.tool == TOOL_RECT && stroke.points.size() >= 2) {
        D2D1_RECT_F r = D2D1::RectF(
            min(stroke.points.front().x, stroke.points.back().x),
            min(stroke.points.front().y, stroke.points.back().y),
            max(stroke.points.front().x, stroke.points.back().x),
            max(stroke.points.front().y, stroke.points.back().y)
        );
        pRT->DrawRectangle(r, pBrush, stroke.thickness, g_pStrokeStyle);
    }
    else if (stroke.tool == TOOL_TEXT && !stroke.text.empty() && g_pTextFormatDraw) {
        D2D1_RECT_F r = D2D1::RectF(stroke.points[0].x, stroke.points[0].y, stroke.points[0].x + 1000.0f, stroke.points[0].y + 1000.0f);
        pRT->DrawTextW(stroke.text.c_str(), stroke.text.length(), g_pTextFormatDraw, r, pBrush);
    }

    if (stroke.tool == TOOL_HIGHLIGHT && g_pHighlightLayer) {
        pRT->PopLayer();
    }

    SafeRelease(&pBrush);
}

void FinalizeTextEntry() {
    if (!g_hEditCtrl) return;

    int len = GetWindowTextLengthW(g_hEditCtrl);
    if (len > 0) {
        std::wstring wText(len + 1, L'\0');
        GetWindowTextW(g_hEditCtrl, &wText[0], len + 1);
        wText.resize(len);

        Stroke txtStroke;
        txtStroke.tool = TOOL_TEXT;
        txtStroke.color = g_CurrentColor;
        txtStroke.points.push_back(g_TextStartPt);
        txtStroke.text = wText;

        g_Strokes.push_back(txtStroke);
        g_RedoStrokes.clear();
    }
    DestroyWindow(g_hEditCtrl);
    g_hEditCtrl = NULL;
    InvalidateRect(g_hOverlayWnd, NULL, FALSE);
}

LRESULT CALLBACK EditCtrlSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN) {
        if (wParam == VK_RETURN || wParam == VK_ESCAPE) {
            FinalizeTextEntry();
            return 0;
        }
    }
    else if (uMsg == WM_KILLFOCUS) {
        FinalizeTextEntry();
        return 0;
    }
    return CallWindowProc(g_OriginalEditProc, hWnd, uMsg, wParam, lParam);
}

void LoadSettings() {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\HumbleShot", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD size = sizeof(DWORD);
        DWORD valVK = 0, valMods = 0, valSafe = 0;
        if (RegQueryValueExW(hKey, L"HotkeyVK", NULL, NULL, (LPBYTE)&valVK, &size) == ERROR_SUCCESS) g_HotKey_VK = valVK;
        if (RegQueryValueExW(hKey, L"HotkeyMods", NULL, NULL, (LPBYTE)&valMods, &size) == ERROR_SUCCESS) g_HotKey_Mods = valMods;
        if (RegQueryValueExW(hKey, L"SafeArea", NULL, NULL, (LPBYTE)&valSafe, &size) == ERROR_SUCCESS) g_SafeAreaPercent = valSafe;
        RegCloseKey(hKey);
    }
}

void SaveSettings() {
    HKEY hKey;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\HumbleShot", 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS) {
        DWORD valVK = g_HotKey_VK;
        DWORD valMods = g_HotKey_Mods;
        DWORD valSafe = g_SafeAreaPercent;
        RegSetValueExW(hKey, L"HotkeyVK", 0, REG_DWORD, (const BYTE*)&valVK, sizeof(DWORD));
        RegSetValueExW(hKey, L"HotkeyMods", 0, REG_DWORD, (const BYTE*)&valMods, sizeof(DWORD));
        RegSetValueExW(hKey, L"SafeArea", 0, REG_DWORD, (const BYTE*)&valSafe, sizeof(DWORD));
        RegCloseKey(hKey);
    }
}

ResizeEdge HitTestSelection(int x, int y, RECT selRect) {
    int margin = 8;
    bool nearL = abs(x - selRect.left) <= margin;
    bool nearR = abs(x - selRect.right) <= margin;
    bool nearT = abs(y - selRect.top) <= margin;
    bool nearB = abs(y - selRect.bottom) <= margin;

    bool insideX = x >= selRect.left - margin && x <= selRect.right + margin;
    bool insideY = y >= selRect.top - margin && y <= selRect.bottom + margin;

    if (!insideX || !insideY) return EDGE_NONE;

    if (nearT && nearL) return EDGE_TL;
    if (nearT && nearR) return EDGE_TR;
    if (nearB && nearL) return EDGE_BL;
    if (nearB && nearR) return EDGE_BR;
    if (nearT && x > selRect.left && x < selRect.right) return EDGE_T;
    if (nearB && x > selRect.left && x < selRect.right) return EDGE_B;
    if (nearL && y > selRect.top && y < selRect.bottom) return EDGE_L;
    if (nearR && y > selRect.top && y < selRect.bottom) return EDGE_R;

    return EDGE_NONE;
}

bool ExportSelection(bool copyToClipboard) {
    float left = (float)min(g_ptStart.x, g_ptEnd.x);
    float top = (float)min(g_ptStart.y, g_ptEnd.y);
    float width = (float)abs(g_ptEnd.x - g_ptStart.x);
    float height = (float)abs(g_ptEnd.y - g_ptStart.y);

    if (width < 1 || height < 1) return false;

    bool success = false;
    IWICBitmap* pWICBitmap = nullptr;
    g_pWICFactory->CreateBitmap((UINT)width, (UINT)height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &pWICBitmap);

    ID2D1RenderTarget* pWICRenderTarget = nullptr;
    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    rtProps.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    rtProps.pixelFormat = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    rtProps.dpiX = 96.0f;
    rtProps.dpiY = 96.0f;

    g_pD2DFactory->CreateWicBitmapRenderTarget(pWICBitmap, rtProps, &pWICRenderTarget);

    ID2D1Bitmap* pSoftwareBitmap = nullptr;
    D2D1_BITMAP_PROPERTIES bmpProps;
    bmpProps.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bmpProps.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
    bmpProps.dpiX = 96.0f;
    bmpProps.dpiY = 96.0f;

    pWICRenderTarget->CreateBitmap(D2D1::SizeU(g_RawWidth, g_RawHeight), g_RawPixels.data(), g_RawWidth * 4, bmpProps, &pSoftwareBitmap);

    pWICRenderTarget->BeginDraw();
    pWICRenderTarget->Clear(D2D1::ColorF(D2D1::ColorF::White));

    D2D1_RECT_F destRect = D2D1::RectF(0, 0, width, height);
    D2D1_RECT_F srcRect = D2D1::RectF(left, top, left + width, top + height);

    if (pSoftwareBitmap) {
        pWICRenderTarget->DrawBitmap(pSoftwareBitmap, destRect, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, srcRect);
    }

    pWICRenderTarget->SetTransform(D2D1::Matrix3x2F::Translation(-left, -top));

    for (const auto& stroke : g_Strokes) {
        RenderSingleStroke(pWICRenderTarget, stroke);
    }

    pWICRenderTarget->EndDraw();

    SafeRelease(&pSoftwareBitmap);
    SafeRelease(&pWICRenderTarget);

    if (copyToClipboard) {
        HGLOBAL hDibGlobal = NULL;
        WICRect rcLock = { 0, 0, (INT)width, (INT)height };
        IWICBitmapLock* pLock = nullptr;
        if (SUCCEEDED(pWICBitmap->Lock(&rcLock, WICBitmapLockRead, &pLock))) {
            UINT cbBufferSize = 0;
            BYTE* pv = nullptr;
            pLock->GetDataPointer(&cbBufferSize, &pv);

            hDibGlobal = GlobalAlloc(GHND, sizeof(BITMAPINFOHEADER) + cbBufferSize);
            if (hDibGlobal) {
                BYTE* pGlobal = (BYTE*)GlobalLock(hDibGlobal);
                BITMAPINFOHEADER* bmi = (BITMAPINFOHEADER*)pGlobal;
                bmi->biSize = sizeof(BITMAPINFOHEADER);
                bmi->biWidth = (LONG)width;
                bmi->biHeight = -(LONG)height;
                bmi->biPlanes = 1;
                bmi->biBitCount = 32;
                bmi->biCompression = BI_RGB;
                memcpy(pGlobal + sizeof(BITMAPINFOHEADER), pv, cbBufferSize);
                GlobalUnlock(hDibGlobal);
            }
            SafeRelease(&pLock);
        }

        HGLOBAL hPngGlobal = NULL;
        IStream* pMemStream = nullptr;
        if (SUCCEEDED(CreateStreamOnHGlobal(NULL, FALSE, &pMemStream))) {
            IWICBitmapEncoder* pEncoder = nullptr;
            g_pWICFactory->CreateEncoder(GUID_ContainerFormatPng, NULL, &pEncoder);
            pEncoder->Initialize(pMemStream, WICBitmapEncoderNoCache);

            IWICBitmapFrameEncode* pFrame = nullptr;
            IPropertyBag2* pPropertyBag = nullptr;
            pEncoder->CreateNewFrame(&pFrame, &pPropertyBag);
            pFrame->Initialize(pPropertyBag);
            pFrame->SetSize((UINT)width, (UINT)height);

            WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
            pFrame->SetPixelFormat(&format);
            pFrame->WriteSource(pWICBitmap, NULL);
            pFrame->Commit();
            pEncoder->Commit();

            GetHGlobalFromStream(pMemStream, &hPngGlobal);

            SafeRelease(&pFrame);
            SafeRelease(&pPropertyBag);
            SafeRelease(&pEncoder);
            SafeRelease(&pMemStream);
        }

        if (OpenClipboard(g_hOverlayWnd)) {
            EmptyClipboard();
            if (hDibGlobal) SetClipboardData(CF_DIB, hDibGlobal);
            if (hPngGlobal) {
                UINT cfPng = RegisterClipboardFormat(L"PNG");
                SetClipboardData(cfPng, hPngGlobal);
            }
            CloseClipboard();
            success = true;
        }
        else {
            if (hDibGlobal) GlobalFree(hDibGlobal);
            if (hPngGlobal) GlobalFree(hPngGlobal);
        }
    }
    else {
        IFileSaveDialog* pSaveDialog = nullptr;
        CoCreateInstance(CLSID_FileSaveDialog, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pSaveDialog));

        COMDLG_FILTERSPEC rgSpec[] = { { L"PNG Image", L"*.png" } };
        pSaveDialog->SetFileTypes(1, rgSpec);
        pSaveDialog->SetDefaultExtension(L"png");

        SetWindowPos(g_hOverlayWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);

        if (SUCCEEDED(pSaveDialog->Show(g_hOverlayWnd))) {
            IShellItem* pItem = nullptr;
            pSaveDialog->GetResult(&pItem);
            LPWSTR pszFilePath = nullptr;
            pItem->GetDisplayName(SIGDN_FILESYSPATH, &pszFilePath);

            IWICStream* pStream = nullptr;
            g_pWICFactory->CreateStream(&pStream);
            pStream->InitializeFromFilename(pszFilePath, GENERIC_WRITE);

            IWICBitmapEncoder* pEncoder = nullptr;
            g_pWICFactory->CreateEncoder(GUID_ContainerFormatPng, NULL, &pEncoder);
            pEncoder->Initialize(pStream, WICBitmapEncoderNoCache);

            IWICBitmapFrameEncode* pFrame = nullptr;
            IPropertyBag2* pPropertyBag = nullptr;
            pEncoder->CreateNewFrame(&pFrame, &pPropertyBag);
            pFrame->Initialize(pPropertyBag);
            pFrame->SetSize((UINT)width, (UINT)height);

            WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
            pFrame->SetPixelFormat(&format);
            pFrame->WriteSource(pWICBitmap, NULL);
            pFrame->Commit();
            pEncoder->Commit();

            CoTaskMemFree(pszFilePath);
            SafeRelease(&pFrame);
            SafeRelease(&pPropertyBag);
            SafeRelease(&pEncoder);
            SafeRelease(&pStream);
            SafeRelease(&pItem);

            success = true;
        }
        SetWindowPos(g_hOverlayWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SafeRelease(&pSaveDialog);
    }

    SafeRelease(&pWICBitmap);

    if (success) DestroyWindow(g_hOverlayWnd);
    return success;
}

void CaptureScreenToD2D() {
    int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    HDC hScreenDC = GetDC(NULL);
    HDC hMemoryDC = CreateCompatibleDC(hScreenDC);
    HBITMAP hBitmap = CreateCompatibleBitmap(hScreenDC, w, h);
    SelectObject(hMemoryDC, hBitmap);
    BitBlt(hMemoryDC, 0, 0, w, h, hScreenDC, x, y, SRCCOPY);

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    g_RawWidth = w;
    g_RawHeight = h;
    g_RawPixels.resize(w * h * 4);
    GetDIBits(hMemoryDC, hBitmap, 0, h, g_RawPixels.data(), &bmi, DIB_RGB_COLORS);

    D2D1_BITMAP_PROPERTIES props;
    props.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    props.pixelFormat.alphaMode = D2D1_ALPHA_MODE_IGNORE;
    props.dpiX = 96.0f;
    props.dpiY = 96.0f;

    g_pRenderTarget->CreateBitmap(D2D1::SizeU(w, h), g_RawPixels.data(), w * 4, props, &g_pBackgroundBitmap);

    DeleteObject(hBitmap);
    DeleteDC(hMemoryDC);
    ReleaseDC(NULL, hScreenDC);
}

void UpdateUIButtons() {
    g_Buttons.clear();
    if (g_State != SELECTED && g_State != DRAWING) return;

    float scale = GetDPIScale();
    float right = (float)max(g_ptStart.x, g_ptEnd.x);
    float bottom = (float)max(g_ptStart.y, g_ptEnd.y);

    float btnWidth = 45.0f * scale;
    float btnHeight = 32.0f * scale;
    float padding = 5.0f * scale;
    float spacing = 2.0f * scale;

    float actionTotalWidth = (3 * btnWidth) + (2 * spacing);
    float toolTotalWidth = (7 * btnWidth) + (6 * spacing);

    float startX = right - actionTotalWidth;
    float startY = bottom + padding;

    float safeMarginX = (float)g_RawWidth * (g_SafeAreaPercent / 100.0f);
    float safeMarginY = (float)g_RawHeight * (g_SafeAreaPercent / 100.0f);

    bool drawInside = false;
    if (startY + btnHeight > g_RawHeight - safeMarginY || startX - toolTotalWidth < safeMarginX) drawInside = true;

    if (drawInside) {
        startX = right - actionTotalWidth - padding;
        startY = bottom - btnHeight - padding;
        if (startX < padding) startX = padding;
        if (startY < padding) startY = padding;
    }

    g_Buttons.push_back({ BTN_SAVE, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Save", false });
    startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_COPY, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Copy", false });
    startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_BACK, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Back", false });

    startX = right - actionTotalWidth - spacing - toolTotalWidth;
    if (drawInside) startX = right - actionTotalWidth - spacing - toolTotalWidth - padding;
    if (startX < padding) startX = padding;

    g_Buttons.push_back({ BTN_TOOL_PEN, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Pen", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_TOOL_LINE, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Line", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_TOOL_ARROW, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Arrw", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_TOOL_RECT, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Rect", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_TOOL_HIGHLIGHT, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Hlgh", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_TOOL_TEXT, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Text", true }); startX += btnWidth + spacing;
    g_Buttons.push_back({ BTN_COLOR, D2D1::RectF(startX, startY, startX + btnWidth, startY + btnHeight), L"Colr", false });
}

// --- Window Procedures ---
LRESULT CALLBACK SettingsWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    static HWND hHotkeyCtrl = NULL;
    static HWND hTrackbar = NULL;

    switch (message) {
    case WM_CREATE: {
        CreateWindowW(L"BUTTON", L"Capture Hotkey", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 10, 10, 260, 60, hWnd, NULL, NULL, NULL);
        hHotkeyCtrl = CreateWindowExW(0, HOTKEY_CLASS, L"", WS_CHILD | WS_VISIBLE | WS_BORDER, 20, 30, 240, 25, hWnd, NULL, NULL, NULL);

        CreateWindowW(L"BUTTON", L"Screen Edge Margin (%)", WS_CHILD | WS_VISIBLE | BS_GROUPBOX, 10, 80, 260, 60, hWnd, NULL, NULL, NULL);
        hTrackbar = CreateWindowExW(0, TRACKBAR_CLASS, L"", WS_CHILD | WS_VISIBLE | TBS_AUTOTICKS | TBS_BOTTOM, 20, 100, 240, 30, hWnd, (HMENU)ID_SLIDER_SAFEAREA, NULL, NULL);
        SendMessage(hTrackbar, TBM_SETRANGE, TRUE, MAKELPARAM(0, 20));
        SendMessage(hTrackbar, TBM_SETPOS, TRUE, g_SafeAreaPercent);

        CreateWindowW(L"BUTTON", L"Save && Apply", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 85, 150, 120, 30, hWnd, (HMENU)ID_BTN_SAVE_SETTINGS, NULL, NULL);

        BYTE uiMods = 0;
        if (g_HotKey_Mods & MOD_ALT) uiMods |= HOTKEYF_ALT;
        if (g_HotKey_Mods & MOD_CONTROL) uiMods |= HOTKEYF_CONTROL;
        if (g_HotKey_Mods & MOD_SHIFT) uiMods |= HOTKEYF_SHIFT;
        SendMessage(hHotkeyCtrl, HKM_SETHOTKEY, MAKEWORD(g_HotKey_VK, uiMods), 0);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == ID_BTN_SAVE_SETTINGS) {
            LRESULT hotkeyResult = SendMessage(hHotkeyCtrl, HKM_GETHOTKEY, 0, 0);
            BYTE newVK = LOBYTE(LOWORD(hotkeyResult));
            BYTE uiMods = HIBYTE(LOWORD(hotkeyResult));

            UINT newMods = MOD_NOREPEAT;
            if (uiMods & HOTKEYF_ALT) newMods |= MOD_ALT;
            if (uiMods & HOTKEYF_CONTROL) newMods |= MOD_CONTROL;
            if (uiMods & HOTKEYF_SHIFT) newMods |= MOD_SHIFT;

            g_SafeAreaPercent = (int)SendMessage(hTrackbar, TBM_GETPOS, 0, 0);

            UnregisterHotKey(g_hHiddenWnd, HOTKEY_ID);
            g_HotKey_VK = newVK;
            g_HotKey_Mods = newMods;
            SaveSettings();

            if (!RegisterHotKey(g_hHiddenWnd, HOTKEY_ID, g_HotKey_Mods, g_HotKey_VK)) {
                MessageBoxW(hWnd, L"Failed to register hotkey. It might be in use.", L"Error", MB_ICONERROR);
            }
            DestroyWindow(hWnd);
        }
        break;
    case WM_DESTROY:
        g_hSettingsWnd = NULL;
        break;
    default:
        return DefWindowProc(hWnd, message, wParam, lParam);
    }
    return 0;
}

UINT_PTR CALLBACK ColorDlgHookProc(HWND hdlg, UINT uiMsg, WPARAM wParam, LPARAM lParam) {
    if (uiMsg == WM_INITDIALOG) {
        RECT dlgRect;
        GetWindowRect(hdlg, &dlgRect);
        int dlgWidth = dlgRect.right - dlgRect.left;
        int dlgHeight = dlgRect.bottom - dlgRect.top;

        int left = min(g_ptStart.x, g_ptEnd.x);
        int top = min(g_ptStart.y, g_ptEnd.y);
        int width = abs(g_ptEnd.x - g_ptStart.x);
        int height = abs(g_ptEnd.y - g_ptStart.y);

        int centerX = left + (width / 2);
        int centerY = top + (height / 2);

        SetWindowPos(hdlg, NULL, centerX - (dlgWidth / 2), centerY - (dlgHeight / 2), 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        return 1;
    }
    return 0;
}

LRESULT CALLBACK OverlayWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE: {
        RECT rc;
        GetClientRect(hWnd, &rc);
        D2D1_SIZE_U size = D2D1::SizeU(rc.right - rc.left, rc.bottom - rc.top);

        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.dpiX = 96.0f;
        rtProps.dpiY = 96.0f;

        g_pD2DFactory->CreateHwndRenderTarget(rtProps, D2D1::HwndRenderTargetProperties(hWnd, size), &g_pRenderTarget);

        g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.4f), &g_pDimBrush);
        g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(0.8f, 0.8f, 0.8f, 1.0f), &g_pBorderBrush);
        g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(0.15f, 0.15f, 0.15f, 0.9f), &g_pButtonBrush);
        g_pRenderTarget->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::White), &g_pTextBrush);

        D2D1_STROKE_STYLE_PROPERTIES strokeProps = D2D1::StrokeStyleProperties(
            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
            D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_SOLID, 0.0f);
        g_pD2DFactory->CreateStrokeStyle(strokeProps, NULL, 0, &g_pStrokeStyle);

        g_pRenderTarget->CreateLayer(NULL, &g_pHighlightLayer);

        float dpiScale = GetDPIScale();
        if (g_pDWriteFactory) {
            g_pDWriteFactory->CreateTextFormat(L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 12.0f * dpiScale, L"en-us", &g_pTextFormatUI);
            if (g_pTextFormatUI) {
                g_pTextFormatUI->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                g_pTextFormatUI->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
            g_pDWriteFactory->CreateTextFormat(L"Segoe UI", NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 18.0f * dpiScale, L"en-us", &g_pTextFormatDraw);
        }

        g_State = WAITING;
        g_IsToolActive = false;
        CaptureScreenToD2D();
        return 0;
    }

    case WM_RBUTTONDOWN: {
        DestroyWindow(hWnd);
        return 0;
    }

    case WM_MOUSEWHEEL: {
        if (g_State == SELECTED || g_State == DRAWING || g_State == RESIZING) {
            short zDelta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (zDelta > 0) g_PenThickness += 1.0f;
            else g_PenThickness -= 1.0f;

            g_PenThickness = max(1.0f, min(g_PenThickness, 40.0f));
            InvalidateRect(hWnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        if (g_hEditCtrl) FinalizeTextEntry();

        float mouseX = (float)GET_X_LPARAM(lParam);
        float mouseY = (float)GET_Y_LPARAM(lParam);

        if (g_State == WAITING) {
            g_State = SELECTING;
            g_ptStart.x = GET_X_LPARAM(lParam);
            g_ptStart.y = GET_Y_LPARAM(lParam);
            g_ptEnd = g_ptStart;
            g_Buttons.clear();
            SetCapture(hWnd);
        }
        else if (g_State == SELECTED || g_State == DRAWING) {
            bool clickedButton = false;

            if (!g_IsDrawingStroke) {
                for (const auto& btn : g_Buttons) {
                    if (mouseX >= btn.rect.left && mouseX <= btn.rect.right && mouseY >= btn.rect.top && mouseY <= btn.rect.bottom) {
                        clickedButton = true;

                        if (btn.id == BTN_BACK) {
                            g_State = WAITING;
                            g_IsToolActive = false;
                            g_Buttons.clear();
                            g_Strokes.clear();
                            g_RedoStrokes.clear();
                        }
                        else if (btn.id == BTN_COLOR) {
                            SetWindowPos(hWnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                            CHOOSECOLORW cc = { sizeof(CHOOSECOLOR) };
                            cc.hwndOwner = hWnd;
                            cc.lpCustColors = (LPDWORD)g_CustomColors;
                            cc.rgbResult = g_WinColor;
                            cc.Flags = CC_FULLOPEN | CC_RGBINIT | CC_ENABLEHOOK;
                            cc.lpfnHook = ColorDlgHookProc;

                            if (ChooseColorW(&cc)) {
                                g_WinColor = cc.rgbResult;
                                g_CurrentColor = D2D1::ColorF(GetRValue(g_WinColor) / 255.0f, GetGValue(g_WinColor) / 255.0f, GetBValue(g_WinColor) / 255.0f, 1.0f);
                            }
                            SetWindowPos(hWnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
                        }
                        else if (btn.id == BTN_COPY) ExportSelection(true);
                        else if (btn.id == BTN_SAVE) ExportSelection(false);
                        else if (btn.isTool) {
                            g_State = DRAWING;
                            g_IsToolActive = true;

                            if (btn.id == BTN_TOOL_PEN) g_CurrentTool = TOOL_PEN;
                            else if (btn.id == BTN_TOOL_LINE) g_CurrentTool = TOOL_LINE;
                            else if (btn.id == BTN_TOOL_ARROW) g_CurrentTool = TOOL_ARROW;
                            else if (btn.id == BTN_TOOL_RECT) g_CurrentTool = TOOL_RECT;
                            else if (btn.id == BTN_TOOL_HIGHLIGHT) g_CurrentTool = TOOL_HIGHLIGHT;
                            else if (btn.id == BTN_TOOL_TEXT) g_CurrentTool = TOOL_TEXT;
                        }
                        InvalidateRect(hWnd, NULL, FALSE);
                        break;
                    }
                }
            }

            if (!clickedButton) {
                float left = (float)min(g_ptStart.x, g_ptEnd.x);
                float right = (float)max(g_ptStart.x, g_ptEnd.x);
                float top = (float)min(g_ptStart.y, g_ptEnd.y);
                float bottom = (float)max(g_ptStart.y, g_ptEnd.y);
                bool isInside = (mouseX >= left && mouseX <= right && mouseY >= top && mouseY <= bottom);

                RECT selRect = { (LONG)left, (LONG)top, (LONG)right, (LONG)bottom };
                ResizeEdge hitEdge = HitTestSelection((int)mouseX, (int)mouseY, selRect);

                if ((g_State == SELECTED || g_State == DRAWING) && hitEdge != EDGE_NONE) {
                    g_State = RESIZING;
                    g_DragEdge = hitEdge;
                    g_Buttons.clear();
                    SetCapture(hWnd);
                }
                else if ((g_State == DRAWING || g_IsToolActive) && isInside) {
                    if (g_CurrentTool == TOOL_TEXT) {
                        g_TextStartPt = D2D1::Point2F(mouseX, mouseY);
                        float dpiScale = GetDPIScale();
                        HFONT hFont = CreateFontW((int)(18.0f * dpiScale), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_OUTLINE_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, VARIABLE_PITCH, L"Segoe UI");

                        g_hEditCtrl = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                            (int)mouseX, (int)mouseY - (int)(10 * dpiScale), 200, (int)(30 * dpiScale), hWnd, NULL, GetModuleHandle(NULL), NULL);

                        SendMessage(g_hEditCtrl, WM_SETFONT, (WPARAM)hFont, TRUE);
                        SetFocus(g_hEditCtrl);

                        g_OriginalEditProc = (WNDPROC)SetWindowLongPtr(g_hEditCtrl, GWLP_WNDPROC, (LONG_PTR)EditCtrlSubclassProc);
                    }
                    else {
                        g_IsDrawingStroke = true;
                        g_State = DRAWING;
                        g_CurrentStroke.tool = g_CurrentTool;
                        g_CurrentStroke.color = g_CurrentColor;

                        g_CurrentStroke.thickness = (g_CurrentTool == TOOL_HIGHLIGHT) ? g_PenThickness * 4.0f * GetDPIScale() : g_PenThickness * GetDPIScale();

                        g_CurrentStroke.points.clear();
                        g_CurrentStroke.points.push_back(D2D1::Point2F(mouseX, mouseY));

                        if (g_CurrentTool == TOOL_LINE || g_CurrentTool == TOOL_ARROW || g_CurrentTool == TOOL_RECT) {
                            g_CurrentStroke.points.push_back(D2D1::Point2F(mouseX, mouseY));
                        }
                        SetCapture(hWnd);
                    }
                    InvalidateRect(hWnd, NULL, FALSE);
                }
                else if (g_State != RESIZING) {
                    g_ptClickStart.x = GET_X_LPARAM(lParam);
                    g_ptClickStart.y = GET_Y_LPARAM(lParam);
                    g_IsCheckingNewSelection = true;
                    SetCapture(hWnd);
                }
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        int mouseX = GET_X_LPARAM(lParam);
        int mouseY = GET_Y_LPARAM(lParam);

        if (g_State == SELECTED || g_State == RESIZING || (g_State == DRAWING && !g_IsDrawingStroke)) {
            RECT selRect = { min(g_ptStart.x, g_ptEnd.x), min(g_ptStart.y, g_ptEnd.y), max(g_ptStart.x, g_ptEnd.x), max(g_ptStart.y, g_ptEnd.y) };
            ResizeEdge edge = (g_State == RESIZING) ? g_DragEdge : HitTestSelection(mouseX, mouseY, selRect);

            HCURSOR hCursor = LoadCursor(NULL, IDC_CROSS);
            if (g_State == SELECTED && !g_IsToolActive) hCursor = LoadCursor(NULL, IDC_ARROW);

            switch (edge) {
            case EDGE_TL: case EDGE_BR: hCursor = LoadCursor(NULL, IDC_SIZENWSE); break;
            case EDGE_TR: case EDGE_BL: hCursor = LoadCursor(NULL, IDC_SIZENESW); break;
            case EDGE_T: case EDGE_B: hCursor = LoadCursor(NULL, IDC_SIZENS); break;
            case EDGE_L: case EDGE_R: hCursor = LoadCursor(NULL, IDC_SIZEWE); break;
            }
            SetCursor(hCursor);
        }

        if (g_IsCheckingNewSelection) {
            if (abs(mouseX - g_ptClickStart.x) > 5 || abs(mouseY - g_ptClickStart.y) > 5) {
                g_IsCheckingNewSelection = false;
                g_IsToolActive = false;
                g_State = SELECTING;
                g_Buttons.clear();
                g_Strokes.clear();
                g_RedoStrokes.clear();
                g_ptStart = g_ptClickStart;
                g_ptEnd.x = mouseX;
                g_ptEnd.y = mouseY;
                InvalidateRect(hWnd, NULL, FALSE);
            }
        }
        else if (g_State == SELECTING) {
            g_ptEnd.x = mouseX;
            g_ptEnd.y = mouseY;
            InvalidateRect(hWnd, NULL, FALSE);
        }
        else if (g_State == RESIZING) {
            if (g_DragEdge == EDGE_L || g_DragEdge == EDGE_TL || g_DragEdge == EDGE_BL) g_ptStart.x = mouseX;
            if (g_DragEdge == EDGE_R || g_DragEdge == EDGE_TR || g_DragEdge == EDGE_BR) g_ptEnd.x = mouseX;
            if (g_DragEdge == EDGE_T || g_DragEdge == EDGE_TL || g_DragEdge == EDGE_TR) g_ptStart.y = mouseY;
            if (g_DragEdge == EDGE_B || g_DragEdge == EDGE_BL || g_DragEdge == EDGE_BR) g_ptEnd.y = mouseY;
            InvalidateRect(hWnd, NULL, FALSE);
        }
        else if (g_State == DRAWING && g_IsDrawingStroke) {
            float fX = (float)mouseX;
            float fY = (float)mouseY;

            if (GetKeyState(VK_SHIFT) < 0 && g_CurrentStroke.points.size() > 0) {
                float dx = fX - g_CurrentStroke.points[0].x;
                float dy = fY - g_CurrentStroke.points[0].y;
                if (g_CurrentTool == TOOL_RECT) {
                    float size = max(abs(dx), abs(dy));
                    fX = g_CurrentStroke.points[0].x + size * (dx < 0 ? -1 : 1);
                    fY = g_CurrentStroke.points[0].y + size * (dy < 0 ? -1 : 1);
                }
                else if (g_CurrentTool == TOOL_LINE || g_CurrentTool == TOOL_ARROW) {
                    if (abs(dx) > abs(dy)) fY = g_CurrentStroke.points[0].y;
                    else fX = g_CurrentStroke.points[0].x;
                }
            }

            if (g_CurrentTool == TOOL_LINE || g_CurrentTool == TOOL_ARROW || g_CurrentTool == TOOL_RECT) {
                g_CurrentStroke.points[1] = D2D1::Point2F(fX, fY);
            }
            else {
                g_CurrentStroke.points.push_back(D2D1::Point2F(fX, fY));
            }
            InvalidateRect(hWnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (g_IsCheckingNewSelection) {
            g_IsCheckingNewSelection = false;
            ReleaseCapture();
        }
        else if (g_State == SELECTING || g_State == RESIZING) {
            ReleaseCapture();
            POINT tl = { min(g_ptStart.x, g_ptEnd.x), min(g_ptStart.y, g_ptEnd.y) };
            POINT br = { max(g_ptStart.x, g_ptEnd.x), max(g_ptStart.y, g_ptEnd.y) };
            g_ptStart = tl;
            g_ptEnd = br;

            int width = abs(g_ptEnd.x - g_ptStart.x);
            int height = abs(g_ptEnd.y - g_ptStart.y);

            if (width > 5 && height > 5) {
                g_State = g_IsToolActive ? DRAWING : SELECTED;
                UpdateUIButtons();
            }
            else {
                g_State = WAITING;
                g_IsToolActive = false;
                g_Buttons.clear();
            }
            InvalidateRect(hWnd, NULL, FALSE);
        }
        else if (g_State == DRAWING && g_IsDrawingStroke) {
            ReleaseCapture();
            g_IsDrawingStroke = false;
            if (g_CurrentStroke.points.size() > 1) {
                g_Strokes.push_back(g_CurrentStroke);
                g_RedoStrokes.clear();
            }
            g_CurrentStroke.points.clear();
            InvalidateRect(hWnd, NULL, FALSE);
        }
        return 0;
    }

    case WM_SETCURSOR: {
        if (LOWORD(lParam) == HTCLIENT && (g_State == SELECTED || g_State == RESIZING || g_State == DRAWING)) return 1;
        return DefWindowProc(hWnd, message, wParam, lParam);
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hWnd, &ps);

        if (g_pRenderTarget) {
            g_pRenderTarget->BeginDraw();
            g_pRenderTarget->SetTransform(D2D1::Matrix3x2F::Identity());
            D2D1_SIZE_F size = g_pBackgroundBitmap ? g_pBackgroundBitmap->GetSize() : D2D1::SizeF(0, 0);

            if (g_pBackgroundBitmap) g_pRenderTarget->DrawBitmap(g_pBackgroundBitmap, D2D1::RectF(0.0f, 0.0f, size.width, size.height));
            if (g_pDimBrush) g_pRenderTarget->FillRectangle(D2D1::RectF(0.0f, 0.0f, size.width, size.height), g_pDimBrush);

            if (g_State == SELECTING || g_State == SELECTED || g_State == RESIZING || g_State == DRAWING) {
                float left = (float)min(g_ptStart.x, g_ptEnd.x);
                float right = (float)max(g_ptStart.x, g_ptEnd.x);
                float top = (float)min(g_ptStart.y, g_ptEnd.y);
                float bottom = (float)max(g_ptStart.y, g_ptEnd.y);
                D2D1_RECT_F selRect = D2D1::RectF(left, top, right, bottom);

                if (left != right && top != bottom) {
                    g_pRenderTarget->PushAxisAlignedClip(selRect, D2D1_ANTIALIAS_MODE_ALIASED);
                    if (g_pBackgroundBitmap) g_pRenderTarget->DrawBitmap(g_pBackgroundBitmap, D2D1::RectF(0.0f, 0.0f, size.width, size.height));

                    for (const auto& stroke : g_Strokes) RenderSingleStroke(g_pRenderTarget, stroke);
                    if (g_IsDrawingStroke) RenderSingleStroke(g_pRenderTarget, g_CurrentStroke);

                    g_pRenderTarget->PopAxisAlignedClip();
                    if (g_pBorderBrush) g_pRenderTarget->DrawRectangle(selRect, g_pBorderBrush, 1.0f);
                }

                if ((g_State == SELECTED || (g_State == DRAWING && !g_IsDrawingStroke)) && g_pTextFormatUI && !g_IsCheckingNewSelection && !g_hEditCtrl) {
                    for (const auto& btn : g_Buttons) {
                        bool isActiveTool = (g_State == DRAWING && btn.isTool &&
                            ((btn.id == BTN_TOOL_PEN && g_CurrentTool == TOOL_PEN) ||
                                (btn.id == BTN_TOOL_LINE && g_CurrentTool == TOOL_LINE) ||
                                (btn.id == BTN_TOOL_ARROW && g_CurrentTool == TOOL_ARROW) ||
                                (btn.id == BTN_TOOL_RECT && g_CurrentTool == TOOL_RECT) ||
                                (btn.id == BTN_TOOL_HIGHLIGHT && g_CurrentTool == TOOL_HIGHLIGHT) ||
                                (btn.id == BTN_TOOL_TEXT && g_CurrentTool == TOOL_TEXT)));

                        ID2D1SolidColorBrush* bgBrush = isActiveTool ? g_pBorderBrush : g_pButtonBrush;
                        ID2D1SolidColorBrush* txtBrush = isActiveTool ? g_pButtonBrush : g_pTextBrush;

                        g_pRenderTarget->FillRectangle(btn.rect, bgBrush);
                        g_pRenderTarget->DrawTextW(btn.text, wcslen(btn.text), g_pTextFormatUI, btn.rect, txtBrush);
                    }
                }

                if ((g_State == SELECTING || g_State == RESIZING || g_State == SELECTED || (g_State == DRAWING && !g_IsDrawingStroke)) && g_pTextFormatUI) {
                    float dpiScale = GetDPIScale();
                    int w = (int)abs(right - left);
                    int h = (int)abs(bottom - top);

                    wchar_t dimText[64];
                    float boxWidth = 80.0f;

                    if (g_State == SELECTED || g_State == DRAWING || g_State == RESIZING) {
                        swprintf_s(dimText, 64, L"%d x %d | %dpx", w, h, (int)g_PenThickness);
                        boxWidth = 140.0f;
                    }
                    else {
                        swprintf_s(dimText, 64, L"%d x %d", w, h);
                        boxWidth = 80.0f;
                    }

                    D2D1_RECT_F dimRect = D2D1::RectF(left, top - (25.0f * dpiScale), left + (boxWidth * dpiScale), top);
                    if (top < 25.0f * dpiScale) dimRect = D2D1::RectF(left, bottom, left + (boxWidth * dpiScale), bottom + (25.0f * dpiScale));

                    g_pRenderTarget->FillRectangle(dimRect, g_pButtonBrush);
                    g_pRenderTarget->DrawTextW(dimText, wcslen(dimText), g_pTextFormatUI, dimRect, g_pTextBrush);
                }
            }
            g_pRenderTarget->EndDraw();
        }
        EndPaint(hWnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND: return 1;

    case WM_KEYDOWN:
        if (g_hEditCtrl) return 0;

        if (wParam == 'C' && GetKeyState(VK_CONTROL) < 0 && (g_State == SELECTED || g_State == DRAWING)) ExportSelection(true);
        else if (wParam == 'S' && GetKeyState(VK_CONTROL) < 0 && (g_State == SELECTED || g_State == DRAWING)) ExportSelection(false);
        else if (wParam == 'Z' && GetKeyState(VK_CONTROL) < 0) {
            if (!g_Strokes.empty()) {
                g_RedoStrokes.push_back(g_Strokes.back());
                g_Strokes.pop_back();
                InvalidateRect(hWnd, NULL, FALSE);
            }
        }
        else if (wParam == 'Y' && GetKeyState(VK_CONTROL) < 0) {
            if (!g_RedoStrokes.empty()) {
                g_Strokes.push_back(g_RedoStrokes.back());
                g_RedoStrokes.pop_back();
                InvalidateRect(hWnd, NULL, FALSE);
            }
        }
        else if (wParam == VK_ESCAPE) DestroyWindow(hWnd);
        break;

    case WM_DESTROY:
        SafeRelease(&g_pHighlightLayer);
        SafeRelease(&g_pStrokeStyle);
        SafeRelease(&g_pDimBrush);
        SafeRelease(&g_pBorderBrush);
        SafeRelease(&g_pButtonBrush);
        SafeRelease(&g_pTextBrush);
        SafeRelease(&g_pTextFormatUI);
        SafeRelease(&g_pTextFormatDraw);
        SafeRelease(&g_pBackgroundBitmap);
        SafeRelease(&g_pRenderTarget);
        g_hOverlayWnd = NULL;
        g_State = WAITING;
        g_IsToolActive = false;
        g_Buttons.clear();
        g_Strokes.clear();
        g_RedoStrokes.clear();
        g_IsDrawingStroke = false;
        g_IsCheckingNewSelection = false;
        g_hEditCtrl = NULL;

        std::vector<BYTE>().swap(g_RawPixels);
        g_RawWidth = 0;
        g_RawHeight = 0;

        SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
        break;

    default: return DefWindowProc(hWnd, message, wParam, lParam);
    }
    return 0;
}

LRESULT CALLBACK HiddenWndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_HOTKEY:
        if (wParam == HOTKEY_ID && g_hOverlayWnd == NULL) {
            int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
            int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
            int w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
            int h = GetSystemMetrics(SM_CYVIRTUALSCREEN);

            g_hOverlayWnd = CreateWindowEx(
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
                L"HumbleShotOverlayWnd", L"",
                WS_POPUP | WS_VISIBLE,
                x, y, w, h, NULL, NULL, GetModuleHandle(NULL), NULL
            );
            SetFocus(g_hOverlayWnd);
        }
        break;
    case WM_TRAYICON:
        if (LOWORD(lParam) == WM_RBUTTONUP) {
            POINT pt;
            GetCursorPos(&pt);
            HMENU hMenu = CreatePopupMenu();
            InsertMenu(hMenu, -1, MF_BYPOSITION | MF_STRING, ID_TRAY_SETTINGS, L"Settings...");
            InsertMenu(hMenu, -1, MF_BYPOSITION | MF_SEPARATOR, 0, NULL);
            InsertMenu(hMenu, -1, MF_BYPOSITION | MF_STRING, ID_TRAY_QUIT, L"Quit");

            SetForegroundWindow(hWnd);
            TrackPopupMenu(hMenu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hWnd, NULL);
            DestroyMenu(hMenu);
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == ID_TRAY_QUIT) DestroyWindow(hWnd);
        else if (LOWORD(wParam) == ID_TRAY_SETTINGS) {
            if (g_hSettingsWnd == NULL) {
                g_hSettingsWnd = CreateWindowExW(
                    WS_EX_DLGMODALFRAME, L"HumbleShotSettingsWnd", L"App Settings",
                    WS_VISIBLE | WS_SYSMENU | WS_CAPTION, CW_USEDEFAULT, CW_USEDEFAULT, 300, 230,
                    NULL, NULL, GetModuleHandle(NULL), NULL
                );
            }
            else SetForegroundWindow(g_hSettingsWnd);
        }
        break;
    case WM_DESTROY:
        if (g_hOverlayWnd) DestroyWindow(g_hOverlayWnd);
        if (g_hSettingsWnd) DestroyWindow(g_hSettingsWnd);
        Shell_NotifyIcon(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        break;
    default: return DefWindowProc(hWnd, message, wParam, lParam);
    }
    return 0;
}

int APIENTRY wWinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPWSTR lpCmdLine, _In_ int nCmdShow) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    INITCOMMONCONTROLSEX icex;
    icex.dwSize = sizeof(INITCOMMONCONTROLSEX);
    icex.dwICC = ICC_HOTKEY_CLASS | ICC_BAR_CLASSES;
    InitCommonControlsEx(&icex);

    LoadSettings();

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_pD2DFactory);
    CoCreateInstance(CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g_pWICFactory));
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&g_pDWriteFactory));

    WNDCLASSEX wcexHidden = { sizeof(WNDCLASSEX) };
    wcexHidden.lpfnWndProc = HiddenWndProc;
    wcexHidden.hInstance = hInstance;
    wcexHidden.lpszClassName = L"HumbleShotHiddenWnd";
    RegisterClassEx(&wcexHidden);

    WNDCLASSEX wcexOverlay = { sizeof(WNDCLASSEX) };
    wcexOverlay.lpfnWndProc = OverlayWndProc;
    wcexOverlay.hInstance = hInstance;
    wcexOverlay.hCursor = LoadCursor(NULL, IDC_CROSS);
    wcexOverlay.lpszClassName = L"HumbleShotOverlayWnd";
    RegisterClassEx(&wcexOverlay);

    WNDCLASSEX wcexSettings = { sizeof(WNDCLASSEX) };
    wcexSettings.lpfnWndProc = SettingsWndProc;
    wcexSettings.hInstance = hInstance;
    wcexSettings.hIcon = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_APPICON));
    wcexSettings.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wcexSettings.lpszClassName = L"HumbleShotSettingsWnd";
    RegisterClassEx(&wcexSettings);

    g_hHiddenWnd = CreateWindowEx(0, L"HumbleShotHiddenWnd", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, hInstance, NULL);

    g_nid.cbSize = sizeof(NOTIFYICONDATA);
    g_nid.hWnd = g_hHiddenWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAYICON;
    g_nid.hIcon = LoadIcon(hInstance, MAKEINTRESOURCE(IDI_APPICON));
    if (g_nid.hIcon == NULL) g_nid.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"HumbleShot");
    Shell_NotifyIcon(NIM_ADD, &g_nid);

    RegisterHotKey(g_hHiddenWnd, HOTKEY_ID, g_HotKey_Mods, g_HotKey_VK);

    MSG msg;
    while (GetMessage(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }

    SafeRelease(&g_pTextFormatUI);
    SafeRelease(&g_pTextFormatDraw);
    SafeRelease(&g_pDWriteFactory);
    SafeRelease(&g_pWICFactory);
    SafeRelease(&g_pD2DFactory);
    CoUninitialize();

    return (int)msg.wParam;
}