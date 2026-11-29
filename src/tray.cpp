#include "tray.h"

#include "app_controller.h"
#include "qrcodegen.hpp"
#include "res/resource.h"
#include "win32_utils.h"

#include <algorithm>
#include <cstring>

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

#define WIDEN_(x) L##x
#define WIDEN(x)  WIDEN_(x)

namespace {
constexpr UINT WM_TRAYICON = WM_APP + 1;
constexpr UINT WM_TRAY_SET_VISIBILITY = WM_APP + 2;
constexpr UINT WM_TRAY_SHOW_QR = WM_APP + 3;
constexpr UINT TRAY_COMMAND_EXIT = 1001;
constexpr UINT TRAY_COMMAND_SHOW_ADDRESS_BASE = 1100;
constexpr UINT TRAY_COMMAND_EMERGENCY_EXIT = 1201;
constexpr UINT TRAY_COMMAND_ABORT = 1202;
constexpr UINT TRAY_COMMAND_PAUSE = 1203;
constexpr UINT TRAY_COMMAND_RESUME = 1204;
constexpr UINT TRAY_COMMAND_RANDOM_DELAY_OFF = 1205;
constexpr UINT TRAY_COMMAND_RANDOM_DELAY_ON = 1206;
constexpr UINT TRAY_COMMAND_DOUBLE_DELAY_OFF = 1207;
constexpr UINT TRAY_COMMAND_DOUBLE_DELAY_ON = 1208;
constexpr UINT TRAY_COMMAND_INPUT_ON = 1209;
constexpr UINT TRAY_COMMAND_INPUT_OFF = 1210;
constexpr UINT TRAY_COMMAND_ABOUT = 1211;
constexpr UINT TRAY_COMMAND_HIDE_TRAY = 1212;
constexpr UINT TRAY_COMMAND_SHOW_TRAY = 1213;
constexpr UINT TRAY_COMMAND_DELETE_PROGRAM_FILE = 1214;
constexpr UINT QR_CONTROL_ADDRESS = 1301;
constexpr UINT QR_COMMAND_COPY_ADDRESS = 1302;
constexpr UINT QR_COMMAND_CLOSE = 1303;
constexpr UINT QR_COMMAND_CLOSE_BUTTON = 1304;
constexpr UINT QR_ADDRESS_CONTEXT_COPY = 1305;
constexpr UINT QR_ADDRESS_CONTEXT_SELECT_ALL = 1306;
constexpr wchar_t QR_WINDOW_CLASS_NAME[] = L"RinpQrCodeWindow";
constexpr int kQrModulePixelsAt96Dpi = 8;
constexpr int kQrQuietZoneModules = 2;
constexpr int kQrWindowMarginAt96Dpi = 12;
constexpr int kQrAddressMinWidthAt96Dpi = 172;

UINT getSystemDpi() {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    using GetDpiForSystemFunction = UINT(WINAPI*)();
    auto getDpiForSystem = user32 == nullptr
        ? nullptr
        : reinterpret_cast<GetDpiForSystemFunction>(
            GetProcAddress(user32, "GetDpiForSystem")
        );
    if (getDpiForSystem != nullptr) {
        UINT dpi = getDpiForSystem();
        if (dpi != 0) return dpi;
    }

    HDC screen = GetDC(nullptr);
    if (screen == nullptr) return 96;
    int dpi = GetDeviceCaps(screen, LOGPIXELSX);
    ReleaseDC(nullptr, screen);
    return dpi > 0 ? static_cast<UINT>(dpi) : 96;
}

HFONT createMessageFontForDpi(UINT dpi) {
    NONCLIENTMETRICSW metrics = {};
    metrics.cbSize = sizeof(metrics);

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    using SystemParametersInfoForDpiFunction = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT);
    auto systemParametersInfoForDpi = user32 == nullptr
        ? nullptr
        : reinterpret_cast<SystemParametersInfoForDpiFunction>(
            GetProcAddress(user32, "SystemParametersInfoForDpi")
        );

    if (systemParametersInfoForDpi != nullptr) {
        if (systemParametersInfoForDpi(
            SPI_GETNONCLIENTMETRICS,
            sizeof(metrics),
            &metrics,
            0,
            dpi
        )) {
            return CreateFontIndirectW(&metrics.lfMessageFont);
        }
    }

    if (!SystemParametersInfoW(
        SPI_GETNONCLIENTMETRICS,
        sizeof(metrics),
        &metrics,
        0
    )) {
        return nullptr;
    }

    metrics.lfMessageFont.lfHeight = MulDiv(
        metrics.lfMessageFont.lfHeight,
        dpi,
        getSystemDpi()
    );
    HFONT font = CreateFontIndirectW(&metrics.lfMessageFont);
    if (font != nullptr) return font;

    return CreateFontW(
        -MulDiv(9, dpi, 60),
        0,
        0,
        0,
        FW_NORMAL,
        FALSE,
        FALSE,
        FALSE,
        DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE,
        L"Segoe UI"
    );
}

UINT getMonitorDpi(HMONITOR monitor) {
    using GetDpiForMonitorFunction = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore != nullptr) {
        auto getDpiForMonitor = reinterpret_cast<GetDpiForMonitorFunction>(
            GetProcAddress(shcore, "GetDpiForMonitor")
        );
        if (getDpiForMonitor != nullptr) {
            UINT dpiX = 0;
            UINT dpiY = 0;
            HRESULT result = getDpiForMonitor(monitor, 0, &dpiX, &dpiY);
            FreeLibrary(shcore);
            if (SUCCEEDED(result) && dpiX != 0) return dpiX;
        } else {
            FreeLibrary(shcore);
        }
    }

    return getSystemDpi();
}

bool adjustWindowRectForDpi(RECT& rect, DWORD style, DWORD extendedStyle, UINT dpi) {
    using AdjustWindowRectExForDpiFunction = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    auto adjustWindowRectExForDpi = user32 == nullptr
        ? nullptr
        : reinterpret_cast<AdjustWindowRectExForDpiFunction>(
            GetProcAddress(user32, "AdjustWindowRectExForDpi")
        );
    if (adjustWindowRectExForDpi != nullptr) {
        return adjustWindowRectExForDpi(&rect, style, FALSE, extendedStyle, dpi) != FALSE;
    }
    return AdjustWindowRectEx(&rect, style, FALSE, extendedStyle) != FALSE;
}

void showAboutDialog(HWND hwnd) {
    const wchar_t* title = L"关于 rinp";
    const wchar_t* text =
        L"rinp "
        L"" WIDEN(APP_VERSION) L"\n"
        L"一个快捷输入工具\n\n"

        L"作者: metosank\n"
        L"GitHub: https://github.com/metosank/rinp\n"
    ;

    MessageBoxW(hwnd, text, title, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
}
}

TrayController::TrayController(
    AppController& app,
    uint16_t port,
    std::string secretPath
)
    : app_(app),
      port_(port),
      secretPath_(std::move(secretPath)) {
}

LRESULT CALLBACK TrayController::windowProc(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    auto* controller = reinterpret_cast<TrayController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        controller = static_cast<TrayController*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(controller));
    }

    if (controller != nullptr) {
        return controller->handleMessage(hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK TrayController::qrWindowProc(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    auto* controller = reinterpret_cast<TrayController*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        controller = static_cast<TrayController*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(controller));
        controller->qrWindow_ = hwnd;
    }

    if (controller != nullptr) {
        return controller->handleQrWindowMessage(hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK TrayController::qrAddressProc(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    auto* controller = reinterpret_cast<TrayController*>(
        GetWindowLongPtrW(hwnd, GWLP_USERDATA)
    );
    if (controller != nullptr) {
        return controller->handleQrAddressMessage(hwnd, message, wParam, lParam);
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT TrayController::handleMessage(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    if (message == WM_TIMER) {
        constexpr UINT_PTR kStopCheckTimerId = 0xBEEF;
        if (wParam == kStopCheckTimerId && stopping_.load()) {
            EndMenu();
        }
        return 0;
    }

    if (message == WM_TRAY_SHOW_QR) {
        size_t index = static_cast<size_t>(wParam);
        if (index >= localAddresses_.size()) {
            win32::reportError("所选 URL 已不可用");
            return 0;
        }
        showQrCode(hwnd, localAddresses_[index]);
        return 0;
    }

    if (message == WM_COMMAND) {
        UINT command = LOWORD(wParam);
        if (command >= TRAY_COMMAND_SHOW_ADDRESS_BASE &&
            command < TRAY_COMMAND_SHOW_ADDRESS_BASE + localAddresses_.size()) {
            size_t index = command - TRAY_COMMAND_SHOW_ADDRESS_BASE;
            if (!PostMessageW(hwnd, WM_TRAY_SHOW_QR, static_cast<WPARAM>(index), 0)) {
                win32::reportError("无法打开二维码窗口");
            }
            return 0;
        }

        switch (command) {
        case TRAY_COMMAND_EMERGENCY_EXIT:
            app_.emergencyExit();
            return 0;
        case TRAY_COMMAND_ABORT:
            app_.abortInput();
            return 0;
        case TRAY_COMMAND_PAUSE:
        case TRAY_COMMAND_INPUT_OFF:
            app_.pauseInput();
            return 0;
        case TRAY_COMMAND_RESUME:
        case TRAY_COMMAND_INPUT_ON:
            app_.resumeInput();
            return 0;
        case TRAY_COMMAND_RANDOM_DELAY_OFF:
            app_.setRandomDelayEnabled(false);
            return 0;
        case TRAY_COMMAND_RANDOM_DELAY_ON:
            app_.setRandomDelayEnabled(true);
            return 0;
        case TRAY_COMMAND_DOUBLE_DELAY_OFF:
            app_.setUnicodeDelayDoubleEnabled(false);
            return 0;
        case TRAY_COMMAND_DOUBLE_DELAY_ON:
            app_.setUnicodeDelayDoubleEnabled(true);
            return 0;
        case TRAY_COMMAND_ABOUT:
            showAboutDialog(hwnd);
            return 0;
        case TRAY_COMMAND_HIDE_TRAY:
            app_.hideTrayIcon();
            return 0;
        case TRAY_COMMAND_SHOW_TRAY:
            app_.showTrayIcon();
            return 0;
        case TRAY_COMMAND_DELETE_PROGRAM_FILE:
            app_.deleteProgramFile();
            return 0;
        case TRAY_COMMAND_EXIT:
            app_.requestExit();
            DestroyWindow(hwnd);
            return 0;
        default:
            break;
        }
    }

    if (message == WM_DESTROY) {
        if (qrWindow_ != nullptr && IsWindow(qrWindow_)) {
            DestroyWindow(qrWindow_);
        }
        removeTrayIcon(hwnd);
        trayIconVisible_.store(false);
        PostQuitMessage(0);
        return 0;
    }

    if (message == WM_TRAYICON &&
        (lParam == WM_LBUTTONUP || lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU)) {
        showMenu(hwnd);
        return 0;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT TrayController::handleQrWindowMessage(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    switch (message) {
    case WM_CREATE: {
        qrFont_ = createMessageFontForDpi(qrDpi_);
        HWND address = CreateWindowExW(
            WS_EX_CLIENTEDGE,
            L"EDIT",
            qrAddressWide_.c_str(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY,
            12,
            12,
            1,
            28,
            hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(QR_CONTROL_ADDRESS)),
            GetModuleHandleW(nullptr),
            nullptr
        );
        HWND copyButton = CreateWindowExW(
            0,
            L"BUTTON",
            L"复制",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            1,
            12,
            60,
            28,
            hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(QR_COMMAND_COPY_ADDRESS)),
            GetModuleHandleW(nullptr),
            nullptr
        );
        HWND closeButton = CreateWindowExW(
            0,
            L"BUTTON",
            L"关闭",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            1,
            12,
            60,
            28,
            hwnd,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(QR_COMMAND_CLOSE_BUTTON)),
            GetModuleHandleW(nullptr),
            nullptr
        );
        if (address == nullptr || copyButton == nullptr || closeButton == nullptr) return -1;

        SetWindowLongPtrW(address, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        SetLastError(ERROR_SUCCESS);
        qrAddressDefaultProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
            address,
            GWLP_WNDPROC,
            reinterpret_cast<LONG_PTR>(&TrayController::qrAddressProc)
        ));
        if (qrAddressDefaultProc_ == nullptr) {
            DWORD error = GetLastError();
            if (error != ERROR_SUCCESS) {
                SetWindowLongPtrW(address, GWLP_USERDATA, 0);
                return -1;
            }
            qrAddressDefaultProc_ = DefWindowProcW;
        }

        if (qrFont_ != nullptr) {
            SendMessageW(address, WM_SETFONT, reinterpret_cast<WPARAM>(qrFont_), TRUE);
            SendMessageW(copyButton, WM_SETFONT, reinterpret_cast<WPARAM>(qrFont_), TRUE);
            SendMessageW(closeButton, WM_SETFONT, reinterpret_cast<WPARAM>(qrFont_), TRUE);
        }
        return 0;
    }
    case WM_SIZE: {
        RECT client = {};
        GetClientRect(hwnd, &client);
        const int margin = MulDiv(12, qrDpi_, 96);
        const int buttonWidth = MulDiv(60, qrDpi_, 96);
        const int controlGap = MulDiv(8, qrDpi_, 96);
        const int controlHeight = MulDiv(28, qrDpi_, 96);
        const int addressWidth = std::max(
            0,
            static_cast<int>(client.right) - margin * 2 - buttonWidth * 2 - controlGap * 2
        );
        MoveWindow(
            GetDlgItem(hwnd, QR_CONTROL_ADDRESS),
            margin,
            margin,
            addressWidth,
            controlHeight,
            TRUE
        );
        MoveWindow(
            GetDlgItem(hwnd, QR_COMMAND_COPY_ADDRESS),
            margin + addressWidth + controlGap,
            margin,
            buttonWidth,
            controlHeight,
            TRUE
        );
        MoveWindow(
            GetDlgItem(hwnd, QR_COMMAND_CLOSE_BUTTON),
            margin + addressWidth + controlGap * 2 + buttonWidth,
            margin,
            buttonWidth,
            controlHeight,
            TRUE
        );
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == QR_COMMAND_COPY_ADDRESS &&
            HIWORD(wParam) == BN_CLICKED) {
            if (!win32::copyTextToClipboard(hwnd, qrAddress_)) {
                win32::reportError("无法将 URL 复制到剪贴板");
            }
            return 0;
        }
        if (LOWORD(wParam) == QR_COMMAND_CLOSE) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == QR_COMMAND_CLOSE_BUTTON &&
            HIWORD(wParam) == BN_CLICKED) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint = {};
        HDC hdc = BeginPaint(hwnd, &paint);
        RECT client = {};
        GetClientRect(hwnd, &client);
        FillRect(hdc, &client, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));

        if (qrSize_ > 0 &&
            qrModules_.size() == static_cast<size_t>(qrSize_) * qrSize_) {
            const int margin = MulDiv(kQrWindowMarginAt96Dpi, qrDpi_, 96);
            const int rowHeight = MulDiv(28, qrDpi_, 96);
            const int rowGap = MulDiv(8, qrDpi_, 96);
            const int top = margin + rowHeight + rowGap;
            const int maxModulePixels = MulDiv(kQrModulePixelsAt96Dpi, qrDpi_, 96);
            const int moduleCount = qrSize_ + kQrQuietZoneModules * 2;
            const int availableWidth = std::max(
                0,
                static_cast<int>(client.right) - margin * 2
            );
            const int availableHeight = std::max(
                0,
                static_cast<int>(client.bottom) - top - margin
            );
            const int modulePixels = std::min(
                maxModulePixels,
                std::min(availableWidth / moduleCount, availableHeight / moduleCount)
            );
            if (modulePixels > 0) {
                const int codePixels = moduleCount * modulePixels;
                const int originX = (client.right - codePixels) / 2;
                const int originY = top + (availableHeight - codePixels) / 2;
                HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
                for (int y = 0; y < qrSize_; ++y) {
                    for (int x = 0; x < qrSize_; ++x) {
                        size_t index = static_cast<size_t>(y) * qrSize_ + x;
                        if (qrModules_[index] == 0) continue;
                        RECT module = {
                            originX + (x + kQrQuietZoneModules) * modulePixels,
                            originY + (y + kQrQuietZoneModules) * modulePixels,
                            originX + (x + kQrQuietZoneModules + 1) * modulePixels,
                            originY + (y + kQrQuietZoneModules + 1) * modulePixels
                        };
                        FillRect(hdc, &module, black);
                    }
                }
            }
        }
        EndPaint(hwnd, &paint);
        return 0;
    }
    case WM_NCDESTROY:
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        if (qrFont_ != nullptr) {
            DeleteObject(qrFont_);
            qrFont_ = nullptr;
        }
        qrWindow_ = nullptr;
        qrAddress_.clear();
        qrAddressWide_.clear();
        qrModules_.clear();
        qrSize_ = 0;
        qrDpi_ = 96;
        return DefWindowProcW(hwnd, message, wParam, lParam);
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT TrayController::handleQrAddressMessage(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    if (message == WM_CONTEXTMENU) {
        HMENU menu = CreatePopupMenu();
        if (menu != nullptr) {
            DWORD selectionStart = 0;
            DWORD selectionEnd = 0;
            SendMessageW(
                hwnd,
                EM_GETSEL,
                reinterpret_cast<WPARAM>(&selectionStart),
                reinterpret_cast<LPARAM>(&selectionEnd)
            );
            const bool hasSelection = selectionStart != selectionEnd;
            const bool allSelected =
                selectionStart == 0 &&
                selectionEnd >= static_cast<DWORD>(GetWindowTextLengthW(hwnd));
            AppendMenuW(
                menu,
                hasSelection ? MF_STRING : MF_GRAYED | MF_STRING,
                QR_ADDRESS_CONTEXT_COPY,
                L"复制"
            );
            AppendMenuW(
                menu,
                allSelected ? MF_GRAYED | MF_STRING : MF_STRING,
                QR_ADDRESS_CONTEXT_SELECT_ALL,
                L"全选"
            );

            POINT point = {
                static_cast<short>(LOWORD(lParam)),
                static_cast<short>(HIWORD(lParam))
            };
            if (point.x == -1 && point.y == -1) {
                RECT bounds = {};
                GetWindowRect(hwnd, &bounds);
                point.x = bounds.left + (bounds.right - bounds.left) / 2;
                point.y = bounds.top + (bounds.bottom - bounds.top) / 2;
            }

            UINT command = TrackPopupMenu(
                menu,
                TPM_RIGHTBUTTON | TPM_RETURNCMD,
                point.x,
                point.y,
                0,
                hwnd,
                nullptr
            );
            DestroyMenu(menu);
            if (command == QR_ADDRESS_CONTEXT_COPY) {
                SendMessageW(hwnd, WM_COPY, 0, 0);
                return 0;
            }
            if (command == QR_ADDRESS_CONTEXT_SELECT_ALL) {
                SendMessageW(hwnd, EM_SETSEL, 0, -1);
                return 0;
            }
            return 0;
        }
    }

    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        LRESULT result = CallWindowProcW(
            qrAddressDefaultProc_,
            hwnd,
            message,
            wParam,
            lParam
        );
        qrAddressDefaultProc_ = nullptr;
        return result;
    }

    return CallWindowProcW(qrAddressDefaultProc_, hwnd, message, wParam, lParam);
}

void TrayController::showQrCode(HWND owner, const std::string& address) {
    if (qrWindow_ != nullptr && IsWindow(qrWindow_)) {
        DestroyWindow(qrWindow_);
    }

    std::wstring addressWide;
    if (!win32::utf8ToUtf16(address.data(), address.size(), addressWide)) {
        win32::reportError("URL 无法转换为窗口文本");
        return;
    }

    int size = 0;
    std::vector<uint8_t> modules;
    try {
        qrcodegen::QrCode qrCode = qrcodegen::QrCode::encodeText(
            address.c_str(),
            qrcodegen::QrCode::Ecc::LOW
        );
        size = qrCode.getSize();
        modules.reserve(static_cast<size_t>(size) * size);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                modules.push_back(qrCode.getModule(x, y) ? 1 : 0);
            }
        }
    } catch (const qrcodegen::data_too_long&) {
        win32::reportError("URL 太长，无法生成二维码");
        return;
    }

    qrAddress_ = address;
    qrAddressWide_ = std::move(addressWide);
    qrModules_ = std::move(modules);
    qrSize_ = size;

    constexpr DWORD kWindowStyle = WS_POPUP | WS_BORDER;
    constexpr DWORD kExtendedStyle = 0;
    POINT cursor = {};
    GetCursorPos(&cursor);
    HMONITOR monitor = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    const UINT dpi = getMonitorDpi(monitor);
    qrDpi_ = dpi;

    const int margin = MulDiv(kQrWindowMarginAt96Dpi, dpi, 96);
    const int modulePixels = MulDiv(kQrModulePixelsAt96Dpi, dpi, 96);
    const int quietZone = kQrQuietZoneModules;
    const int rowHeight = MulDiv(28, dpi, 96);
    const int rowGap = MulDiv(8, dpi, 96);
    const int buttonWidth = MulDiv(60, dpi, 96);
    const int buttonGap = MulDiv(8, dpi, 96);
    const int qrSide = (qrSize_ + quietZone * 2) * modulePixels;
    const int controlsWidth = margin * 2 + buttonWidth * 2 + buttonGap * 2 +
        MulDiv(kQrAddressMinWidthAt96Dpi, dpi, 96);
    const int clientWidth = std::max(qrSide + margin * 2, controlsWidth);
    const int clientHeight = margin * 2 + rowHeight + rowGap + qrSide;
    RECT windowRect = {
        0,
        0,
        clientWidth,
        clientHeight
    };
    if (!adjustWindowRectForDpi(windowRect, kWindowStyle, kExtendedStyle, dpi)) {
        win32::reportError("无法计算二维码窗口尺寸");
        qrAddress_.clear();
        qrAddressWide_.clear();
        qrModules_.clear();
        qrSize_ = 0;
        qrDpi_ = 96;
        return;
    }

    const int width = windowRect.right - windowRect.left;
    const int height = windowRect.bottom - windowRect.top;
    MONITORINFO monitorInfo = {};
    monitorInfo.cbSize = sizeof(monitorInfo);
    int x = cursor.x - width / 2;
    int y = cursor.y - height / 2;
    if (GetMonitorInfoW(monitor, &monitorInfo)) {
        const RECT& workArea = monitorInfo.rcWork;
        x = std::max(
            static_cast<int>(workArea.left),
            std::min(x, static_cast<int>(workArea.right) - width)
        );
        y = std::max(
            static_cast<int>(workArea.top),
            std::min(y, static_cast<int>(workArea.bottom) - height)
        );
    }

    HWND qrWindow = CreateWindowExW(
        kExtendedStyle,
        QR_WINDOW_CLASS_NAME,
        L"可用 URL 二维码",
        kWindowStyle,
        x,
        y,
        width,
        height,
        owner,
        nullptr,
        GetModuleHandleW(nullptr),
        this
    );
    if (qrWindow == nullptr) {
        win32::reportError("无法创建二维码窗口");
        qrAddress_.clear();
        qrAddressWide_.clear();
        qrModules_.clear();
        qrSize_ = 0;
        return;
    }

    ShowWindow(qrWindow, SW_SHOWNORMAL);
    SetForegroundWindow(qrWindow);
}

void TrayController::showMenu(HWND hwnd) {
    if (stopping_.load()) {
        DestroyWindow(hwnd);
        return;
    }

    bool hasValidAddresses = refreshLocalAddresses();

    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) return;

    AppendMenuW(menu, MF_DISABLED | MF_STRING, 0, L"快捷键  点击执行");
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_EMERGENCY_EXIT, L"Ctrl+Shift+Z  紧急退出");
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_ABORT, L"Ctrl+Shift+X  中止");
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_PAUSE, L"Ctrl+Shift+C  暂停");
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_RESUME, L"Ctrl+Shift+V  恢复");
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_SHOW_TRAY, L"Ctrl+Shift+B  显示托盘图标");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_DISABLED | MF_STRING, 0, L"状态  点击切换");
    AppendMenuW(
        menu,
        MF_STRING,
        app_.isInputEnabled() ? TRAY_COMMAND_INPUT_OFF : TRAY_COMMAND_INPUT_ON,
        app_.isInputEnabled() ? L"输入状态: 已启用" : L"输入状态: 已暂停"
    );
    AppendMenuW(
        menu,
        MF_STRING,
        app_.isRandomDelayEnabled() ? TRAY_COMMAND_RANDOM_DELAY_OFF : TRAY_COMMAND_RANDOM_DELAY_ON,
        app_.isRandomDelayEnabled() ? L"随机延迟: 已开启" : L"随机延迟: 已关闭"
    );
    AppendMenuW(
        menu,
        MF_STRING,
        app_.isUnicodeDelayDoubleEnabled() ? TRAY_COMMAND_DOUBLE_DELAY_OFF : TRAY_COMMAND_DOUBLE_DELAY_ON,
        app_.isUnicodeDelayDoubleEnabled() ? L"增倍延迟: 已开启" : L"增倍延迟: 已关闭"
    );
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    AppendMenuW(menu, MF_DISABLED | MF_STRING, 0, L"可用URL  点击显示二维码");
    if(!hasValidAddresses) {
        AppendMenuW(menu, MF_GRAYED | MF_STRING, 0, L"[未发现可用地址]");
    }
    for (size_t index = 0; index < localAddresses_.size(); ++index) {
        std::wstring address;
        if (!win32::utf8ToUtf16(
            localAddresses_[index].c_str(),
            localAddresses_[index].size(),
            address
        )) {
            continue;
        }
        AppendMenuW(
            menu,
            index == 0 ? MF_GRAYED | MF_STRING : MF_STRING,
            TRAY_COMMAND_SHOW_ADDRESS_BASE + index,
            address.c_str()
        );
    }

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_ABOUT, L"关于");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_HIDE_TRAY, L"隐藏托盘图标");
    bool programFileDeleted = app_.isProgramFileDeleted();
    AppendMenuW(
        menu,
        programFileDeleted ? MF_GRAYED : MF_STRING,
        TRAY_COMMAND_DELETE_PROGRAM_FILE,
        programFileDeleted ? L"文件已删除" : L"删除程序文件"
    );
    AppendMenuW(menu, MF_STRING, TRAY_COMMAND_EXIT, L"退出");

    POINT point = {};
    GetCursorPos(&point);
    SetForegroundWindow(hwnd);

    constexpr UINT_PTR kStopCheckTimerId = 0xBEEF;
    SetTimer(hwnd, kStopCheckTimerId, 100, nullptr);

    TrackPopupMenu(menu, TPM_RIGHTBUTTON, point.x, point.y, 0, hwnd, nullptr);
    KillTimer(hwnd, kStopCheckTimerId);
    DestroyMenu(menu);

    if (stopping_.load()) {
        DestroyWindow(hwnd);
        return;
    }

    PostMessageA(hwnd, WM_NULL, 0, 0);
}

bool TrayController::refreshLocalAddresses() {
    return win32::resolveLocalAddresses(port_, secretPath_, localAddresses_);
}

void TrayController::run() {
    threadId_.store(GetCurrentThreadId());
    const char className[] = "RinpTrayWindow";
    const HINSTANCE instance = GetModuleHandleA(nullptr);

    WNDCLASSA windowClass = {};
    windowClass.lpfnWndProc = &TrayController::windowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = className;

    if (RegisterClassA(&windowClass) == 0) {
        DWORD error = GetLastError();
        win32::reportError("无法注册托盘窗口类: %lu", error);
        threadId_.store(0);
        return;
    }

    WNDCLASSW qrWindowClass = {};
    qrWindowClass.lpfnWndProc = &TrayController::qrWindowProc;
    qrWindowClass.hInstance = instance;
    qrWindowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    qrWindowClass.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    qrWindowClass.lpszClassName = QR_WINDOW_CLASS_NAME;
    if (RegisterClassW(&qrWindowClass) == 0) {
        DWORD error = GetLastError();
        win32::reportError("无法注册二维码窗口类: %lu", error);
        UnregisterClassA(className, instance);
        threadId_.store(0);
        return;
    }

    ACCEL qrAcceleratorEntry = {
        FVIRTKEY,
        VK_ESCAPE,
        static_cast<WORD>(QR_COMMAND_CLOSE)
    };
    HACCEL qrAccelerator = CreateAcceleratorTableW(&qrAcceleratorEntry, 1);
    if (qrAccelerator == nullptr) {
        DWORD error = GetLastError();
        win32::reportError("无法创建二维码窗口键盘快捷键: %lu", error);
        UnregisterClassW(QR_WINDOW_CLASS_NAME, instance);
        UnregisterClassA(className, instance);
        threadId_.store(0);
        return;
    }

    HWND hwnd = CreateWindowExA(
        0,
        className,
        "rinp",
        0,
        0,
        0,
        0,
        0,
        nullptr,
        nullptr,
        windowClass.hInstance,
        this
    );

    if (hwnd == nullptr) {
        DWORD error = GetLastError();
        win32::reportError("无法创建托盘消息窗口: %lu", error);
        DestroyAcceleratorTable(qrAccelerator);
        UnregisterClassW(QR_WINDOW_CLASS_NAME, instance);
        UnregisterClassA(className, instance);
        threadId_.store(0);
        return;
    }

    if (!addTrayIcon(hwnd)) {
        DestroyWindow(hwnd);
        DestroyAcceleratorTable(qrAccelerator);
        UnregisterClassW(QR_WINDOW_CLASS_NAME, instance);
        UnregisterClassA(className, instance);
        threadId_.store(0);
        return;
    }
    trayIconVisible_.store(true);
    hwnd_.store(hwnd);

    MSG message = {};
    while (GetMessageA(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_TRAY_SET_VISIBILITY) {
            setTrayIconVisible(hwnd, message.wParam != 0);
            continue;
        }
        if (qrWindow_ != nullptr &&
            TranslateAcceleratorW(qrWindow_, qrAccelerator, &message) != 0) {
            continue;
        }
        TranslateMessage(&message);
        DispatchMessageA(&message);
    }

    if (qrWindow_ != nullptr && IsWindow(qrWindow_)) {
        DestroyWindow(qrWindow_);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
    DestroyAcceleratorTable(qrAccelerator);
    UnregisterClassW(QR_WINDOW_CLASS_NAME, instance);
    UnregisterClassA(className, instance);
    hwnd_.store(nullptr);
    threadId_.store(0);
}

void TrayController::stop() {
    stopping_.store(true);
    
    DWORD threadId = threadId_.load();
    if (threadId != 0) {
        HWND hwnd = hwnd_.load();
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, WM_CANCELMODE, 0, 0);
        }
        PostThreadMessageW(threadId, WM_QUIT, 0, 0);
    }
}

void TrayController::setVisible(bool visible) {
    DWORD threadId = threadId_.load();
    if (threadId != 0) PostThreadMessageW(threadId, WM_TRAY_SET_VISIBILITY, visible, 0);
}

bool TrayController::addTrayIcon(HWND hwnd) {
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_RINP_APP_ICON));
    if (nid.hIcon == nullptr) nid.hIcon = LoadIconA(nullptr, IDI_APPLICATION);
    std::strncpy(nid.szTip, "rinp", sizeof(nid.szTip) - 1);
    if (Shell_NotifyIconA(NIM_ADD, &nid) != FALSE) return true;

    DWORD error = GetLastError();
    win32::reportError("无法创建托盘图标: %lu", error);
    return false;
}

void TrayController::removeTrayIcon(HWND hwnd) {
    NOTIFYICONDATAA nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIconA(NIM_DELETE, &nid);
}

void TrayController::setTrayIconVisible(HWND hwnd, bool visible) {
    if (visible == trayIconVisible_.load()) return;
    if (visible) {
        if (addTrayIcon(hwnd)) trayIconVisible_.store(true);
    } else {
        removeTrayIcon(hwnd);
        trayIconVisible_.store(false);
    }
}
