#include "app_ui.h"

#include <dwmapi.h>
#include <shobjidl.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <tuple>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

namespace porttool {

namespace {

template <typename T>
void SafeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool PtInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

double NiceUpperBound(double maxVal, double minFloor) {
    if (maxVal < minFloor) return minFloor;
    double exp10 = std::pow(10.0, std::floor(std::log10(maxVal)));
    double frac  = maxVal / exp10;
    double nice  = 1.0;
    if (frac <= 1.2)      nice = 1.2;
    else if (frac <= 2.0) nice = 2.0;
    else if (frac <= 2.5) nice = 2.5;
    else if (frac <= 5.0) nice = 5.0;
    else                  nice = 10.0;
    return nice * exp10;
}

std::wstring FormatSecondsAgo(size_t n, size_t idx) {
    if (idx + 1 >= n) return L"Now";
    double secs = static_cast<double>(n - 1 - idx) * (static_cast<double>(kSampleIntervalMs) / 1000.0);
    wchar_t buf[32];
    swprintf_s(buf, L"-%.1fs", secs);
    return buf;
}

constexpr const wchar_t* kRunKeyPath     = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName   = L"PortTool";
constexpr const wchar_t* kAppPrefKeyPath = L"Software\\PortTool";

bool QueryStartWithWindows() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, sz = 0;
    bool exists = (RegQueryValueExW(hKey, kRunValueName, nullptr, &type, nullptr, &sz) == ERROR_SUCCESS &&
                   (type == REG_SZ || type == REG_EXPAND_SZ) && sz > sizeof(wchar_t));
    RegCloseKey(hKey);
    return exists;
}

bool SetStartWithWindows(bool enable) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            std::wstring cmd = L"\"" + std::wstring(exePath) + L"\" --minimized";
            DWORD bytes = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
            ok = (RegSetValueExW(hKey, kRunValueName, 0, REG_SZ,
                                 reinterpret_cast<const BYTE*>(cmd.c_str()), bytes) == ERROR_SUCCESS);
        }
    } else {
        LONG r = RegDeleteValueW(hKey, kRunValueName);
        ok = (r == ERROR_SUCCESS || r == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(hKey);
    return ok;
}

bool LoadMinimizeToTrayPref() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAppPrefKeyPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return true; // Default ON
    }
    DWORD val = 1, sz = sizeof(val);
    RegQueryValueExW(hKey, L"MinimizeToTray", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz);
    RegCloseKey(hKey);
    return val != 0;
}

void SaveMinimizeToTrayPref(bool enable) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kAppPrefKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD val = enable ? 1u : 0u;
        RegSetValueExW(hKey, L"MinimizeToTray", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
        RegCloseKey(hKey);
    }
}

void LoadLoggingPrefs(bool& outEnabled, uint32_t& outMaxHours, std::wstring& outDir) {
    outEnabled  = true;
    outMaxHours = 24;
    outDir      = TelemetryRecorder::GetDefaultStorageDir();

    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kAppPrefKeyPath, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return;
    }
    DWORD val = 1, sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"CaptureEnabled", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
        outEnabled = (val != 0);
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hKey, L"CaptureMaxHours", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
        outMaxHours = std::clamp<uint32_t>(val, 1, 24);
    }
    wchar_t dirBuf[MAX_PATH * 2]{};
    DWORD dirBytes = sizeof(dirBuf);
    if (RegQueryValueExW(hKey, L"CaptureLogDir", nullptr, nullptr, reinterpret_cast<LPBYTE>(dirBuf), &dirBytes) == ERROR_SUCCESS && dirBuf[0]) {
        outDir = dirBuf;
    }
    RegCloseKey(hKey);
}

void SaveLoggingPrefs(bool enabled, uint32_t maxHours, const std::wstring& dir) {
    HKEY hKey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kAppPrefKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr) == ERROR_SUCCESS) {
        DWORD en = enabled ? 1u : 0u;
        DWORD hr = std::clamp<uint32_t>(maxHours, 1, 24);
        RegSetValueExW(hKey, L"CaptureEnabled",  0, REG_DWORD, reinterpret_cast<const BYTE*>(&en), sizeof(en));
        RegSetValueExW(hKey, L"CaptureMaxHours", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&hr), sizeof(hr));
        if (!dir.empty()) {
            DWORD bytes = static_cast<DWORD>((dir.size() + 1) * sizeof(wchar_t));
            RegSetValueExW(hKey, L"CaptureLogDir", 0, REG_SZ, reinterpret_cast<const BYTE*>(dir.c_str()), bytes);
        }
        RegCloseKey(hKey);
    }
}

std::wstring PickFolderDialog(HWND owner, const std::wstring& initialDir) {
    std::wstring chosen;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg))) && dlg) {
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dlg->SetTitle(L"Select Telemetry Data Storage Folder");

        if (!initialDir.empty()) {
            IShellItem* initItem = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
                dlg->SetFolder(initItem);
                initItem->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    chosen = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    return chosen;
}

std::wstring PickLogFileDialog(HWND owner, const std::wstring& initialDir) {
    std::wstring chosen;
    IFileOpenDialog* dlg = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&dlg))) && dlg) {
        COMDLG_FILTERSPEC filters[] = {
            { L"Port Tool Telemetry Logs (*.ptlog)", L"*.ptlog" },
            { L"All Files (*.*)", L"*.*" }
        };
        dlg->SetFileTypes(2, filters);
        dlg->SetTitle(L"Open Port Tool Telemetry Log");

        if (!initialDir.empty()) {
            IShellItem* initItem = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(initialDir.c_str(), nullptr, IID_PPV_ARGS(&initItem))) && initItem) {
                dlg->SetFolder(initItem);
                initItem->Release();
            }
        }
        if (SUCCEEDED(dlg->Show(owner))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    chosen = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        dlg->Release();
    }
    return chosen;
}

std::wstring FormatEpochTime(int64_t epochSec) {
    if (epochSec <= 0) return L"--:--:--";
    std::time_t tt = static_cast<std::time_t>(epochSec);
    struct tm lt{};
    localtime_s(&lt, &tt);
    wchar_t buf[32];
    swprintf_s(buf, L"%02d:%02d:%02d", lt.tm_hour, lt.tm_min, lt.tm_sec);
    return buf;
}

std::wstring FormatDurationSec(int64_t sec) {
    if (sec < 0) sec = 0;
    int64_t h = sec / 3600;
    int64_t m = (sec % 3600) / 60;
    int64_t s = sec % 60;
    wchar_t buf[48];
    if (h > 0)      swprintf_s(buf, L"%lldh %02lldm %02llds", h, m, s);
    else if (m > 0) swprintf_s(buf, L"%lldm %02llds", m, s);
    else            swprintf_s(buf, L"%llds", s);
    return buf;
}

} // namespace

AppUI::AppUI() {
    theme_            = MakeDarkTheme();
    startWithWindows_ = QueryStartWithWindows();
    minimizeToTray_   = LoadMinimizeToTrayPref();
    LoadLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
}

void AppUI::AttachRecorder(TelemetryRecorder* recorder) {
    recorder_ = recorder;
    SyncRecorderConfig();
}

void AppUI::SyncRecorderConfig() {
    if (recorder_) {
        recorder_->Configure(captureLogEnabled_, captureLogDir_, captureMaxHours_);
    }
}

void AppUI::RefreshHistoryFileList() {
    histFiles_ = TelemetryRecorder::ListLogFiles(captureLogDir_);
    if (!histLoaded_ && !histFiles_.empty()) {
        LoadHistoryFile(histFiles_[0].fullPath);
    }
}

void AppUI::LoadHistoryFile(const std::wstring& path) {
    LoadedLogSession loaded{};
    if (TelemetryRecorder::LoadLogFile(path, loaded)) {
        histSession_           = std::move(loaded);
        histLoaded_            = true;
        histSelectedEntity_    = -1;
        histSelectedMetricKey_.clear();
    }
}

AppUI::~AppUI() {
    Shutdown();
}

bool AppUI::Initialize(HWND hwnd) {
    hwnd_ = hwnd;

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_))) {
        return false;
    }
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(&dwFactory_)))) {
        return false;
    }

    auto makeFmt = [&](const wchar_t* font, float size, DWRITE_FONT_WEIGHT weight, IDWriteTextFormat** outFmt) {
        if (FAILED(dwFactory_->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                                DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", outFmt))) {
            return false;
        }
        (*outFmt)->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        (*outFmt)->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{};
        trim.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        IDWriteInlineObject* ellipsis = nullptr;
        if (SUCCEEDED(dwFactory_->CreateEllipsisTrimmingSign(*outFmt, &ellipsis)) && ellipsis) {
            (*outFmt)->SetTrimming(&trim, ellipsis);
            ellipsis->Release();
        }
        return true;
    };

    if (!makeFmt(L"Segoe UI", 18.0f, DWRITE_FONT_WEIGHT_BOLD,      &fmtTitle_))   return false;
    if (!makeFmt(L"Segoe UI", 14.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtHeading_)) return false;
    if (!makeFmt(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_NORMAL,    &fmtBody_))    return false;
    if (!makeFmt(L"Segoe UI", 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, &fmtBold_))    return false;
    if (!makeFmt(L"Segoe UI", 11.5f, DWRITE_FONT_WEIGHT_NORMAL,    &fmtSmall_))   return false;
    if (!makeFmt(L"Consolas", 12.0f, DWRITE_FONT_WEIGHT_NORMAL,    &fmtMono_))    return false;
    if (!makeFmt(L"Segoe UI", 21.0f, DWRITE_FONT_WEIGHT_BOLD,      &fmtKpi_))     return false;

    ApplyWindowTheme();
    return CreateDeviceResources();
}

void AppUI::Shutdown() {
    audioTap_.Stop();
    DiscardDeviceResources();
    SafeRelease(fmtTitle_);
    SafeRelease(fmtHeading_);
    SafeRelease(fmtBody_);
    SafeRelease(fmtBold_);
    SafeRelease(fmtSmall_);
    SafeRelease(fmtMono_);
    SafeRelease(fmtKpi_);
    SafeRelease(dwFactory_);
    SafeRelease(d2dFactory_);
}

bool AppUI::CreateDeviceResources() {
    if (rt_) return true;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U size = D2D1::SizeU(
        std::max<UINT>(1, rc.right - rc.left),
        std::max<UINT>(1, rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
    rtProps.dpiX = 0.0f;
    rtProps.dpiY = 0.0f;

    HRESULT hr = d2dFactory_->CreateHwndRenderTarget(
        rtProps,
        D2D1::HwndRenderTargetProperties(hwnd_, size),
        &rt_);
    if (FAILED(hr)) return false;

    rt_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    hr = rt_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1), &brush_);
    return SUCCEEDED(hr);
}

void AppUI::DiscardDeviceResources() {
    SafeRelease(brush_);
    SafeRelease(rt_);
}

void AppUI::ApplyWindowTheme() {
    if (!hwnd_) return;
    BOOL useDark = isDark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
}

void AppUI::SetDarkMode(bool dark) {
    isDark_ = dark;
    theme_  = isDark_ ? MakeDarkTheme() : MakeLightTheme();
    ApplyWindowTheme();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppUI::Resize(UINT width, UINT height) {
    if (rt_ && width > 0 && height > 0) {
        rt_->Resize(D2D1::SizeU(width, height));
    }
}

void AppUI::UpdateData(std::vector<PortInfo> ports, std::vector<SysCompInfo> sysComps) {
    ports_    = std::move(ports);
    sysComps_ = std::move(sysComps);
    SyncAudioWaveformTarget();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool AppUI::NeedsFastRedraw() const {
    return activeTab_ == kTabPorts && inDetailView_ && audioTap_.IsCapturing();
}

void AppUI::OnHiddenToTray() {
    audioTap_.Stop();
    menuOpen_ = false;
}

void AppUI::SyncAudioWaveformTarget() {
    if (enableAudioWave_ && activeTab_ == kTabPorts && inDetailView_) {
        const PortInfo* p = FindSelectedPort();
        if (p && p->category == PortCategory::Audio && p->active) {
            // Port ID format: "audio:<MMDeviceEndpointId>"
            if (p->id.rfind(L"audio:", 0) == 0 && p->id.size() > 6) {
                std::wstring endpointId = p->id.substr(6);
                bool isOutput = (p->name.rfind(L"Audio Out:", 0) == 0);
                audioTap_.SetTarget(endpointId, isOutput);
                return;
            }
        }
    }
    audioTap_.Stop();
}

void AppUI::OnMouseMove(float dipX, float dipY) {
    mouseX_ = dipX;
    mouseY_ = dipY;
    mouseInside_ = true;

    bool overClickable = false;
    for (const auto& btn : hitButtons_) {
        if (PtInRectF(btn.rect, dipX, dipY)) {
            overClickable = true;
            break;
        }
    }
    SetCursor(LoadCursorW(nullptr, overClickable ? IDC_HAND : IDC_ARROW));
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppUI::OnMouseLeave() {
    mouseInside_ = false;
    mouseX_ = -1.0f;
    mouseY_ = -1.0f;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void AppUI::OnLButtonDown(float dipX, float dipY) {
    for (auto it = hitButtons_.rbegin(); it != hitButtons_.rend(); ++it) {
        if (PtInRectF(it->rect, dipX, dipY)) {
            switch (it->actionId) {
                case kActToggleTheme:
                    SetDarkMode(!isDark_);
                    break;
                case kActToggleMenu:
                    menuOpen_ = !menuOpen_;
                    break;
                case kActCloseMenu:
                    menuOpen_ = false;
                    break;
                case kActSwitchTabPorts:
                    activeTab_ = kTabPorts;
                    menuOpen_  = false;
                    break;
                case kActSwitchTabSystem:
                    activeTab_ = kTabSystem;
                    menuOpen_  = false;
                    break;
                case kActSwitchTabHistory:
                    activeTab_ = kTabHistory;
                    menuOpen_  = false;
                    RefreshHistoryFileList();
                    break;
                case kActSwitchTabSettings:
                    activeTab_ = kTabSettings;
                    menuOpen_  = false;
                    break;
                case kActSetThemeDark:
                    SetDarkMode(true);
                    break;
                case kActSetThemeLight:
                    SetDarkMode(false);
                    break;
                case kActSetRate500:
                    sampleIntervalMs_ = 500;
                    break;
                case kActSetRate1000:
                    sampleIntervalMs_ = 1000;
                    break;
                case kActSetRate2000:
                    sampleIntervalMs_ = 2000;
                    break;
                case kActSetTempC:
                    useFahrenheit_ = false;
                    break;
                case kActSetTempF:
                    useFahrenheit_ = true;
                    break;
                case kActSetDataBytes:
                    useBitsPerSec_ = false;
                    break;
                case kActSetDataBits:
                    useBitsPerSec_ = true;
                    break;
                case kActToggleShowUnused:
                    showUnusedPorts_ = !showUnusedPorts_;
                    scrollY_ = 0.0f;
                    break;
                case kActToggleAudioWave:
                    enableAudioWave_ = !enableAudioWave_;
                    break;
                case kActToggleStartWithWin:
                    if (SetStartWithWindows(!startWithWindows_)) {
                        startWithWindows_ = !startWithWindows_;
                    }
                    break;
                case kActToggleMinimizeToTray:
                    minimizeToTray_ = !minimizeToTray_;
                    SaveMinimizeToTrayPref(minimizeToTray_);
                    break;
                case kActToggleCaptureLog:
                    captureLogEnabled_ = !captureLogEnabled_;
                    SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                    SyncRecorderConfig();
                    break;
                case kActSetLogHrs1:
                    captureMaxHours_ = 1;
                    SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                    SyncRecorderConfig();
                    break;
                case kActSetLogHrs6:
                    captureMaxHours_ = 6;
                    SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                    SyncRecorderConfig();
                    break;
                case kActSetLogHrs12:
                    captureMaxHours_ = 12;
                    SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                    SyncRecorderConfig();
                    break;
                case kActSetLogHrs24:
                    captureMaxHours_ = 24;
                    SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                    SyncRecorderConfig();
                    break;
                case kActChooseLogFolder: {
                    std::wstring picked = PickFolderDialog(hwnd_, captureLogDir_);
                    if (!picked.empty()) {
                        captureLogDir_ = picked;
                        SaveLoggingPrefs(captureLogEnabled_, captureMaxHours_, captureLogDir_);
                        SyncRecorderConfig();
                    }
                    break;
                }
                case kActHistRefresh:
                    RefreshHistoryFileList();
                    if (histLoaded_ && !histSession_.filePath.empty()) {
                        LoadHistoryFile(histSession_.filePath);
                    }
                    break;
                case kActHistBrowseFile: {
                    std::wstring picked = PickLogFileDialog(hwnd_, captureLogDir_);
                    if (!picked.empty()) {
                        LoadHistoryFile(picked);
                    }
                    break;
                }
                case kActHistLoadFile:
                    LoadHistoryFile(it->payload);
                    break;
                case kActHistSelectEntity:
                    histSelectedEntity_ = std::stoi(it->payload);
                    histSelectedMetricKey_.clear();
                    break;
                case kActHistSelectMetric:
                    if (histSelectedMetricKey_ == it->payload) histSelectedMetricKey_.clear();
                    else                                       histSelectedMetricKey_ = it->payload;
                    break;
                case kActFilterAll:
                    categoryFilter_ = -1;
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterUSB:
                    categoryFilter_ = static_cast<int>(PortCategory::USB);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterNet:
                    categoryFilter_ = static_cast<int>(PortCategory::Network);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterPower:
                    categoryFilter_ = static_cast<int>(PortCategory::Power);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterDisplay:
                    categoryFilter_ = static_cast<int>(PortCategory::Display);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterAudio:
                    categoryFilter_ = static_cast<int>(PortCategory::Audio);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActFilterSerial:
                    categoryFilter_ = static_cast<int>(PortCategory::Serial);
                    scrollY_ = 0.0f;
                    inDetailView_ = false;
                    break;
                case kActBackToMain:
                    inDetailView_ = false;
                    selectedPortId_.clear();
                    activeStatGraphKey_.clear();
                    detailScrollY_ = 0.0f;
                    break;
                case kActOpenPort:
                    selectedPortId_ = it->payload;
                    inDetailView_ = true;
                    activeStatGraphKey_.clear();
                    detailScrollY_ = 0.0f;
                    break;
                case kActBackToSysMain:
                    inSysDetailView_ = false;
                    selectedSysId_.clear();
                    activeStatGraphKey_.clear();
                    detailScrollY_ = 0.0f;
                    break;
                case kActOpenSysComp:
                    selectedSysId_ = it->payload;
                    inSysDetailView_ = true;
                    activeStatGraphKey_.clear();
                    detailScrollY_ = 0.0f;
                    break;
                case kActToggleStatGraph:
                    if (activeStatGraphKey_ == it->payload) activeStatGraphKey_.clear();
                    else                                    activeStatGraphKey_ = it->payload;
                    break;
                case kActCloseStatGraph:
                    activeStatGraphKey_.clear();
                    break;
                default:
                    break;
            }
            SyncAudioWaveformTarget();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }
    }
}

void AppUI::OnMouseWheel(int delta) {
    if (menuOpen_) return;
    if (activeTab_ == kTabPorts && !inDetailView_) {
        scrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        scrollY_ = std::clamp(scrollY_, 0.0f, maxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (activeTab_ == kTabPorts && inDetailView_) {
        detailScrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        detailScrollY_ = std::clamp(detailScrollY_, 0.0f, detailMaxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (activeTab_ == kTabSystem && !inSysDetailView_) {
        sysScrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        sysScrollY_ = std::clamp(sysScrollY_, 0.0f, sysMaxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (activeTab_ == kTabSystem && inSysDetailView_) {
        detailScrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        detailScrollY_ = std::clamp(detailScrollY_, 0.0f, detailMaxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (activeTab_ == kTabHistory) {
        histFileScrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        histFileScrollY_ = std::clamp(histFileScrollY_, 0.0f, histFileMaxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (activeTab_ == kTabSettings) {
        settingsScrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        settingsScrollY_ = std::clamp(settingsScrollY_, 0.0f, settingsMaxScrollY_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void AppUI::OnKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE && menuOpen_) {
        menuOpen_ = false;
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    if (vk == VK_ESCAPE || vk == VK_BACK) {
        if (activeTab_ == kTabPorts && inDetailView_) {
            inDetailView_ = false;
            selectedPortId_.clear();
            SyncAudioWaveformTarget();
            InvalidateRect(hwnd_, nullptr, FALSE);
        } else if (activeTab_ == kTabSystem && inSysDetailView_) {
            inSysDetailView_ = false;
            selectedSysId_.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

std::vector<const PortInfo*> AppUI::GetFilteredPorts() const {
    std::vector<const PortInfo*> list;
    list.reserve(ports_.size());
    for (const auto& p : ports_) {
        if (!showUnusedPorts_ && !p.active) continue;
        if (categoryFilter_ >= 0 && static_cast<int>(p.category) != categoryFilter_) continue;
        list.push_back(&p);
    }
    return list;
}

const PortInfo* AppUI::FindSelectedPort() const {
    for (const auto& p : ports_) {
        if (p.id == selectedPortId_) return &p;
    }
    return nullptr;
}

const SysCompInfo* AppUI::FindSelectedSysComp() const {
    for (const auto& c : sysComps_) {
        if (c.id == selectedSysId_) return &c;
    }
    return nullptr;
}

void AppUI::DrawRoundedRect(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& fill,
                            const D2D1_COLOR_F& stroke, float strokeWidth) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, radius, radius);
    if (fill.a > 0.0f) {
        brush_->SetColor(fill);
        rt_->FillRoundedRectangle(rr, brush_);
    }
    if (stroke.a > 0.0f && strokeWidth > 0.0f) {
        brush_->SetColor(stroke);
        rt_->DrawRoundedRectangle(rr, brush_, strokeWidth);
    }
}

void AppUI::DrawTextLine(const std::wstring& text, const D2D1_RECT_F& r, IDWriteTextFormat* fmt,
                         const D2D1_COLOR_F& color, DWRITE_TEXT_ALIGNMENT align) {
    fmt->SetTextAlignment(align);
    brush_->SetColor(color);
    rt_->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()), fmt, r, brush_, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void AppUI::Render() {
    if (!CreateDeviceResources()) return;

    hitButtons_.clear();

    rt_->BeginDraw();
    rt_->Clear(theme_.bgWindow);

    D2D1_SIZE_F sz = rt_->GetSize();
    float w = sz.width;
    float h = sz.height;

    DrawTopBar(w);

    if (activeTab_ == kTabPorts) {
        if (inDetailView_) DrawDetailPage(w, h);
        else               DrawMainPage(w, h);
    } else if (activeTab_ == kTabSystem) {
        if (inSysDetailView_) DrawSystemDetailPage(w, h);
        else                  DrawSystemMainPage(w, h);
    } else if (activeTab_ == kTabHistory) {
        DrawHistoryPage(w, h);
    } else {
        DrawSettingsPage(w, h);
    }

    if (menuOpen_) {
        DrawBurgerMenuOverlay(w, h);
    }

    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        DiscardDeviceResources();
    }
}

void AppUI::DrawTopBar(float width) {
    constexpr float kTopH = 56.0f;
    D2D1_RECT_F bar = D2D1::RectF(0, 0, width, kTopH);
    brush_->SetColor(theme_.bgHeader);
    rt_->FillRectangle(bar, brush_);

    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(0, kTopH), D2D1::Point2F(width, kTopH), brush_, 1.0f);

    // Burger Menu Button (leftmost)
    D2D1_RECT_F burgerBtn = D2D1::RectF(14.0f, 11.0f, 50.0f, 45.0f);
    bool hoverBurger = !menuOpen_ && mouseInside_ && PtInRectF(burgerBtn, mouseX_, mouseY_);
    DrawRoundedRect(burgerBtn, 8.0f,
                    (menuOpen_ || hoverBurger) ? theme_.bgSurfaceHover : theme_.bgPillIdle,
                    theme_.border, 1.0f);
    brush_->SetColor(theme_.textPrimary);
    rt_->DrawLine(D2D1::Point2F(23.0f, 21.0f), D2D1::Point2F(41.0f, 21.0f), brush_, 2.0f);
    rt_->DrawLine(D2D1::Point2F(23.0f, 28.0f), D2D1::Point2F(41.0f, 28.0f), brush_, 2.0f);
    rt_->DrawLine(D2D1::Point2F(23.0f, 35.0f), D2D1::Point2F(41.0f, 35.0f), brush_, 2.0f);
    hitButtons_.push_back({burgerBtn, kActToggleMenu, L""});

    // App Title
    DrawTextLine(L"Port Tool", D2D1::RectF(62, 8, 175, 34), fmtTitle_, theme_.textPrimary);
    wchar_t rateBuf[48];
    swprintf_s(rateBuf, L"%.1fs Live Read-Only", static_cast<double>(sampleIntervalMs_) / 1000.0);
    DrawTextLine(rateBuf, D2D1::RectF(62, 32, 225, 50), fmtSmall_, theme_.textSecondary);

    // Primary Tab Switcher: [ Ports ]  [ System Hardware ]
    D2D1_RECT_F tabPorts = D2D1::RectF(232, 11, 326, 45);
    D2D1_RECT_F tabSys   = D2D1::RectF(334, 11, 480, 45);

    bool hoverPorts = !menuOpen_ && mouseInside_ && PtInRectF(tabPorts, mouseX_, mouseY_);
    bool hoverSys   = !menuOpen_ && mouseInside_ && PtInRectF(tabSys,   mouseX_, mouseY_);

    DrawRoundedRect(tabPorts, 8.0f,
                    activeTab_ == kTabPorts ? theme_.bgPillActive : (hoverPorts ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                    activeTab_ == kTabPorts ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
    DrawTextLine(L"Ports", tabPorts, fmtBold_,
                 activeTab_ == kTabPorts ? theme_.textOnAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({tabPorts, kActSwitchTabPorts, L""});

    DrawRoundedRect(tabSys, 8.0f,
                    activeTab_ == kTabSystem ? theme_.bgPillActive : (hoverSys ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                    activeTab_ == kTabSystem ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
    DrawTextLine(L"System Hardware", tabSys, fmtBold_,
                 activeTab_ == kTabSystem ? theme_.textOnAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({tabSys, kActSwitchTabSystem, L""});

    // Live Recording Indicator + Read-Only Badge
    if (width > 820.0f) {
        bool recLive = (recorder_ && recorder_->IsActivelyWriting());
        D2D1_RECT_F roRect = D2D1::RectF(width - 284.0f, 16.0f, width - 160.0f, 40.0f);
        DrawRoundedRect(roRect, 12.0f, theme_.bgBadgeActive, D2D1::ColorF(0, 0, 0, 0), 0.0f);
        DrawTextLine(recLive ? L"Rec Live | RO" : L"Read-Only Mode", roRect, fmtSmall_,
                     theme_.statusActive, DWRITE_TEXT_ALIGNMENT_CENTER);
    }

    // Theme Toggle Button (Right aligned)
    D2D1_RECT_F themeBtn = D2D1::RectF(width - 148.0f, 12.0f, width - 20.0f, 44.0f);
    bool hoverTheme = !menuOpen_ && mouseInside_ && PtInRectF(themeBtn, mouseX_, mouseY_);
    DrawRoundedRect(themeBtn, 8.0f, hoverTheme ? theme_.bgSurfaceHover : theme_.bgPillIdle, theme_.borderStrong, 1.0f);
    DrawTextLine(isDark_ ? L"Light Mode" : L"Dark Mode", themeBtn, fmtBold_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({themeBtn, kActToggleTheme, L""});
}

void AppUI::DrawBurgerMenuOverlay(float width, float height) {
    constexpr float kDrawerW = 256.0f;

    // Dimmed backdrop covering entire window (click anywhere outside drawer to close)
    D2D1_RECT_F backdrop = D2D1::RectF(0, 0, width, height);
    brush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, isDark_ ? 0.55f : 0.35f));
    rt_->FillRectangle(backdrop, brush_);
    hitButtons_.push_back({backdrop, kActCloseMenu, L""});

    // Slide-out drawer panel
    D2D1_RECT_F drawer = D2D1::RectF(0, 0, kDrawerW, height);
    brush_->SetColor(theme_.bgHeader);
    rt_->FillRectangle(drawer, brush_);
    brush_->SetColor(theme_.borderStrong);
    rt_->DrawLine(D2D1::Point2F(kDrawerW, 0), D2D1::Point2F(kDrawerW, height), brush_, 1.0f);

    // Swallow clicks inside the drawer panel itself
    hitButtons_.push_back({drawer, kActNone, L""});

    // Drawer Header
    DrawTextLine(L"Menu", D2D1::RectF(20, 12, 160, 44), fmtTitle_, theme_.textPrimary);

    D2D1_RECT_F closeBtn = D2D1::RectF(kDrawerW - 46.0f, 12.0f, kDrawerW - 14.0f, 44.0f);
    bool hoverClose = mouseInside_ && PtInRectF(closeBtn, mouseX_, mouseY_);
    DrawRoundedRect(closeBtn, 8.0f, hoverClose ? theme_.bgSurfaceHover : theme_.bgPillIdle, theme_.border, 1.0f);
    DrawTextLine(L"X", closeBtn, fmtBold_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({closeBtn, kActCloseMenu, L""});

    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(0, 56.0f), D2D1::Point2F(kDrawerW, 56.0f), brush_, 1.0f);

    // Navigation Items
    struct NavItem { const wchar_t* title; const wchar_t* sub; MainTab tab; int actId; };
    const NavItem items[] = {
        { L"Ports",           L"USB, Network, Power, Display, Audio", kTabPorts,    kActSwitchTabPorts },
        { L"System Hardware", L"CPU, GPU(s), Disk(s), Memory, Temps", kTabSystem,   kActSwitchTabSystem },
        { L"History & Logs",  L"View saved 1-24h charts & data flows",kTabHistory,  kActSwitchTabHistory },
        { L"Settings",        L"Capture, Folder, Startup, Theme",     kTabSettings, kActSwitchTabSettings }
    };

    float iy = 72.0f;
    for (const auto& item : items) {
        D2D1_RECT_F r = D2D1::RectF(14.0f, iy, kDrawerW - 14.0f, iy + 58.0f);
        bool selected = (activeTab_ == item.tab);
        bool hover    = mouseInside_ && PtInRectF(r, mouseX_, mouseY_);
        D2D1_COLOR_F bg = selected ? theme_.bgPillActive : (hover ? theme_.bgSurfaceHover : theme_.bgSurface);
        DrawRoundedRect(r, 10.0f, bg, selected ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
        DrawTextLine(item.title, D2D1::RectF(r.left + 14, r.top + 8,  r.right - 12, r.top + 30),
                     fmtBold_, selected ? theme_.textOnAccent : theme_.textPrimary);
        DrawTextLine(item.sub,   D2D1::RectF(r.left + 14, r.top + 30, r.right - 12, r.top + 50),
                     fmtSmall_, selected ? D2D1::ColorF(1, 1, 1, 0.82f) : theme_.textSecondary);
        hitButtons_.push_back({r, item.actId, L""});
        iy += 68.0f;
    }

    // Drawer Footer
    D2D1_RECT_F footBox = D2D1::RectF(14.0f, height - 74.0f, kDrawerW - 14.0f, height - 16.0f);
    DrawRoundedRect(footBox, 8.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(L"Read-Only Mode Active", D2D1::RectF(footBox.left + 12, footBox.top + 8, footBox.right - 12, footBox.top + 28),
                 fmtSmall_, theme_.statusActive);
    DrawTextLine(L"Zero hardware writes or installs", D2D1::RectF(footBox.left + 12, footBox.top + 28, footBox.right - 12, footBox.top + 48),
                 fmtSmall_, theme_.textMuted);
}

void AppUI::DrawHistoryPage(float width, float height) {
    constexpr float kPad     = 18.0f;
    constexpr float kSideW   = 244.0f;
    float topY = 70.0f;

    // Left Sidebar: Saved .ptlog Files + Refresh + Open File...
    D2D1_RECT_F sideBox = D2D1::RectF(kPad, topY, kPad + kSideW, height - 16.0f);
    DrawRoundedRect(sideBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(L"Saved Logs", D2D1::RectF(sideBox.left + 12, sideBox.top + 8, sideBox.right - 12, sideBox.top + 30),
                 fmtHeading_, theme_.textPrimary);

    // Live background capture status pill
    bool recLive = (recorder_ && recorder_->IsActivelyWriting());
    D2D1_RECT_F recPill = D2D1::RectF(sideBox.left + 12, sideBox.top + 32, sideBox.right - 12, sideBox.top + 52);
    DrawRoundedRect(recPill, 8.0f, recLive ? theme_.bgBadgeActive : theme_.bgBadgeUnused, D2D1::ColorF(0, 0, 0, 0), 0.0f);
    DrawTextLine(recLive ? L"Live capture active in background" : L"Live capture paused (Settings)",
                 recPill, fmtSmall_, recLive ? theme_.statusActive : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);

    // Action buttons: Refresh | Open File...
    float btnY = sideBox.top + 60.0f;
    D2D1_RECT_F refBtn  = D2D1::RectF(sideBox.left + 12, btnY, sideBox.left + 114, btnY + 28.0f);
    D2D1_RECT_F openBtn = D2D1::RectF(sideBox.left + 122, btnY, sideBox.right - 12, btnY + 28.0f);
    bool hovRef  = !menuOpen_ && mouseInside_ && PtInRectF(refBtn,  mouseX_, mouseY_);
    bool hovOpen = !menuOpen_ && mouseInside_ && PtInRectF(openBtn, mouseX_, mouseY_);
    DrawRoundedRect(refBtn,  7.0f, hovRef  ? theme_.bgSurfaceHover : theme_.bgPillIdle, theme_.border, 1.0f);
    DrawRoundedRect(openBtn, 7.0f, hovOpen ? theme_.bgSurfaceHover : theme_.bgPillIdle, theme_.border, 1.0f);
    DrawTextLine(L"Refresh",      refBtn,  fmtSmall_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(L"Open File...", openBtn, fmtSmall_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({refBtn,  kActHistRefresh,    L""});
    hitButtons_.push_back({openBtn, kActHistBrowseFile, L""});

    float listTop = btnY + 38.0f;
    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(sideBox.left, listTop - 4.0f), D2D1::Point2F(sideBox.right, listTop - 4.0f), brush_, 1.0f);

    float listH = std::max(40.0f, sideBox.bottom - listTop - 8.0f);
    constexpr float kItemH = 48.0f;
    histFileMaxScrollY_ = std::max(0.0f, static_cast<float>(histFiles_.size()) * kItemH - listH);
    histFileScrollY_    = std::clamp(histFileScrollY_, 0.0f, histFileMaxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(sideBox.left + 2, listTop, sideBox.right - 2, sideBox.bottom - 4),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (histFiles_.empty()) {
        DrawTextLine(L"No .ptlog files yet.",
                     D2D1::RectF(sideBox.left + 12, listTop + 16, sideBox.right - 12, listTop + 44),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        for (size_t i = 0; i < histFiles_.size(); ++i) {
            const auto& f = histFiles_[i];
            float iy = listTop + static_cast<float>(i) * kItemH - histFileScrollY_;
            if (iy + kItemH < listTop || iy > sideBox.bottom) continue;

            D2D1_RECT_F r = D2D1::RectF(sideBox.left + 8, iy + 2, sideBox.right - 8, iy + kItemH - 2);
            bool selected = (histLoaded_ && histSession_.filePath == f.fullPath);
            bool hover    = !menuOpen_ && mouseInside_ && PtInRectF(r, mouseX_, mouseY_) && mouseY_ >= listTop;
            D2D1_COLOR_F bg = selected ? theme_.bgPillActive : (hover ? theme_.bgSurfaceHover : theme_.bgWindow);
            DrawRoundedRect(r, 7.0f, bg, selected ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);

            // Short label without "PortTool_" prefix & ".ptlog" suffix
            std::wstring label = f.fileName;
            if (label.rfind(L"PortTool_", 0) == 0) label = label.substr(9);
            if (label.size() > 6 && label.substr(label.size() - 6) == L".ptlog") label.resize(label.size() - 6);

            DrawTextLine(label, D2D1::RectF(r.left + 8, r.top + 4, r.right - 8, r.top + 22),
                         fmtSmall_, selected ? theme_.textOnAccent : theme_.textPrimary);
            DrawTextLine(FormatBytesSize(static_cast<double>(f.sizeBytes)),
                         D2D1::RectF(r.left + 8, r.top + 22, r.right - 8, r.bottom - 4),
                         fmtSmall_, selected ? D2D1::ColorF(1, 1, 1, 0.80f) : theme_.textMuted);

            D2D1_RECT_F hitR = D2D1::RectF(r.left, std::max(r.top, listTop), r.right, std::min(r.bottom, sideBox.bottom));
            if (hitR.bottom > hitR.top) {
                hitButtons_.push_back({hitR, kActHistLoadFile, f.fullPath});
            }
        }
    }
    rt_->PopAxisAlignedClip();

    // Right Main Panel: Full-Period Graphs, KPIs & Data/Power Flow Breakdown
    float mainL = sideBox.right + 14.0f;
    float mainR = width - kPad;
    float mainW = std::max(300.0f, mainR - mainL);

    if (!histLoaded_) {
        D2D1_RECT_F emptyBox = D2D1::RectF(mainL, topY, mainR, height - 16.0f);
        DrawRoundedRect(emptyBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(L"Select a saved .ptlog file on the left (or click Open File...) to inspect full-period charts & flows",
                     emptyBox, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    float y = topY;

    // 1. Session Summary KPI Strip
    float kpiGap = 10.0f;
    float kpiW   = (mainW - kpiGap * 3.0f) / 4.0f;
    float kpiH   = 60.0f;

    int64_t durSec = std::max<int64_t>(0, histSession_.endEpochSec - histSession_.startEpochSec);
    struct KpiItem { std::wstring label; std::wstring value; D2D1_COLOR_F col; };
    std::vector<KpiItem> kpis = {
        { L"Recorded Period (" + FormatEpochTime(histSession_.startEpochSec) + L" - " + FormatEpochTime(histSession_.endEpochSec) + L")",
          FormatDurationSec(durSec), theme_.textPrimary },
        { L"Peak CPU / Peak Temp",
          FormatPercent(histSession_.peakCpuPct, true) + L"  |  " + FormatTempC(histSession_.peakTempC, histSession_.hasPeakTemp, useFahrenheit_),
          theme_.seriesTemp },
        { L"Peak Power",
          FormatPowerPlain(histSession_.peakPowerW, histSession_.hasPeakPower),
          theme_.seriesPowerDel },
        { L"Total Port Data (To + Fro)",
          FormatBytesSize(histSession_.totalPortToB + histSession_.totalPortFroB),
          theme_.seriesTo }
    };

    for (size_t i = 0; i < kpis.size(); ++i) {
        float x = mainL + static_cast<float>(i) * (kpiW + kpiGap);
        D2D1_RECT_F c = D2D1::RectF(x, y, x + kpiW, y + kpiH);
        DrawRoundedRect(c, 9.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(kpis[i].label, D2D1::RectF(x + 10, y + 6,  x + kpiW - 10, y + 24), fmtSmall_, theme_.textSecondary);
        DrawTextLine(kpis[i].value, D2D1::RectF(x + 10, y + 26, x + kpiW - 10, y + 54), fmtHeading_, kpis[i].col);
    }

    y += kpiH + 10.0f;

    // 2. Scope Selector Pills (Overview + top recorded entities)
    float px = mainL;
    auto drawScopePill = [&](const std::wstring& label, int entIdx) {
        float pw = std::clamp(static_cast<float>(label.size()) * 7.2f + 22.0f, 74.0f, 156.0f);
        if (px + pw > mainR) return;
        D2D1_RECT_F r = D2D1::RectF(px, y, px + pw, y + 26.0f);
        bool sel = (histSelectedEntity_ == entIdx);
        bool hov = !menuOpen_ && mouseInside_ && PtInRectF(r, mouseX_, mouseY_);
        DrawRoundedRect(r, 13.0f, sel ? theme_.bgPillActive : (hov ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                        sel ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
        DrawTextLine(label, r, fmtSmall_, sel ? theme_.textOnAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
        hitButtons_.push_back({r, kActHistSelectEntity, std::to_wstring(entIdx)});
        px += pw + 6.0f;
    };

    drawScopePill(L"Overview (All)", -1);
    for (size_t i = 0; i < histSession_.entities.size() && i < 8; ++i) {
        drawScopePill(histSession_.entities[i].name, static_cast<int>(i));
    }

    y += 32.0f;

    // 2b. Recorded OS / BIOS / Hardware & Driver Metadata Bar + Clickable Extra Metric Pills
    const LogEntitySeries* selEnt =
        (histSelectedEntity_ >= 0 && histSelectedEntity_ < static_cast<int>(histSession_.entities.size()))
            ? &histSession_.entities[static_cast<size_t>(histSelectedEntity_)]
            : nullptr;

    if (!selEnt && !histSession_.systemInfo.empty()) {
        std::wstring sysLine;
        for (const auto& kv : histSession_.systemInfo) {
            if (!sysLine.empty()) sysLine += L"   |   ";
            sysLine += kv.label + L": " + kv.value;
        }
        D2D1_RECT_F sysBar = D2D1::RectF(mainL, y, mainR, y + 26.0f);
        DrawRoundedRect(sysBar, 7.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(sysLine, D2D1::RectF(sysBar.left + 10, sysBar.top, sysBar.right - 10, sysBar.bottom),
                     fmtSmall_, theme_.textSecondary);
        y += 32.0f;
    } else if (selEnt) {
        if (!selEnt->metadata.empty()) {
            std::wstring metaLine;
            for (const auto& kv : selEnt->metadata) {
                if (!metaLine.empty()) metaLine += L"   |   ";
                metaLine += kv.label + L": " + kv.value;
            }
            D2D1_RECT_F metaBar = D2D1::RectF(mainL, y, mainR, y + 26.0f);
            DrawRoundedRect(metaBar, 7.0f, theme_.bgSurface, theme_.border, 1.0f);
            DrawTextLine(metaLine, D2D1::RectF(metaBar.left + 10, metaBar.top, metaBar.right - 10, metaBar.bottom),
                         fmtSmall_, theme_.textSecondary);
            y += 30.0f;
        }
        if (!selEnt->extraMetrics.empty()) {
            float mx = mainL;
            DrawTextLine(L"Metrics:", D2D1::RectF(mx, y, mx + 52, y + 24), fmtSmall_, theme_.textMuted);
            mx += 54.0f;
            for (const auto& em : selEnt->extraMetrics) {
                float pw = std::clamp(static_cast<float>(em.label.size()) * 6.8f + 18.0f, 64.0f, 146.0f);
                if (mx + pw > mainR) break;
                D2D1_RECT_F mr = D2D1::RectF(mx, y, mx + pw, y + 24.0f);
                bool sel = (histSelectedMetricKey_ == em.key);
                bool hov = !menuOpen_ && mouseInside_ && PtInRectF(mr, mouseX_, mouseY_);
                DrawRoundedRect(mr, 12.0f, sel ? theme_.bgPillActive : (hov ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                                sel ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
                DrawTextLine(em.label, mr, fmtSmall_, sel ? theme_.textOnAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
                hitButtons_.push_back({mr, kActHistSelectMetric, em.key});
                mx += pw + 5.0f;
            }
            y += 30.0f;
        }
    }

    // 3. Charts & Visual Flows Grid
    const std::vector<LogSeriesPoint>& activePts = selEnt ? selEnt->points : histSession_.overviewPoints;

    const LogEntitySeries::LogMetricSeries* activeExtra = nullptr;
    if (selEnt && !histSelectedMetricKey_.empty()) {
        for (const auto& em : selEnt->extraMetrics) {
            if (em.key == histSelectedMetricKey_) { activeExtra = &em; break; }
        }
    }

    float availH = std::max(240.0f, height - y - 16.0f);
    float gap    = 12.0f;
    float topH   = (availH - gap) * 0.54f;
    float botH   = availH - gap - topH;
    float halfW  = (mainW - gap) * 0.5f;

    // Top-Left: Full-Period Data Flow Timeline (To & Fro)
    DrawHistoryTimelineChart(D2D1::RectF(mainL, y, mainL + halfW, y + topH), activePts, true);
    // Top-Right: Selected Recorded Developer Metric (if clicked) OR Util/Power/Temp Timeline
    if (activeExtra) {
        DrawHistoryMetricChart(D2D1::RectF(mainL + halfW + gap, y, mainR, y + topH), *activeExtra);
    } else {
        DrawHistoryTimelineChart(D2D1::RectF(mainL + halfW + gap, y, mainR, y + topH), activePts, false);
    }
    // Bottom Full: Visual Data & Power Flow Breakdown Bars
    DrawHistoryFlowBars(D2D1::RectF(mainL, y + topH + gap, mainR, y + topH + gap + botH));
}

void AppUI::DrawHistoryMetricChart(const D2D1_RECT_F& card, const LogEntitySeries::LogMetricSeries& ms) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.bgPillActive, 1.5f);

    std::wstring hdr = ms.label + L"  (Peak: " + FormatMetricValue(ms.peakVal, ms.unit, true, useBitsPerSec_, useFahrenheit_) +
                       L" | Avg: " + FormatMetricValue(ms.avgVal, ms.unit, true, useBitsPerSec_, useFahrenheit_) + L")";
    DrawTextLine(hdr, D2D1::RectF(card.left + 14, card.top + 8, card.right - 14, card.top + 30),
                 fmtHeading_, theme_.textAccent);

    D2D1_RECT_F plot = D2D1::RectF(card.left + 72.0f, card.top + 36.0f, card.right - 14.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    if (ms.values.size() < 2) {
        DrawTextLine(L"Waiting for more recorded samples...", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = (ms.unit == MetricUnit::Percent) ? 100.0 : NiceUpperBound(ms.peakVal * 1.2, 1.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(FormatMetricValue(yMax * frac, ms.unit, true, useBitsPerSec_, useFahrenheit_),
                     D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    size_t n = ms.values.size();
    DrawTextLine(FormatEpochTime(ms.epochs.front()), D2D1::RectF(plot.left, plot.bottom + 2, plot.left + 70, card.bottom - 2), fmtSmall_, theme_.textMuted);
    DrawTextLine(FormatEpochTime(ms.epochs[n / 2]),  D2D1::RectF(plot.left + plotW * 0.5f - 35, plot.bottom + 2, plot.left + plotW * 0.5f + 35, card.bottom - 2), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(FormatEpochTime(ms.epochs.back()),  D2D1::RectF(plot.right - 70, plot.bottom + 2, plot.right, card.bottom - 2), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    size_t step = std::max<size_t>(1, n / 360);
    ID2D1PathGeometry* areaGeo = nullptr;
    ID2D1PathGeometry* lineGeo = nullptr;
    if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&areaGeo)) && SUCCEEDED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
        ID2D1GeometrySink* areaSink = nullptr;
        ID2D1GeometrySink* lineSink = nullptr;
        areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);
        float lastX = plot.left;
        for (size_t i = 0; i < n; i += step) {
            float px = plot.left + (static_cast<float>(i) / static_cast<float>(n - 1)) * plotW;
            float py = plot.bottom - static_cast<float>(std::clamp(ms.values[i] / yMax, 0.0, 1.0)) * plotH;
            if (i == 0) {
                areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                areaSink->AddLine(D2D1::Point2F(px, py));
                lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
            } else {
                areaSink->AddLine(D2D1::Point2F(px, py));
                lineSink->AddLine(D2D1::Point2F(px, py));
            }
            lastX = px;
        }
        areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
        areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
        lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        areaSink->Close(); lineSink->Close();
        SafeRelease(areaSink); SafeRelease(lineSink);
        brush_->SetColor(theme_.seriesToFill); rt_->FillGeometry(areaGeo, brush_);
        brush_->SetColor(theme_.seriesTo);     rt_->DrawGeometry(lineGeo, brush_, 2.0f);
    }
    SafeRelease(areaGeo); SafeRelease(lineGeo);

    if (!menuOpen_ && mouseInside_ && PtInRectF(plot, mouseX_, mouseY_)) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        size_t idx = std::min(n - 1, static_cast<size_t>(std::round(rel * static_cast<float>(n - 1))));
        float cx = plot.left + rel * plotW;
        brush_->SetColor(theme_.borderStrong);
        rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);

        float tw = 160.0f, th = 42.0f;
        float tx = (cx + tw + 10.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
        float ty = plot.top + 6.0f;
        DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
        DrawTextLine(FormatEpochTime(ms.epochs[idx]), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
        DrawTextLine(FormatMetricValue(ms.values[idx], ms.unit, true, useBitsPerSec_, useFahrenheit_),
                     D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTo);
    }
}

void AppUI::DrawHistoryTimelineChart(const D2D1_RECT_F& card, const std::vector<LogSeriesPoint>& pts, bool isDataMode) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(isDataMode ? L"Full-Period Data Flow (To & Fro)" : L"Full-Period Util / Power / Temp",
                 D2D1::RectF(card.left + 14, card.top + 8, card.right - 165, card.top + 30),
                 fmtHeading_, theme_.textPrimary);

    // Legend
    float lx = card.right - 162.0f;
    if (isDataMode) {
        brush_->SetColor(theme_.seriesTo);  rt_->FillRectangle(D2D1::RectF(lx, card.top + 15, lx + 10, card.top + 23), brush_);
        DrawTextLine(L"To",  D2D1::RectF(lx + 14, card.top + 8, lx + 60, card.top + 30), fmtSmall_, theme_.textSecondary);
        brush_->SetColor(theme_.seriesFro); rt_->FillRectangle(D2D1::RectF(lx + 68, card.top + 15, lx + 78, card.top + 23), brush_);
        DrawTextLine(L"Fro", D2D1::RectF(lx + 82, card.top + 8, lx + 152, card.top + 30), fmtSmall_, theme_.textSecondary);
    } else {
        brush_->SetColor(theme_.seriesTo);       rt_->FillRectangle(D2D1::RectF(lx, card.top + 15, lx + 8, card.top + 23), brush_);
        DrawTextLine(L"Util", D2D1::RectF(lx + 11, card.top + 8, lx + 48, card.top + 30), fmtSmall_, theme_.textSecondary);
        brush_->SetColor(theme_.seriesPowerDel); rt_->FillRectangle(D2D1::RectF(lx + 50, card.top + 15, lx + 58, card.top + 23), brush_);
        DrawTextLine(L"Pwr",  D2D1::RectF(lx + 61, card.top + 8, lx + 98, card.top + 30), fmtSmall_, theme_.textSecondary);
        brush_->SetColor(theme_.seriesTemp);     rt_->FillRectangle(D2D1::RectF(lx + 100, card.top + 15, lx + 108, card.top + 23), brush_);
        DrawTextLine(L"Temp", D2D1::RectF(lx + 111, card.top + 8, card.right - 6, card.top + 30), fmtSmall_, theme_.textSecondary);
    }

    D2D1_RECT_F plot = D2D1::RectF(card.left + 68.0f, card.top + 36.0f, card.right - 14.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    if (pts.size() < 2) {
        DrawTextLine(L"Waiting for more recorded samples...", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    // Determine Y-axis scaling
    double yMax = 100.0;
    bool hasAny = false;
    if (isDataMode) {
        double maxV = 0.0;
        for (const auto& p : pts) {
            if (p.hasDataTo)  { hasAny = true; maxV = std::max(maxV, p.dataToBps); }
            if (p.hasDataFro) { hasAny = true; maxV = std::max(maxV, p.dataFroBps); }
        }
        yMax = NiceUpperBound(maxV * 1.15, 1024.0);
    } else {
        double maxV = 0.0;
        for (const auto& p : pts) {
            if (p.hasUtil)  { hasAny = true; maxV = std::max(maxV, p.utilPct); }
            if (p.hasPower) { hasAny = true; maxV = std::max(maxV, p.powerW); }
            if (p.hasTemp)  { hasAny = true; maxV = std::max(maxV, p.tempC); }
        }
        yMax = NiceUpperBound(std::max(maxV * 1.15, 100.0), 100.0);
    }

    if (!hasAny) {
        DrawTextLine(L"N/A — No metrics recorded in this category", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        std::wstring lbl;
        if (isDataMode) {
            lbl = FormatBytesPerSec(yMax * frac, true, useBitsPerSec_);
        } else {
            wchar_t b[24];
            swprintf_s(b, L"%.0f", yMax * frac);
            lbl = b;
        }
        DrawTextLine(lbl, D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    // Wall-clock X-axis labels (Start, Mid, End)
    DrawTextLine(FormatEpochTime(pts.front().epochSec), D2D1::RectF(plot.left, plot.bottom + 2, plot.left + 70, card.bottom - 2), fmtSmall_, theme_.textMuted);
    DrawTextLine(FormatEpochTime(pts[pts.size() / 2].epochSec), D2D1::RectF(plot.left + plotW * 0.5f - 35, plot.bottom + 2, plot.left + plotW * 0.5f + 35, card.bottom - 2), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    DrawTextLine(FormatEpochTime(pts.back().epochSec), D2D1::RectF(plot.right - 70, plot.bottom + 2, plot.right, card.bottom - 2), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    // Downsample gracefully if there are thousands of points (24h = 43,200 points -> draw at ~360 buckets)
    size_t n = pts.size();
    size_t step = std::max<size_t>(1, n / 360);

    auto drawCurve = [&](auto getter, const D2D1_COLOR_F& strokeCol, const D2D1_COLOR_F& fillCol) {
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (FAILED(d2dFactory_->CreatePathGeometry(&areaGeo)) || FAILED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            SafeRelease(areaGeo); SafeRelease(lineGeo); return;
        }
        ID2D1GeometrySink* areaSink = nullptr;
        ID2D1GeometrySink* lineSink = nullptr;
        areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);

        bool inSeg = false;
        float lastX = 0.0f;
        for (size_t i = 0; i < n; i += step) {
            double val = 0.0;
            bool ok = getter(pts[i], val);
            float px = plot.left + (static_cast<float>(i) / static_cast<float>(n - 1)) * plotW;
            float py = plot.bottom - static_cast<float>(std::clamp(val / yMax, 0.0, 1.0)) * plotH;
            if (ok) {
                if (!inSeg) {
                    areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                    inSeg = true;
                } else {
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->AddLine(D2D1::Point2F(px, py));
                }
                lastX = px;
            } else if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                inSeg = false;
            }
        }
        if (inSeg) {
            areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
            areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        areaSink->Close(); lineSink->Close();
        SafeRelease(areaSink); SafeRelease(lineSink);
        brush_->SetColor(fillCol);   rt_->FillGeometry(areaGeo, brush_);
        brush_->SetColor(strokeCol); rt_->DrawGeometry(lineGeo, brush_, 1.8f);
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    };

    if (isDataMode) {
        drawCurve([](const LogSeriesPoint& p, double& v) { v = p.dataToBps;  return p.hasDataTo;  }, theme_.seriesTo,  theme_.seriesToFill);
        drawCurve([](const LogSeriesPoint& p, double& v) { v = p.dataFroBps; return p.hasDataFro; }, theme_.seriesFro, theme_.seriesFroFill);
    } else {
        drawCurve([](const LogSeriesPoint& p, double& v) { v = p.utilPct; return p.hasUtil;  }, theme_.seriesTo,       theme_.seriesToFill);
        drawCurve([](const LogSeriesPoint& p, double& v) { v = p.powerW;  return p.hasPower; }, theme_.seriesPowerDel, theme_.seriesPowerDelFill);
        drawCurve([](const LogSeriesPoint& p, double& v) { v = p.tempC;   return p.hasTemp;  }, theme_.seriesTemp,     theme_.seriesTempFill);
    }

    // Interactive Hover Crosshair & Wall-Clock Tooltip
    if (!menuOpen_ && mouseInside_ && PtInRectF(plot, mouseX_, mouseY_)) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        size_t idx = std::min(n - 1, static_cast<size_t>(std::round(rel * static_cast<float>(n - 1))));
        const auto& p = pts[idx];
        float cx = plot.left + rel * plotW;

        brush_->SetColor(theme_.borderStrong);
        rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);

        float tw = 166.0f, th = isDataMode ? 58.0f : 74.0f;
        float tx = (cx + tw + 10.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
        float ty = plot.top + 6.0f;
        DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
        DrawTextLine(FormatEpochTime(p.epochSec), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);

        if (isDataMode) {
            DrawTextLine(L"To:  " + FormatBytesPerSec(p.dataToBps,  p.hasDataTo,  useBitsPerSec_), D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTo);
            DrawTextLine(L"Fro: " + FormatBytesPerSec(p.dataFroBps, p.hasDataFro, useBitsPerSec_), D2D1::RectF(tx + 8, ty + 36, tx + tw - 8, ty + 54), fmtMono_, theme_.seriesFro);
        } else {
            DrawTextLine(L"Util: " + FormatPercent(p.utilPct, p.hasUtil),                        D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTo);
            DrawTextLine(L"Pwr:  " + FormatPowerPlain(p.powerW, p.hasPower),                     D2D1::RectF(tx + 8, ty + 36, tx + tw - 8, ty + 54), fmtMono_, theme_.seriesPowerDel);
            DrawTextLine(L"Temp: " + FormatTempC(p.tempC, p.hasTemp, useFahrenheit_),            D2D1::RectF(tx + 8, ty + 54, tx + tw - 8, ty + 70), fmtMono_, theme_.seriesTemp);
        }
    }
}

void AppUI::DrawHistoryFlowBars(const D2D1_RECT_F& card) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(L"Data & Power Flow Breakdown Across Recorded Period",
                 D2D1::RectF(card.left + 14, card.top + 8, card.right - 14, card.top + 30),
                 fmtHeading_, theme_.textPrimary);

    float leftX  = card.left + 14.0f;
    float midX   = (card.left + card.right) * 0.5f;
    float rightX = card.right - 14.0f;
    float topY   = card.top + 36.0f;
    float availH = std::max(40.0f, card.bottom - topY - 10.0f);

    // Left column: Top Data Flow Entities (Ports & Disks)
    std::vector<const LogEntitySeries*> dataEnts;
    double maxDataBytes = 1.0;
    for (const auto& e : histSession_.entities) {
        double tot = e.totalToBytes + e.totalFroBytes;
        if (tot > 0.0) {
            dataEnts.push_back(&e);
            maxDataBytes = std::max(maxDataBytes, tot);
        }
    }
    std::sort(dataEnts.begin(), dataEnts.end(), [](const LogEntitySeries* a, const LogEntitySeries* b) {
        return (a->totalToBytes + a->totalFroBytes) > (b->totalToBytes + b->totalFroBytes);
    });

    // Right column: Top Power & Thermal Entities
    std::vector<const LogEntitySeries*> pwrEnts;
    double maxPwrW = 1.0;
    for (const auto& e : histSession_.entities) {
        if (e.hasAnyPower || e.hasAnyTemp) {
            pwrEnts.push_back(&e);
            maxPwrW = std::max(maxPwrW, e.peakPowerW);
        }
    }
    std::sort(pwrEnts.begin(), pwrEnts.end(), [](const LogEntitySeries* a, const LogEntitySeries* b) {
        return a->peakPowerW > b->peakPowerW;
    });

    constexpr float kBarRowH = 34.0f;
    int maxRows = std::max(1, static_cast<int>(availH / kBarRowH));

    // Draw Left: Data Flow Bars
    float col1W = midX - leftX - 16.0f;
    DrawTextLine(L"TOP DATA FLOW (TO + FRO)", D2D1::RectF(leftX, topY, leftX + col1W, topY + 18), fmtSmall_, theme_.textMuted);
    float ry = topY + 20.0f;
    for (int i = 0; i < maxRows && i < static_cast<int>(dataEnts.size()); ++i) {
        const auto* e = dataEnts[static_cast<size_t>(i)];
        double tot = e->totalToBytes + e->totalFroBytes;
        float fracTo  = static_cast<float>(std::clamp(e->totalToBytes  / maxDataBytes, 0.0, 1.0));
        float fracFro = static_cast<float>(std::clamp(e->totalFroBytes / maxDataBytes, 0.0, 1.0));

        DrawTextLine(e->name, D2D1::RectF(leftX, ry, leftX + col1W * 0.58f, ry + 16), fmtSmall_, theme_.textPrimary);
        DrawTextLine(FormatBytesSize(tot) + L" (To " + FormatBytesSize(e->totalToBytes) + L" / Fro " + FormatBytesSize(e->totalFroBytes) + L")",
                     D2D1::RectF(leftX + col1W * 0.48f, ry, leftX + col1W, ry + 16), fmtSmall_, theme_.textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);

        D2D1_RECT_F track = D2D1::RectF(leftX, ry + 18, leftX + col1W, ry + 26);
        DrawRoundedRect(track, 4.0f, theme_.bgChart, theme_.gridLine, 1.0f);
        float wTo  = col1W * fracTo;
        float wFro = std::min(col1W - wTo, col1W * fracFro);
        if (wTo > 1.0f)  DrawRoundedRect(D2D1::RectF(leftX, ry + 18, leftX + wTo, ry + 26), 4.0f, theme_.seriesTo, D2D1::ColorF(0, 0, 0, 0), 0.0f);
        if (wFro > 1.0f) DrawRoundedRect(D2D1::RectF(leftX + wTo, ry + 18, leftX + wTo + wFro, ry + 26), 4.0f, theme_.seriesFro, D2D1::ColorF(0, 0, 0, 0), 0.0f);

        ry += kBarRowH;
    }

    // Divider
    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(midX, topY), D2D1::Point2F(midX, card.bottom - 10.0f), brush_, 1.0f);

    // Draw Right: Power & Thermal Flow Bars
    float col2L = midX + 16.0f;
    float col2W = rightX - col2L;
    DrawTextLine(L"PEAK POWER & TEMPERATURE", D2D1::RectF(col2L, topY, rightX, topY + 18), fmtSmall_, theme_.textMuted);
    ry = topY + 20.0f;
    for (int i = 0; i < maxRows && i < static_cast<int>(pwrEnts.size()); ++i) {
        const auto* e = pwrEnts[static_cast<size_t>(i)];
        float fracP = e->hasAnyPower ? static_cast<float>(std::clamp(e->peakPowerW / maxPwrW, 0.0, 1.0)) : 0.0f;

        std::wstring rightStat;
        if (e->hasAnyPower) rightStat += L"Peak " + FormatPowerPlain(e->peakPowerW, true) + L" (Avg " + FormatPowerPlain(e->avgPowerW, true) + L")";
        if (e->hasAnyTemp) {
            if (!rightStat.empty()) rightStat += L"  |  ";
            rightStat += FormatTempC(e->peakTempC, true, useFahrenheit_);
        }

        DrawTextLine(e->name, D2D1::RectF(col2L, ry, col2L + col2W * 0.48f, ry + 16), fmtSmall_, theme_.textPrimary);
        DrawTextLine(rightStat, D2D1::RectF(col2L + col2W * 0.45f, ry, rightX, ry + 16), fmtSmall_, theme_.textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);

        D2D1_RECT_F track = D2D1::RectF(col2L, ry + 18, rightX, ry + 26);
        DrawRoundedRect(track, 4.0f, theme_.bgChart, theme_.gridLine, 1.0f);
        if (fracP > 0.01f) {
            DrawRoundedRect(D2D1::RectF(col2L, ry + 18, col2L + col2W * fracP, ry + 26), 4.0f, theme_.seriesPowerDel, D2D1::ColorF(0, 0, 0, 0), 0.0f);
        } else if (e->hasAnyTemp) {
            float fracT = static_cast<float>(std::clamp(e->peakTempC / 100.0, 0.0, 1.0));
            DrawRoundedRect(D2D1::RectF(col2L, ry + 18, col2L + col2W * fracT, ry + 26), 4.0f, theme_.seriesTemp, D2D1::ColorF(0, 0, 0, 0), 0.0f);
        }

        ry += kBarRowH;
    }
}

void AppUI::DrawSettingsPage(float width, float height) {
    constexpr float kPad = 24.0f;
    float maxW   = std::min(width - kPad * 2.0f, 860.0f);
    float left   = (width - maxW) * 0.5f;
    float viewTop = 58.0f;
    float viewH   = std::max(100.0f, height - viewTop);

    // 11 rows * (68 + 12) + header(64) + footer(74) + padding(24)
    float totalContentH = 64.0f + 11.0f * 80.0f + 74.0f + 24.0f;
    settingsMaxScrollY_ = std::max(0.0f, totalContentH - viewH);
    settingsScrollY_    = std::clamp(settingsScrollY_, 0.0f, settingsMaxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(0, viewTop, width, height), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    float y = 74.0f - settingsScrollY_;

    DrawTextLine(L"Settings", D2D1::RectF(left, y, left + 300, y + 30), fmtTitle_, theme_.textPrimary);
    DrawTextLine(L"App display, logging, startup & tray preferences — never modifies hardware or device properties",
                 D2D1::RectF(left, y + 30, left + maxW, y + 50), fmtSmall_, theme_.textSecondary);
    y += 64.0f;

    auto drawSettingRow = [&](const wchar_t* title, const std::wstring& desc,
                              const std::vector<std::tuple<const wchar_t*, bool, int>>& opts) {
        float rowH = 68.0f;
        D2D1_RECT_F card = D2D1::RectF(left, y, left + maxW, y + rowH);
        if (card.bottom >= viewTop && card.top <= height) {
            DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

            DrawTextLine(title, D2D1::RectF(card.left + 16, card.top + 10, card.left + maxW * 0.50f, card.top + 34),
                         fmtBold_, theme_.textPrimary);
            DrawTextLine(desc,  D2D1::RectF(card.left + 16, card.top + 34, card.left + maxW * 0.56f, card.top + 56),
                         fmtSmall_, theme_.textSecondary);

            float btnW = (opts.size() == 4) ? 72.0f : (opts.size() == 3 ? 94.0f : (opts.size() == 1 ? 154.0f : 124.0f));
            float gap  = 8.0f;
            float totalW = static_cast<float>(opts.size()) * btnW + static_cast<float>(opts.size() - 1) * gap;
            float bx = card.right - 16.0f - totalW;
            for (const auto& [label, selected, actId] : opts) {
                D2D1_RECT_F br = D2D1::RectF(bx, card.top + 18.0f, bx + btnW, card.bottom - 18.0f);
                bool hover = !menuOpen_ && mouseInside_ && PtInRectF(br, mouseX_, mouseY_) && mouseY_ >= viewTop;
                D2D1_COLOR_F bg = selected ? theme_.bgPillActive : (hover ? theme_.bgSurfaceHover : theme_.bgPillIdle);
                D2D1_COLOR_F fg = selected ? theme_.textOnAccent : theme_.textPrimary;
                DrawRoundedRect(br, 8.0f, bg, selected ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
                DrawTextLine(label, br, fmtSmall_, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
                if (br.bottom > viewTop && br.top < height) {
                    hitButtons_.push_back({br, actId, L""});
                }
                bx += btnW + gap;
            }
        }
        y += rowH + 12.0f;
    };

    drawSettingRow(L"Continuous Data Capture", L"Crash-safe background logging to .ptlog files (stays active while viewing History)", {
        { captureLogEnabled_ ? L"Capturing (ON)" : L"Paused (OFF)", captureLogEnabled_, kActToggleCaptureLog }
    });

    drawSettingRow(L"Capture Timeframe (Max 24 hrs)", L"Duration per continuous session file before rolling over", {
        { L"1 hr",   captureMaxHours_ == 1,  kActSetLogHrs1 },
        { L"6 hrs",  captureMaxHours_ == 6,  kActSetLogHrs6 },
        { L"12 hrs", captureMaxHours_ == 12, kActSetLogHrs12 },
        { L"24 hrs", captureMaxHours_ == 24, kActSetLogHrs24 }
    });

    drawSettingRow(L"Telemetry Storage Folder", captureLogDir_, {
        { L"Choose Folder...", false, kActChooseLogFolder }
    });

    drawSettingRow(L"Start on Windows Startup", L"Launch Port Tool automatically in the background when you sign in", {
        { startWithWindows_ ? L"Enabled" : L"Disabled", startWithWindows_, kActToggleStartWithWin }
    });

    drawSettingRow(L"Minimize to Tray on Close (X)", L"Hide to the system tray instead of exiting when clicking X (right-click tray to Exit)", {
        { minimizeToTray_ ? L"Minimize to Tray" : L"Exit App", minimizeToTray_, kActToggleMinimizeToTray }
    });

    drawSettingRow(L"Appearance Theme", L"Switch between Dark Mode and Light Mode", {
        { L"Dark Mode",  isDark_,  kActSetThemeDark },
        { L"Light Mode", !isDark_, kActSetThemeLight }
    });

    drawSettingRow(L"Sampling Frequency", L"How often hardware ports and system sensors update", {
        { L"0.5 sec", sampleIntervalMs_ == 500,  kActSetRate500 },
        { L"1.0 sec", sampleIntervalMs_ == 1000, kActSetRate1000 },
        { L"2.0 sec", sampleIntervalMs_ == 2000, kActSetRate2000 }
    });

    drawSettingRow(L"Temperature Unit", L"Display temperatures in Celsius or Fahrenheit across all views", {
        { L"Celsius (\u00B0C)",    !useFahrenheit_, kActSetTempC },
        { L"Fahrenheit (\u00B0F)",  useFahrenheit_, kActSetTempF }
    });

    drawSettingRow(L"Data Transfer Rate Unit", L"Choose Bytes/sec (MB/s) or Bits/sec (Mbps) for port & disk speeds", {
        { L"Bytes/sec", !useBitsPerSec_, kActSetDataBytes },
        { L"Bits/sec",   useBitsPerSec_, kActSetDataBits }
    });

    drawSettingRow(L"Unused Ports Visibility", L"Show or hide disconnected / unused ports (N/A) on the Main Ports Page", {
        { showUnusedPorts_ ? L"Showing All" : L"Active Only", showUnusedPorts_, kActToggleShowUnused }
    });

    drawSettingRow(L"Audio Waveform Oscilloscope", L"Live loopback / passive-only mic waveform on Audio port detail pages", {
        { enableAudioWave_ ? L"Enabled" : L"Disabled", enableAudioWave_, kActToggleAudioWave }
    });

    D2D1_RECT_F secCard = D2D1::RectF(left, y, left + maxW, y + 62.0f);
    if (secCard.bottom >= viewTop && secCard.top <= height) {
        DrawRoundedRect(secCard, 10.0f, theme_.bgBadgeActive, theme_.border, 1.0f);
        DrawTextLine(L"Read-Only Hardware Guarantee", D2D1::RectF(secCard.left + 16, secCard.top + 8, secCard.right - 16, secCard.top + 30),
                     fmtBold_, theme_.statusActive);
        DrawTextLine(L"Port Tool runs without administrator privileges (asInvoker) and never alters any hardware or device properties.",
                     D2D1::RectF(secCard.left + 16, secCard.top + 32, secCard.right - 16, secCard.top + 54),
                     fmtSmall_, theme_.textSecondary);
    }

    rt_->PopAxisAlignedClip();
}

// ============================================================================
// PORTS TAB — MAIN PAGE
// ============================================================================
void AppUI::DrawMainPage(float width, float height) {
    constexpr float kPad = 20.0f;
    float y = 72.0f;

    size_t totalPorts  = ports_.size();
    size_t activePorts = 0;
    double totalToBps  = 0.0;
    double totalFroBps = 0.0;
    double sysPowerW   = 0.0;
    PowerDirection sysPowerDir = PowerDirection::None;
    bool hasSysPower = false;

    for (const auto& p : ports_) {
        if (p.active) ++activePorts;
        if (p.current.hasDataTo)  totalToBps  += p.current.bytesToSec;
        if (p.current.hasDataFro) totalFroBps += p.current.bytesFroSec;
        if (p.category == PortCategory::Power && p.current.hasPower && !hasSysPower) {
            hasSysPower = true;
            sysPowerW   = p.current.powerWatts;
            sysPowerDir = p.current.powerDir;
        }
    }

    float kpiGap = 12.0f;
    float kpiW   = (width - kPad * 2.0f - kpiGap * 3.0f) / 4.0f;
    float kpiH   = 66.0f;

    struct KpiItem { std::wstring label; std::wstring value; D2D1_COLOR_F accent; };
    std::vector<KpiItem> kpis = {
        { L"Active / Total Ports", std::to_wstring(activePorts) + L" / " + std::to_wstring(totalPorts), theme_.statusActive },
        { L"Total Data To (Out)",  FormatBytesPerSec(totalToBps, true, useBitsPerSec_), theme_.seriesTo },
        { L"Total Data Fro (In)",  FormatBytesPerSec(totalFroBps, true, useBitsPerSec_), theme_.seriesFro },
        { L"System Power",         FormatPower(sysPowerW, sysPowerDir, hasSysPower),
          (sysPowerDir == PowerDirection::Accepted) ? theme_.seriesPowerAcc : theme_.seriesPowerDel }
    };

    for (size_t i = 0; i < kpis.size(); ++i) {
        float x = kPad + static_cast<float>(i) * (kpiW + kpiGap);
        D2D1_RECT_F card = D2D1::RectF(x, y, x + kpiW, y + kpiH);
        DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(kpis[i].label, D2D1::RectF(x + 14, y + 10, x + kpiW - 14, y + 26), fmtSmall_, theme_.textSecondary);
        DrawTextLine(kpis[i].value, D2D1::RectF(x + 14, y + 28, x + kpiW - 14, y + 58), fmtKpi_, kpis[i].accent);
    }

    y += kpiH + 14.0f;

    struct FilterPill { const wchar_t* label; int filterVal; int actId; };
    const FilterPill pills[] = {
        { L"All Ports", -1,                                      kActFilterAll },
        { L"USB",       static_cast<int>(PortCategory::USB),     kActFilterUSB },
        { L"Network",   static_cast<int>(PortCategory::Network), kActFilterNet },
        { L"Power",     static_cast<int>(PortCategory::Power),   kActFilterPower },
        { L"Display",   static_cast<int>(PortCategory::Display), kActFilterDisplay },
        { L"Audio",     static_cast<int>(PortCategory::Audio),   kActFilterAudio },
        { L"Serial",    static_cast<int>(PortCategory::Serial),  kActFilterSerial },
    };

    float px = kPad;
    for (const auto& pill : pills) {
        float pw = (pill.filterVal == -1) ? 84.0f : 74.0f;
        D2D1_RECT_F r = D2D1::RectF(px, y, px + pw, y + 28.0f);
        bool selected = (categoryFilter_ == pill.filterVal);
        bool hover    = mouseInside_ && PtInRectF(r, mouseX_, mouseY_);
        D2D1_COLOR_F bg = selected ? theme_.bgPillActive : (hover ? theme_.bgSurfaceHover : theme_.bgPillIdle);
        D2D1_COLOR_F fg = selected ? theme_.textOnAccent : theme_.textPrimary;
        DrawRoundedRect(r, 14.0f, bg, selected ? D2D1::ColorF(0, 0, 0, 0) : theme_.border, 1.0f);
        DrawTextLine(pill.label, r, fmtSmall_, fg, DWRITE_TEXT_ALIGNMENT_CENTER);
        hitButtons_.push_back({r, pill.actId, L""});
        px += pw + 8.0f;
    }

    DrawTextLine(L"Click any port name to view its live graphs",
                 D2D1::RectF(px + 10.0f, y, width - kPad, y + 28.0f),
                 fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    y += 40.0f;

    D2D1_RECT_F tableBox = D2D1::RectF(kPad, y, width - kPad, height - 16.0f);
    DrawRoundedRect(tableBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    float tw = tableBox.right - tableBox.left;
    float colName = tableBox.left + 16.0f;
    float colCat  = tableBox.left + tw * 0.27f;
    float colStat = tableBox.left + tw * 0.35f;
    float colDev  = tableBox.left + tw * 0.45f;
    float colTo   = tableBox.left + tw * 0.68f;
    float colFro  = tableBox.left + tw * 0.78f;
    float colPwr  = tableBox.left + tw * 0.88f;

    constexpr float kHdrH = 36.0f;
    D2D1_RECT_F hdrRect = D2D1::RectF(tableBox.left, tableBox.top, tableBox.right, tableBox.top + kHdrH);
    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(hdrRect.left, hdrRect.bottom), D2D1::Point2F(hdrRect.right, hdrRect.bottom), brush_, 1.0f);

    DrawTextLine(L"PORT NAME",        D2D1::RectF(colName, hdrRect.top, colCat - 8,      hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"TYPE",             D2D1::RectF(colCat,  hdrRect.top, colStat - 8,     hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"STATUS",           D2D1::RectF(colStat, hdrRect.top, colDev - 8,      hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"CONNECTED DEVICE", D2D1::RectF(colDev,  hdrRect.top, colTo - 8,       hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"TO (OUT)",         D2D1::RectF(colTo,   hdrRect.top, colFro - 8,      hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(L"FRO (IN)",         D2D1::RectF(colFro,  hdrRect.top, colPwr - 8,      hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(L"POWER",            D2D1::RectF(colPwr,  hdrRect.top, tableBox.right - 16, hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    auto list = GetFilteredPorts();
    constexpr float kRowH = 44.0f;
    float listTop  = hdrRect.bottom;
    float listH    = std::max(0.0f, tableBox.bottom - listTop);
    float contentH = static_cast<float>(list.size()) * kRowH;
    maxScrollY_    = std::max(0.0f, contentH - listH);
    scrollY_       = std::clamp(scrollY_, 0.0f, maxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(tableBox.left + 1.0f, listTop + 1.0f, tableBox.right - 1.0f, tableBox.bottom - 1.0f),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (list.empty()) {
        DrawTextLine(L"No ports detected in this category.",
                     D2D1::RectF(tableBox.left, listTop + 20, tableBox.right, listTop + 60),
                     fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else {
        for (size_t i = 0; i < list.size(); ++i) {
            const PortInfo* p = list[i];
            float ry = listTop + static_cast<float>(i) * kRowH - scrollY_;
            if (ry + kRowH < listTop || ry > tableBox.bottom) continue;

            D2D1_RECT_F rowRect = D2D1::RectF(tableBox.left + 1.0f, ry, tableBox.right - 1.0f, ry + kRowH);
            bool hover = mouseInside_ && PtInRectF(rowRect, mouseX_, mouseY_) &&
                         mouseY_ >= listTop && mouseY_ <= tableBox.bottom;

            if (hover) {
                brush_->SetColor(theme_.bgSurfaceHover);
                rt_->FillRectangle(rowRect, brush_);
            }

            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(rowRect.left + 12.0f, rowRect.bottom),
                          D2D1::Point2F(rowRect.right - 12.0f, rowRect.bottom), brush_, 1.0f);

            DrawTextLine(p->name, D2D1::RectF(colName, ry, colCat - 8, ry + kRowH),
                         fmtBold_, hover ? theme_.textAccent : theme_.textPrimary);

            DrawTextLine(CategoryToString(p->category), D2D1::RectF(colCat, ry, colStat - 8, ry + kRowH),
                         fmtSmall_, theme_.textSecondary);

            D2D1_RECT_F badge = D2D1::RectF(colStat, ry + 11.0f, std::min(colDev - 12.0f, colStat + 84.0f), ry + kRowH - 11.0f);
            DrawRoundedRect(badge, 11.0f, p->active ? theme_.bgBadgeActive : theme_.bgBadgeUnused,
                            D2D1::ColorF(0, 0, 0, 0), 0.0f);
            DrawTextLine(p->statusText, badge, fmtSmall_,
                         p->active ? theme_.statusActive : theme_.statusUnused, DWRITE_TEXT_ALIGNMENT_CENTER);

            DrawTextLine(p->connectedDevice.empty() ? L"N/A" : p->connectedDevice,
                         D2D1::RectF(colDev, ry, colTo - 8, ry + kRowH),
                         fmtBody_, p->active ? theme_.textPrimary : theme_.textMuted);

            std::wstring toStr = FormatBytesPerSec(p->current.bytesToSec, p->current.hasDataTo, useBitsPerSec_);
            DrawTextLine(toStr, D2D1::RectF(colTo, ry, colFro - 8, ry + kRowH),
                         fmtMono_, p->current.hasDataTo ? theme_.seriesTo : theme_.textMuted,
                         DWRITE_TEXT_ALIGNMENT_TRAILING);

            std::wstring froStr = FormatBytesPerSec(p->current.bytesFroSec, p->current.hasDataFro, useBitsPerSec_);
            DrawTextLine(froStr, D2D1::RectF(colFro, ry, colPwr - 8, ry + kRowH),
                         fmtMono_, p->current.hasDataFro ? theme_.seriesFro : theme_.textMuted,
                         DWRITE_TEXT_ALIGNMENT_TRAILING);

            std::wstring pwrStr = FormatPower(p->current.powerWatts, p->current.powerDir, p->current.hasPower);
            D2D1_COLOR_F pwrCol = theme_.textMuted;
            if (p->current.hasPower) {
                pwrCol = (p->current.powerDir == PowerDirection::Accepted) ? theme_.seriesPowerAcc : theme_.seriesPowerDel;
            }
            DrawTextLine(pwrStr, D2D1::RectF(colPwr, ry, tableBox.right - 16, ry + kRowH),
                         fmtMono_, pwrCol, DWRITE_TEXT_ALIGNMENT_TRAILING);

            D2D1_RECT_F hitR = D2D1::RectF(rowRect.left, std::max(rowRect.top, listTop),
                                           rowRect.right, std::min(rowRect.bottom, tableBox.bottom));
            if (hitR.bottom > hitR.top) {
                hitButtons_.push_back({hitR, kActOpenPort, p->id});
            }
        }
    }

    if (maxScrollY_ > 0.0f && listH > 20.0f) {
        float thumbH = std::max(28.0f, listH * (listH / contentH));
        float thumbY = listTop + (scrollY_ / maxScrollY_) * (listH - thumbH);
        D2D1_RECT_F thumb = D2D1::RectF(tableBox.right - 8.0f, thumbY + 2.0f, tableBox.right - 3.0f, thumbY + thumbH - 2.0f);
        DrawRoundedRect(thumb, 2.5f, theme_.borderStrong, D2D1::ColorF(0, 0, 0, 0), 0.0f);
    }

    rt_->PopAxisAlignedClip();
}

// ============================================================================
// PORTS TAB — DETAIL VIEW & LIVE GRAPHS
// ============================================================================
void AppUI::DrawDetailPage(float width, float height) {
    constexpr float kPad = 20.0f;
    float y = 70.0f;

    D2D1_RECT_F backBtn = D2D1::RectF(kPad, y, kPad + 168.0f, y + 34.0f);
    bool hoverBack = mouseInside_ && PtInRectF(backBtn, mouseX_, mouseY_);
    DrawRoundedRect(backBtn, 8.0f, hoverBack ? theme_.bgSurfaceHover : theme_.bgSurface, theme_.borderStrong, 1.0f);
    DrawTextLine(L"<- Back to All Ports", backBtn, fmtBold_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({backBtn, kActBackToMain, L""});

    const PortInfo* port = FindSelectedPort();
    if (!port) {
        DrawTextLine(L"Selected port is no longer present.",
                     D2D1::RectF(kPad, y + 60, width - kPad, y + 100), fmtHeading_, theme_.textSecondary);
        return;
    }

    float viewTop = 112.0f;
    float viewH   = std::max(120.0f, height - viewTop);

    // Compute total content height for smooth scrolling
    float hdrH = 88.0f;
    int cols = (width >= 1020.0f) ? 4 : 3;
    float specRowH = 30.0f;
    float specBoxH = port->details.empty() ? 0.0f : (34.0f + static_cast<float>(std::max(1, static_cast<int>((port->details.size() + cols - 1) / cols))) * specRowH + 10.0f);

    const MetricTrack* activeTrack = nullptr;
    if (!activeStatGraphKey_.empty()) {
        for (const auto& mt : port->metricTracks) {
            if (mt.key == activeStatGraphKey_) { activeTrack = &mt; break; }
        }
    }
    float customGraphH = activeTrack ? 220.0f : 0.0f;
    float essGraphH    = std::max(210.0f, (viewH - hdrH - specBoxH - 48.0f) * 0.5f);
    float totalH       = hdrH + 14.0f + (specBoxH > 0 ? specBoxH + 12.0f : 0.0f) +
                         (customGraphH > 0 ? customGraphH + 14.0f : 0.0f) +
                         essGraphH * 2.0f + 16.0f + 20.0f;

    detailMaxScrollY_ = std::max(0.0f, totalH - viewH);
    detailScrollY_    = std::clamp(detailScrollY_, 0.0f, detailMaxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(0, viewTop, width, height), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    y = viewTop + 4.0f - detailScrollY_;

    D2D1_RECT_F hdrCard = D2D1::RectF(kPad, y, width - kPad, y + hdrH);
    DrawRoundedRect(hdrCard, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(port->name, D2D1::RectF(hdrCard.left + 16, hdrCard.top + 10, hdrCard.left + 540, hdrCard.top + 36),
                 fmtTitle_, theme_.textPrimary);

    std::wstring subLine = std::wstring(CategoryToString(port->category)) + L"  |  Device: " +
                           (port->connectedDevice.empty() ? L"N/A" : port->connectedDevice) +
                           L"  |  " + port->hardwareSpec;
    DrawTextLine(subLine, D2D1::RectF(hdrCard.left + 16, hdrCard.top + 38, hdrCard.right - 360, hdrCard.top + 60),
                 fmtBody_, theme_.textSecondary);

    D2D1_RECT_F statPill = D2D1::RectF(hdrCard.left + 16, hdrCard.top + 62, hdrCard.left + 116, hdrCard.top + 82);
    DrawRoundedRect(statPill, 10.0f, port->active ? theme_.bgBadgeActive : theme_.bgBadgeUnused, D2D1::ColorF(0, 0, 0, 0), 0.0f);
    DrawTextLine(port->statusText, statPill, fmtSmall_, port->active ? theme_.statusActive : theme_.statusUnused,
                 DWRITE_TEXT_ALIGNMENT_CENTER);

    float rx = hdrCard.right - 340.0f;
    DrawTextLine(L"TO (OUT)", D2D1::RectF(rx, hdrCard.top + 14, rx + 105, hdrCard.top + 32), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(FormatBytesPerSec(port->current.bytesToSec, port->current.hasDataTo, useBitsPerSec_),
                 D2D1::RectF(rx, hdrCard.top + 34, rx + 105, hdrCard.top + 62), fmtBold_,
                 port->current.hasDataTo ? theme_.seriesTo : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(L"FRO (IN)", D2D1::RectF(rx + 110, hdrCard.top + 14, rx + 215, hdrCard.top + 32), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(FormatBytesPerSec(port->current.bytesFroSec, port->current.hasDataFro, useBitsPerSec_),
                 D2D1::RectF(rx + 110, hdrCard.top + 34, rx + 215, hdrCard.top + 62), fmtBold_,
                 port->current.hasDataFro ? theme_.seriesFro : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(L"POWER", D2D1::RectF(rx + 220, hdrCard.top + 14, rx + 324, hdrCard.top + 32), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    D2D1_COLOR_F pwrCol = theme_.textMuted;
    if (port->current.hasPower) {
        pwrCol = (port->current.powerDir == PowerDirection::Accepted) ? theme_.seriesPowerAcc : theme_.seriesPowerDel;
    }
    DrawTextLine(FormatPower(port->current.powerWatts, port->current.powerDir, port->current.hasPower),
                 D2D1::RectF(rx + 220, hdrCard.top + 34, rx + 324, hdrCard.top + 62), fmtBold_,
                 pwrCol, DWRITE_TEXT_ALIGNMENT_TRAILING);

    y += hdrH + 14.0f;

    // Optional Port Hardware Details Grid (clickable stats open on-demand graphs!)
    if (!port->details.empty()) {
        D2D1_RECT_F specBox = D2D1::RectF(kPad, y, width - kPad, y + specBoxH);
        DrawRoundedRect(specBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(L"Port Hardware Details (click any highlighted stat to open its live graph)",
                     D2D1::RectF(specBox.left + 14, specBox.top + 6, specBox.right - 14, specBox.top + 28),
                     fmtSmall_, theme_.textMuted);

        float cellW = (specBox.right - specBox.left - 24.0f) / static_cast<float>(cols);
        for (size_t i = 0; i < port->details.size(); ++i) {
            const auto& st = port->details[i];
            int r = static_cast<int>(i) / cols;
            int c = static_cast<int>(i) % cols;
            float cx = specBox.left + 12.0f + static_cast<float>(c) * cellW;
            float cy = specBox.top + 30.0f + static_cast<float>(r) * specRowH;
            D2D1_RECT_F cellR = D2D1::RectF(cx, cy + 2.0f, cx + cellW - 8.0f, cy + specRowH - 2.0f);
            bool clickable = !st.metricKey.empty();
            bool selected  = clickable && (activeStatGraphKey_ == st.metricKey);
            bool hover     = clickable && !menuOpen_ && mouseInside_ && PtInRectF(cellR, mouseX_, mouseY_) && mouseY_ >= viewTop;

            if (clickable) {
                DrawRoundedRect(cellR, 6.0f,
                                selected ? theme_.bgSurfaceHover : (hover ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                                selected ? theme_.bgPillActive : theme_.border, selected ? 1.5f : 1.0f);
                if (cellR.bottom > viewTop && cellR.top < height) {
                    hitButtons_.push_back({cellR, kActToggleStatGraph, st.metricKey});
                }
            }
            DrawTextLine(st.label + L":", D2D1::RectF(cellR.left + 6, cellR.top, cellR.left + (cellW - 14) * 0.50f, cellR.bottom),
                         fmtSmall_, clickable ? (selected ? theme_.textAccent : theme_.textSecondary) : theme_.textMuted);
            DrawTextLine(st.value, D2D1::RectF(cellR.left + (cellW - 14) * 0.50f, cellR.top, cellR.right - 6, cellR.bottom),
                         fmtMono_, clickable ? theme_.textAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
        y += specBoxH + 12.0f;
    }

    // On-Demand Clicked Stat Graph (only shown when user clicks a stat!)
    if (activeTrack) {
        DrawMetricTrackGraph(D2D1::RectF(kPad, y, width - kPad, y + customGraphH), *activeTrack);
        y += customGraphH + 14.0f;
    }

    // Essential Always-Open Graphs
    if (port->category == PortCategory::Audio) {
        DrawAudioWaveformGraph(D2D1::RectF(kPad, y, width - kPad, y + essGraphH), *port);
        DrawDataGraph(D2D1::RectF(kPad, y + essGraphH + 16.0f, width - kPad, y + essGraphH * 2.0f + 16.0f), *port);
    } else {
        DrawDataGraph(D2D1::RectF(kPad, y, width - kPad, y + essGraphH), *port);
        DrawPowerGraph(D2D1::RectF(kPad, y + essGraphH + 16.0f, width - kPad, y + essGraphH * 2.0f + 16.0f), *port);
    }

    rt_->PopAxisAlignedClip();
}

void AppUI::DrawAudioWaveformGraph(const D2D1_RECT_F& card, const PortInfo& port) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    bool isOutput = (port.name.rfind(L"Audio Out:", 0) == 0);
    DrawTextLine(isOutput ? L"Live Audio Output Waveform (Loopback Oscilloscope)"
                          : L"Live Audio Input Waveform (Microphone Oscilloscope)",
                 D2D1::RectF(card.left + 16, card.top + 10, card.left + 480, card.top + 34),
                 fmtHeading_, theme_.textPrimary);

    WaveformSnapshot snap = audioTap_.GetSnapshot();

    // Live Peak dBFS & Level readout on top right
    if (port.active && snap.active) {
        double db = (snap.peakLinear > 1e-5f) ? (20.0 * std::log10(static_cast<double>(snap.peakLinear))) : -96.0;
        wchar_t dbBuf[64];
        if (db <= -90.0) swprintf_s(dbBuf, L"Peak: Silent (-inf dB)");
        else             swprintf_s(dbBuf, L"Peak: %.1f dBFS  |  RMS: %.0f%%", db, snap.rmsLinear * 100.0f);
        DrawTextLine(dbBuf, D2D1::RectF(card.right - 280, card.top + 11, card.right - 16, card.top + 34),
                     fmtMono_, isOutput ? theme_.seriesTo : theme_.seriesFro, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    D2D1_RECT_F plot = D2D1::RectF(card.left + 58.0f, card.top + 42.0f, card.right - 20.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    if (!enableAudioWave_) {
        DrawTextLine(L"Audio Waveform Disabled in Settings", plot, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    if (!port.active) {
        DrawTextLine(L"N/A — Audio Port Unplugged", plot, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    if (snap.micIdleNoExternalApp) {
        DrawTextLine(L"N/A — Microphone Not In Use by Any App (Kept Off in Passive Read-Only Mode)",
                     plot, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    if (!snap.active || snap.samples.size() < 2) {
        DrawTextLine(L"Starting read-only WASAPI audio stream...", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;
    float midY  = (plot.top + plot.bottom) * 0.5f;

    // Horizontal gridlines (+1.0, +0.5, 0.0, -0.5, -1.0)
    const wchar_t* yLbls[] = { L"+1.0", L"+0.5", L"0.0", L"-0.5", L"-1.0" };
    for (int i = 0; i < 5; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.top + frac * plotH;
        if (i == 2) {
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        } else if (i == 1 || i == 3) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(yLbls[i], D2D1::RectF(card.left + 6.0f, gy - 8.0f, plot.left - 8.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    // Waveform PathGeometry
    ID2D1PathGeometry* waveGeo = nullptr;
    if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&waveGeo)) && waveGeo) {
        ID2D1GeometrySink* sink = nullptr;
        if (SUCCEEDED(waveGeo->Open(&sink)) && sink) {
            size_t n = snap.samples.size();
            float halfH = (plotH * 0.5f) - 4.0f;
            for (size_t i = 0; i < n; ++i) {
                float px = plot.left + (static_cast<float>(i) / static_cast<float>(n - 1)) * plotW;
                float py = midY - std::clamp(snap.samples[i], -1.0f, 1.0f) * halfH;
                if (i == 0) sink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                else        sink->AddLine(D2D1::Point2F(px, py));
            }
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            SafeRelease(sink);

            brush_->SetColor(isOutput ? theme_.seriesTo : theme_.seriesFro);
            rt_->DrawGeometry(waveGeo, brush_, 1.8f);
        }
        SafeRelease(waveGeo);
    }

    // Subtle peak meter bar along the bottom of the card
    float barW = (plot.right - plot.left) * std::clamp(snap.peakLinear, 0.0f, 1.0f);
    if (barW > 1.0f) {
        D2D1_RECT_F meterBg = D2D1::RectF(plot.left, plot.bottom + 6.0f, plot.right, plot.bottom + 12.0f);
        DrawRoundedRect(meterBg, 3.0f, theme_.gridLine, D2D1::ColorF(0, 0, 0, 0), 0.0f);
        D2D1_RECT_F meterFg = D2D1::RectF(plot.left, plot.bottom + 6.0f, plot.left + barW, plot.bottom + 12.0f);
        DrawRoundedRect(meterFg, 3.0f, isOutput ? theme_.seriesTo : theme_.seriesFro, D2D1::ColorF(0, 0, 0, 0), 0.0f);
    }
}

void AppUI::DrawDataGraph(const D2D1_RECT_F& card, const PortInfo& port) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(L"Data Transfer Speed vs Time (To & Fro)",
                 D2D1::RectF(card.left + 16, card.top + 10, card.left + 380, card.top + 34),
                 fmtHeading_, theme_.textPrimary);

    if (!port.dataNote.empty()) {
        DrawTextLine(port.dataNote,
                     D2D1::RectF(card.left + 360, card.top + 12, card.right - 190, card.top + 34),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    float lx = card.right - 175.0f;
    brush_->SetColor(theme_.seriesTo);
    rt_->FillRectangle(D2D1::RectF(lx, card.top + 18, lx + 12, card.top + 26), brush_);
    DrawTextLine(L"To (Out)", D2D1::RectF(lx + 16, card.top + 10, lx + 82, card.top + 34), fmtSmall_, theme_.textSecondary);

    brush_->SetColor(theme_.seriesFro);
    rt_->FillRectangle(D2D1::RectF(lx + 86, card.top + 18, lx + 98, card.top + 26), brush_);
    DrawTextLine(L"Fro (In)", D2D1::RectF(lx + 102, card.top + 10, lx + 168, card.top + 34), fmtSmall_, theme_.textSecondary);

    D2D1_RECT_F plot = D2D1::RectF(card.left + 78.0f, card.top + 42.0f, card.right - 20.0f, card.bottom - 28.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyData = false;
    double maxVal = 0.0;
    for (const auto& s : port.history) {
        if (s.hasDataTo)  { anyData = true; maxVal = std::max(maxVal, s.bytesToSec); }
        if (s.hasDataFro) { anyData = true; maxVal = std::max(maxVal, s.bytesFroSec); }
    }

    if (!anyData) {
        DrawTextLine(L"N/A — Port Unused or Data Transfer Telemetry Unavailable",
                     plot, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = NiceUpperBound(maxVal * 1.15, 1024.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(FormatBytesPerSec(yMax * frac, true, useBitsPerSec_),
                     D2D1::RectF(card.left + 6.0f, gy - 9.0f, plot.left - 8.0f, gy + 9.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-45s", L"-30s", L"-15s", L"Now" };
    for (int i = 0; i < 5; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 4) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 28.0f, plot.bottom + 4.0f, gx + 28.0f, card.bottom - 4.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = port.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        double ratio = std::clamp(v / yMax, 0.0, 1.0);
        return plot.bottom - static_cast<float>(ratio) * plotH;
    };

    auto drawSeries = [&](bool isTo, const D2D1_COLOR_F& strokeCol, const D2D1_COLOR_F& fillCol) {
        if (n < 2) return;
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (FAILED(d2dFactory_->CreatePathGeometry(&areaGeo)) || FAILED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            SafeRelease(areaGeo);
            SafeRelease(lineGeo);
            return;
        }
        ID2D1GeometrySink* areaSink = nullptr;
        ID2D1GeometrySink* lineSink = nullptr;
        areaGeo->Open(&areaSink);
        lineGeo->Open(&lineSink);

        bool inSeg = false;
        float lastX = 0.0f;

        for (size_t i = 0; i < n; ++i) {
            const auto& s = port.history[i];
            bool valid = isTo ? s.hasDataTo : s.hasDataFro;
            double val = isTo ? s.bytesToSec : s.bytesFroSec;
            float px = xForIndex(i);
            float py = yForVal(val);

            if (valid) {
                if (!inSeg) {
                    areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                    inSeg = true;
                } else {
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->AddLine(D2D1::Point2F(px, py));
                }
                lastX = px;
            } else if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                inSeg = false;
            }
        }
        if (inSeg) {
            areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
            areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        }

        areaSink->Close();
        lineSink->Close();
        SafeRelease(areaSink);
        SafeRelease(lineSink);

        brush_->SetColor(fillCol);
        rt_->FillGeometry(areaGeo, brush_);
        brush_->SetColor(strokeCol);
        rt_->DrawGeometry(lineGeo, brush_, 2.0f);

        SafeRelease(areaGeo);
        SafeRelease(lineGeo);
    };

    drawSeries(true,  theme_.seriesTo,  theme_.seriesToFill);
    drawSeries(false, theme_.seriesFro, theme_.seriesFroFill);

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = port.history[idx];
            float cx = xForIndex(idx);

            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);

            if (s.hasDataTo) {
                brush_->SetColor(theme_.seriesTo);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.bytesToSec)), 4.0f, 4.0f), brush_);
            }
            if (s.hasDataFro) {
                brush_->SetColor(theme_.seriesFro);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.bytesFroSec)), 4.0f, 4.0f), brush_);
            }

            std::wstring tipTime = FormatSecondsAgo(n, idx);
            std::wstring tipTo   = L"To:  " + FormatBytesPerSec(s.bytesToSec, s.hasDataTo, useBitsPerSec_);
            std::wstring tipFro  = L"Fro: " + FormatBytesPerSec(s.bytesFroSec, s.hasDataFro, useBitsPerSec_);

            float tw = 152.0f, th = 62.0f;
            float tx = (cx + tw + 14.0f < plot.right) ? (cx + 10.0f) : (cx - tw - 10.0f);
            float ty = plot.top + 8.0f;
            D2D1_RECT_F tipR = D2D1::RectF(tx, ty, tx + tw, ty + th);
            DrawRoundedRect(tipR, 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(tipTime, D2D1::RectF(tx + 8, ty + 4,  tx + tw - 8, ty + 20), fmtSmall_, theme_.textMuted);
            DrawTextLine(tipTo,   D2D1::RectF(tx + 8, ty + 20, tx + tw - 8, ty + 38), fmtMono_,  theme_.seriesTo);
            DrawTextLine(tipFro,  D2D1::RectF(tx + 8, ty + 38, tx + tw - 8, ty + 56), fmtMono_,  theme_.seriesFro);
        }
    }
}

void AppUI::DrawPowerGraph(const D2D1_RECT_F& card, const PortInfo& port) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(L"Power Delivered / Accepted vs Time",
                 D2D1::RectF(card.left + 16, card.top + 10, card.left + 340, card.top + 34),
                 fmtHeading_, theme_.textPrimary);

    if (!port.powerNote.empty()) {
        DrawTextLine(port.powerNote,
                     D2D1::RectF(card.left + 320, card.top + 12, card.right - 225, card.top + 34),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    float lx = card.right - 210.0f;
    brush_->SetColor(theme_.seriesPowerDel);
    rt_->FillRectangle(D2D1::RectF(lx, card.top + 18, lx + 12, card.top + 26), brush_);
    DrawTextLine(L"Delivered", D2D1::RectF(lx + 16, card.top + 10, lx + 96, card.top + 34), fmtSmall_, theme_.textSecondary);

    brush_->SetColor(theme_.seriesPowerAcc);
    rt_->FillRectangle(D2D1::RectF(lx + 100, card.top + 18, lx + 112, card.top + 26), brush_);
    DrawTextLine(L"Accepted", D2D1::RectF(lx + 116, card.top + 10, lx + 200, card.top + 34), fmtSmall_, theme_.textSecondary);

    D2D1_RECT_F plot = D2D1::RectF(card.left + 78.0f, card.top + 42.0f, card.right - 20.0f, card.bottom - 28.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyPower = false;
    double maxW = 0.0;
    PowerDirection dominantDir = PowerDirection::Delivered;
    for (const auto& s : port.history) {
        if (s.hasPower && s.powerDir != PowerDirection::None) {
            anyPower = true;
            maxW = std::max(maxW, s.powerWatts);
            dominantDir = s.powerDir;
        }
    }

    if (!anyPower) {
        DrawTextLine(L"N/A — Port Unused or Power Telemetry Not Reported by Hardware",
                     plot, fmtHeading_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = NiceUpperBound(maxW * 1.25, 1.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(FormatPowerShort(yMax * frac, dominantDir, true),
                     D2D1::RectF(card.left + 6.0f, gy - 9.0f, plot.left - 8.0f, gy + 9.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-45s", L"-30s", L"-15s", L"Now" };
    for (int i = 0; i < 5; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 4) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 28.0f, plot.bottom + 4.0f, gx + 28.0f, card.bottom - 4.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = port.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        double ratio = std::clamp(v / yMax, 0.0, 1.0);
        return plot.bottom - static_cast<float>(ratio) * plotH;
    };

    D2D1_COLOR_F strokeCol = (dominantDir == PowerDirection::Accepted) ? theme_.seriesPowerAcc     : theme_.seriesPowerDel;
    D2D1_COLOR_F fillCol   = (dominantDir == PowerDirection::Accepted) ? theme_.seriesPowerAccFill : theme_.seriesPowerDelFill;

    if (n >= 2) {
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&areaGeo)) && SUCCEEDED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            ID2D1GeometrySink* areaSink = nullptr;
            ID2D1GeometrySink* lineSink = nullptr;
            areaGeo->Open(&areaSink);
            lineGeo->Open(&lineSink);

            bool inSeg = false;
            float lastX = 0.0f;
            for (size_t i = 0; i < n; ++i) {
                const auto& s = port.history[i];
                bool valid = s.hasPower && s.powerDir != PowerDirection::None;
                float px = xForIndex(i);
                float py = yForVal(s.powerWatts);

                if (valid) {
                    if (!inSeg) {
                        areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                        inSeg = true;
                    } else {
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->AddLine(D2D1::Point2F(px, py));
                    }
                    lastX = px;
                } else if (inSeg) {
                    areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                    areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                    inSeg = false;
                }
            }
            if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            areaSink->Close();
            lineSink->Close();
            SafeRelease(areaSink);
            SafeRelease(lineSink);

            brush_->SetColor(fillCol);
            rt_->FillGeometry(areaGeo, brush_);
            brush_->SetColor(strokeCol);
            rt_->DrawGeometry(lineGeo, brush_, 2.2f);
        }
        SafeRelease(areaGeo);
        SafeRelease(lineGeo);
    }

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = port.history[idx];
            float cx = xForIndex(idx);

            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);

            if (s.hasPower && s.powerDir != PowerDirection::None) {
                D2D1_COLOR_F dotCol = (s.powerDir == PowerDirection::Accepted) ? theme_.seriesPowerAcc : theme_.seriesPowerDel;
                brush_->SetColor(dotCol);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.powerWatts)), 4.0f, 4.0f), brush_);
            }

            std::wstring tipTime = FormatSecondsAgo(n, idx);
            std::wstring tipVal  = FormatPower(s.powerWatts, s.powerDir, s.hasPower);
            std::wstring tipDir  = (!s.hasPower || s.powerDir == PowerDirection::None) ? L"Status: N/A" :
                                   (s.powerDir == PowerDirection::Accepted ? L"Direction: Accepted" : L"Direction: Delivered");

            float tw = 164.0f, th = 62.0f;
            float tx = (cx + tw + 14.0f < plot.right) ? (cx + 10.0f) : (cx - tw - 10.0f);
            float ty = plot.top + 8.0f;
            D2D1_RECT_F tipR = D2D1::RectF(tx, ty, tx + tw, ty + th);
            DrawRoundedRect(tipR, 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(tipTime, D2D1::RectF(tx + 8, ty + 4,  tx + tw - 8, ty + 20), fmtSmall_, theme_.textMuted);
            DrawTextLine(tipVal,  D2D1::RectF(tx + 8, ty + 20, tx + tw - 8, ty + 38), fmtMono_,  strokeCol);
            DrawTextLine(tipDir,  D2D1::RectF(tx + 8, ty + 38, tx + tw - 8, ty + 56), fmtSmall_, theme_.textSecondary);
        }
    }
}

// ============================================================================
// SYSTEM HARDWARE TAB — MAIN OVERVIEW PAGE (CPU, GPU(s), Disk(s), Memory)
// ============================================================================
void AppUI::DrawSystemMainPage(float width, float height) {
    constexpr float kPad = 20.0f;
    float y = 72.0f;

    std::wstring cpuLoadStr = L"N/A";
    std::wstring memLoadStr = L"N/A";
    double maxTempC = -1.0;
    double pkgPowerW = -1.0;

    for (const auto& c : sysComps_) {
        if (c.type == SysCompType::CPU) {
            cpuLoadStr = c.utilSummary;
            if (c.current.hasPower) pkgPowerW = c.current.powerWatts;
        } else if (c.type == SysCompType::Memory) {
            memLoadStr = c.utilSummary;
        }
        if (c.current.hasTemp) {
            maxTempC = std::max(maxTempC, c.current.tempC);
        }
    }

    float kpiGap = 12.0f;
    float kpiW   = (width - kPad * 2.0f - kpiGap * 3.0f) / 4.0f;
    float kpiH   = 66.0f;

    struct KpiItem { std::wstring label; std::wstring value; D2D1_COLOR_F accent; };
    std::vector<KpiItem> kpis = {
        { L"Processor Load",    cpuLoadStr,                                  theme_.seriesTo },
        { L"Memory In Use",     memLoadStr,                                  theme_.seriesFro },
        { L"CPU Package Power", FormatPowerPlain(pkgPowerW, pkgPowerW >= 0), theme_.seriesPowerDel },
        { L"Peak Temperature",  FormatTempC(maxTempC, maxTempC >= 0, useFahrenheit_), theme_.seriesTemp }
    };

    for (size_t i = 0; i < kpis.size(); ++i) {
        float x = kPad + static_cast<float>(i) * (kpiW + kpiGap);
        D2D1_RECT_F card = D2D1::RectF(x, y, x + kpiW, y + kpiH);
        DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
        DrawTextLine(kpis[i].label, D2D1::RectF(x + 14, y + 10, x + kpiW - 14, y + 26), fmtSmall_, theme_.textSecondary);
        DrawTextLine(kpis[i].value, D2D1::RectF(x + 14, y + 28, x + kpiW - 14, y + 58), fmtKpi_, kpis[i].accent);
    }

    y += kpiH + 14.0f;

    DrawTextLine(L"System Hardware Performance (0.5s Live Sample)",
                 D2D1::RectF(kPad, y, width * 0.55f, y + 24.0f), fmtHeading_, theme_.textPrimary);
    DrawTextLine(L"Click any component for Task-Manager-level specs & live graphs",
                 D2D1::RectF(width * 0.50f, y, width - kPad, y + 24.0f), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    y += 32.0f;

    D2D1_RECT_F tableBox = D2D1::RectF(kPad, y, width - kPad, height - 16.0f);
    DrawRoundedRect(tableBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    float tw      = tableBox.right - tableBox.left;
    float colName = tableBox.left + 16.0f;
    float colType = tableBox.left + tw * 0.36f;
    float colUtil = tableBox.left + tw * 0.47f;
    float colData = tableBox.left + tw * 0.57f;
    float colPwr  = tableBox.left + tw * 0.78f;
    float colTemp = tableBox.left + tw * 0.89f;

    constexpr float kHdrH = 36.0f;
    D2D1_RECT_F hdrRect = D2D1::RectF(tableBox.left, tableBox.top, tableBox.right, tableBox.top + kHdrH);
    brush_->SetColor(theme_.border);
    rt_->DrawLine(D2D1::Point2F(hdrRect.left, hdrRect.bottom), D2D1::Point2F(hdrRect.right, hdrRect.bottom), brush_, 1.0f);

    DrawTextLine(L"COMPONENT",      D2D1::RectF(colName, hdrRect.top, colType - 8, hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"TYPE",           D2D1::RectF(colType, hdrRect.top, colUtil - 8, hdrRect.bottom), fmtSmall_, theme_.textMuted);
    DrawTextLine(L"UTILIZATION",    D2D1::RectF(colUtil, hdrRect.top, colData - 8, hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(L"DATA / USAGE",   D2D1::RectF(colData, hdrRect.top, colPwr - 8,  hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(L"POWER",          D2D1::RectF(colPwr,  hdrRect.top, colTemp - 8, hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(L"TEMP",           D2D1::RectF(colTemp, hdrRect.top, tableBox.right - 16, hdrRect.bottom), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    constexpr float kRowH = 54.0f;
    float listTop  = hdrRect.bottom;
    float listH    = std::max(0.0f, tableBox.bottom - listTop);
    float contentH = static_cast<float>(sysComps_.size()) * kRowH;
    sysMaxScrollY_ = std::max(0.0f, contentH - listH);
    sysScrollY_    = std::clamp(sysScrollY_, 0.0f, sysMaxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(tableBox.left + 1.0f, listTop + 1.0f, tableBox.right - 1.0f, tableBox.bottom - 1.0f),
                             D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    for (size_t i = 0; i < sysComps_.size(); ++i) {
        const auto& c = sysComps_[i];
        float ry = listTop + static_cast<float>(i) * kRowH - sysScrollY_;
        if (ry + kRowH < listTop || ry > tableBox.bottom) continue;

        D2D1_RECT_F rowRect = D2D1::RectF(tableBox.left + 1.0f, ry, tableBox.right - 1.0f, ry + kRowH);
        bool hover = mouseInside_ && PtInRectF(rowRect, mouseX_, mouseY_) &&
                     mouseY_ >= listTop && mouseY_ <= tableBox.bottom;

        if (hover) {
            brush_->SetColor(theme_.bgSurfaceHover);
            rt_->FillRectangle(rowRect, brush_);
        }

        brush_->SetColor(theme_.gridLine);
        rt_->DrawLine(D2D1::Point2F(rowRect.left + 12.0f, rowRect.bottom),
                      D2D1::Point2F(rowRect.right - 12.0f, rowRect.bottom), brush_, 1.0f);

        DrawTextLine(c.name, D2D1::RectF(colName, ry + 6.0f, colType - 8, ry + 28.0f),
                     fmtBold_, hover ? theme_.textAccent : theme_.textPrimary);
        DrawTextLine(c.shortSubtitle, D2D1::RectF(colName, ry + 28.0f, colType - 8, ry + 48.0f),
                     fmtSmall_, theme_.textMuted);

        D2D1_RECT_F typePill = D2D1::RectF(colType, ry + 15.0f, std::min(colUtil - 10.0f, colType + 88.0f), ry + kRowH - 15.0f);
        DrawRoundedRect(typePill, 11.0f, theme_.bgPillIdle, theme_.border, 1.0f);
        DrawTextLine(SysCompTypeToString(c.type), typePill, fmtSmall_, theme_.textSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);

        DrawTextLine(c.utilSummary, D2D1::RectF(colUtil, ry, colData - 8, ry + kRowH),
                     fmtMono_, c.current.hasUtil ? theme_.seriesTo : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        DrawTextLine(c.dataSummary, D2D1::RectF(colData, ry, colPwr - 8, ry + kRowH),
                     fmtMono_, theme_.seriesFro, DWRITE_TEXT_ALIGNMENT_TRAILING);

        DrawTextLine(c.powerSummary, D2D1::RectF(colPwr, ry, colTemp - 8, ry + kRowH),
                     fmtMono_, c.current.hasPower ? theme_.seriesPowerDel : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        DrawTextLine(FormatTempC(c.current.tempC, c.current.hasTemp, useFahrenheit_), D2D1::RectF(colTemp, ry, tableBox.right - 16, ry + kRowH),
                     fmtMono_, c.current.hasTemp ? theme_.seriesTemp : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

        D2D1_RECT_F hitR = D2D1::RectF(rowRect.left, std::max(rowRect.top, listTop),
                                       rowRect.right, std::min(rowRect.bottom, tableBox.bottom));
        if (hitR.bottom > hitR.top) {
            hitButtons_.push_back({hitR, kActOpenSysComp, c.id});
        }
    }

    rt_->PopAxisAlignedClip();
}

// ============================================================================
// SYSTEM HARDWARE TAB — DETAIL VIEW (SPECS + LIVE GRAPHS)
// ============================================================================
void AppUI::DrawSystemDetailPage(float width, float height) {
    constexpr float kPad = 20.0f;
    float y = 70.0f;

    D2D1_RECT_F backBtn = D2D1::RectF(kPad, y, kPad + 206.0f, y + 34.0f);
    bool hoverBack = mouseInside_ && PtInRectF(backBtn, mouseX_, mouseY_);
    DrawRoundedRect(backBtn, 8.0f, hoverBack ? theme_.bgSurfaceHover : theme_.bgSurface, theme_.borderStrong, 1.0f);
    DrawTextLine(L"<- Back to System Hardware", backBtn, fmtBold_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({backBtn, kActBackToSysMain, L""});

    const SysCompInfo* comp = FindSelectedSysComp();
    if (!comp) {
        DrawTextLine(L"Selected hardware component is no longer present.",
                     D2D1::RectF(kPad, y + 60, width - kPad, y + 100), fmtHeading_, theme_.textSecondary);
        return;
    }

    float viewTop = 112.0f;
    float viewH   = std::max(120.0f, height - viewTop);

    // Find currently clicked on-demand stat track (if any)
    const MetricTrack* activeTrack = nullptr;
    if (!activeStatGraphKey_.empty()) {
        for (const auto& mt : comp->metricTracks) {
            if (mt.key == activeStatGraphKey_) { activeTrack = &mt; break; }
        }
    }

    float hdrH = 68.0f;
    int cols   = (width >= 1080.0f) ? 4 : 3;
    int rows   = std::max(1, static_cast<int>((comp->details.size() + cols - 1) / cols));
    float specRowH = 30.0f;
    float specBoxH = 34.0f + static_cast<float>(rows) * specRowH + 8.0f;
    float customGraphH = activeTrack ? 220.0f : 0.0f;
    float essHalfH = 215.0f;
    float gap = 12.0f;
    float totalH = hdrH + gap + specBoxH + gap + (customGraphH > 0 ? customGraphH + gap : 0.0f) +
                   essHalfH * 2.0f + gap + 24.0f;

    detailMaxScrollY_ = std::max(0.0f, totalH - viewH);
    detailScrollY_    = std::clamp(detailScrollY_, 0.0f, detailMaxScrollY_);

    rt_->PushAxisAlignedClip(D2D1::RectF(0, viewTop, width, height), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    y = viewTop + 4.0f - detailScrollY_;

    // 1. Header + Live Readouts Card
    D2D1_RECT_F hdrCard = D2D1::RectF(kPad, y, width - kPad, y + hdrH);
    DrawRoundedRect(hdrCard, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(comp->name, D2D1::RectF(hdrCard.left + 16, hdrCard.top + 8, hdrCard.right - 390, hdrCard.top + 34),
                 fmtTitle_, theme_.textPrimary);
    DrawTextLine(std::wstring(SysCompTypeToString(comp->type)) + L"  |  " + comp->shortSubtitle,
                 D2D1::RectF(hdrCard.left + 16, hdrCard.top + 36, hdrCard.right - 390, hdrCard.top + 58),
                 fmtBody_, theme_.textSecondary);

    float rx = hdrCard.right - 380.0f;
    DrawTextLine(L"UTIL",  D2D1::RectF(rx,       hdrCard.top + 10, rx + 85,  hdrCard.top + 26), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(comp->utilSummary,  D2D1::RectF(rx, hdrCard.top + 28, rx + 85, hdrCard.top + 54), fmtBold_, theme_.seriesTo, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(L"POWER", D2D1::RectF(rx + 95,  hdrCard.top + 10, rx + 185, hdrCard.top + 26), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(comp->powerSummary, D2D1::RectF(rx + 95, hdrCard.top + 28, rx + 185, hdrCard.top + 54), fmtBold_,
                 comp->current.hasPower ? theme_.seriesPowerDel : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(L"TEMP",  D2D1::RectF(rx + 195, hdrCard.top + 10, rx + 275, hdrCard.top + 26), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    DrawTextLine(FormatTempC(comp->current.tempC, comp->current.hasTemp, useFahrenheit_), D2D1::RectF(rx + 195, hdrCard.top + 28, rx + 275, hdrCard.top + 54), fmtBold_,
                 comp->current.hasTemp ? theme_.seriesTemp : theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);

    DrawTextLine(L"RATE",  D2D1::RectF(rx + 285, hdrCard.top + 10, rx + 364, hdrCard.top + 26), fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    wchar_t rateStr[16];
    swprintf_s(rateStr, L"%.1fs", static_cast<double>(sampleIntervalMs_) / 1000.0);
    DrawTextLine(rateStr,  D2D1::RectF(rx + 285, hdrCard.top + 28, rx + 364, hdrCard.top + 54), fmtBold_, theme_.statusActive, DWRITE_TEXT_ALIGNMENT_TRAILING);

    y += hdrH + gap;

    // 2. Developer Hardware & Driver Specs Grid (Every live numeric stat is clickable!)
    D2D1_RECT_F specBox = D2D1::RectF(kPad, y, width - kPad, y + specBoxH);
    DrawRoundedRect(specBox, 10.0f, theme_.bgSurface, theme_.border, 1.0f);

    DrawTextLine(L"Hardware & Driver Specifications  —  click any highlighted stat to open its live graph",
                 D2D1::RectF(specBox.left + 14, specBox.top + 6, specBox.right - 14, specBox.top + 28),
                 fmtSmall_, theme_.textMuted);

    float cellW = (specBox.right - specBox.left - 24.0f) / static_cast<float>(cols);
    for (size_t i = 0; i < comp->details.size(); ++i) {
        const auto& st = comp->details[i];
        int r = static_cast<int>(i) / cols;
        int c = static_cast<int>(i) % cols;
        float cx = specBox.left + 12.0f + static_cast<float>(c) * cellW;
        float cy = specBox.top + 30.0f + static_cast<float>(r) * specRowH;
        D2D1_RECT_F cellR = D2D1::RectF(cx, cy + 2.0f, cx + cellW - 8.0f, cy + specRowH - 2.0f);

        bool clickable = !st.metricKey.empty();
        bool selected  = clickable && (activeStatGraphKey_ == st.metricKey);
        bool hover     = clickable && !menuOpen_ && mouseInside_ && PtInRectF(cellR, mouseX_, mouseY_) && mouseY_ >= viewTop;

        if (clickable) {
            DrawRoundedRect(cellR, 6.0f,
                            selected ? theme_.bgSurfaceHover : (hover ? theme_.bgSurfaceHover : theme_.bgPillIdle),
                            selected ? theme_.bgPillActive : theme_.border, selected ? 1.5f : 1.0f);
            if (cellR.bottom > viewTop && cellR.top < height) {
                hitButtons_.push_back({cellR, kActToggleStatGraph, st.metricKey});
            }
        }

        DrawTextLine(st.label + L":",
                     D2D1::RectF(cellR.left + 6.0f, cellR.top, cellR.left + (cellW - 14.0f) * 0.48f, cellR.bottom),
                     fmtSmall_, clickable ? (selected ? theme_.textAccent : theme_.textSecondary) : theme_.textMuted);
        DrawTextLine(st.value,
                     D2D1::RectF(cellR.left + (cellW - 14.0f) * 0.48f, cellR.top, cellR.right - 6.0f, cellR.bottom),
                     fmtMono_, clickable ? theme_.textAccent : theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    y += specBoxH + gap;

    // 3. On-Demand Clicked Stat Graph (ONLY rendered when user clicks a stat!)
    if (activeTrack) {
        DrawMetricTrackGraph(D2D1::RectF(kPad, y, width - kPad, y + customGraphH), *activeTrack);
        y += customGraphH + gap;
    }

    // 4. Essential Always-Open Graphs (clean, uncluttered)
    float fullW = width - kPad * 2.0f;
    float halfW = (fullW - gap) * 0.5f;

    D2D1_RECT_F topFull  = D2D1::RectF(kPad, y, width - kPad, y + essHalfH);
    D2D1_RECT_F topLeft  = D2D1::RectF(kPad, y, kPad + halfW, y + essHalfH);
    D2D1_RECT_F topRight = D2D1::RectF(kPad + halfW + gap, y, width - kPad, y + essHalfH);
    D2D1_RECT_F botLeft  = D2D1::RectF(kPad, y + essHalfH + gap, kPad + halfW, y + essHalfH * 2.0f + gap);
    D2D1_RECT_F botRight = D2D1::RectF(kPad + halfW + gap, y + essHalfH + gap, width - kPad, y + essHalfH * 2.0f + gap);

    if (comp->type == SysCompType::CPU) {
        DrawSysUtilGraph(topFull, *comp);
        DrawSysPowerGraph(botLeft, *comp);
        DrawSysTempGraph(botRight, *comp);
    } else {
        DrawSysUtilGraph(topLeft, *comp);
        DrawSysDataGraph(topRight, *comp);
        DrawSysPowerGraph(botLeft, *comp);
        DrawSysTempGraph(botRight, *comp);
    }

    rt_->PopAxisAlignedClip();
}

void AppUI::DrawMetricTrackGraph(const D2D1_RECT_F& card, const MetricTrack& track) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.bgPillActive, 1.5f);

    std::wstring latestStr = (!track.values.empty())
        ? FormatMetricValue(track.values.back(), track.unit, track.valid.back(), useBitsPerSec_, useFahrenheit_)
        : L"N/A";

    DrawTextLine(track.label + L" vs Time   [" + latestStr + L"]",
                 D2D1::RectF(card.left + 14, card.top + 8, card.right - 96, card.top + 32),
                 fmtHeading_, theme_.textAccent);

    // Close [X] button for the on-demand graph
    D2D1_RECT_F closeBtn = D2D1::RectF(card.right - 84.0f, card.top + 8.0f, card.right - 12.0f, card.top + 30.0f);
    bool hovClose = !menuOpen_ && mouseInside_ && PtInRectF(closeBtn, mouseX_, mouseY_);
    DrawRoundedRect(closeBtn, 6.0f, hovClose ? theme_.bgSurfaceHover : theme_.bgPillIdle, theme_.border, 1.0f);
    DrawTextLine(L"Close [X]", closeBtn, fmtSmall_, theme_.textPrimary, DWRITE_TEXT_ALIGNMENT_CENTER);
    hitButtons_.push_back({closeBtn, kActCloseStatGraph, L""});

    D2D1_RECT_F plot = D2D1::RectF(card.left + 76.0f, card.top + 38.0f, card.right - 16.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyValid = false;
    double maxVal = 0.0;
    for (size_t i = 0; i < track.values.size(); ++i) {
        if (track.valid[i]) {
            anyValid = true;
            maxVal = std::max(maxVal, track.values[i]);
        }
    }
    if (!anyValid) {
        DrawTextLine(L"N/A — Sensor / Counter Not Available on This Hardware",
                     plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = 100.0;
    if (track.unit == MetricUnit::Percent)          yMax = 100.0;
    else if (track.unit == MetricUnit::TempC)       yMax = NiceUpperBound(std::max(maxVal + 15.0, 60.0), 60.0);
    else if (track.unit == MetricUnit::BytesPerSec) yMax = NiceUpperBound(maxVal * 1.15, 1024.0);
    else if (track.unit == MetricUnit::BytesSize)   yMax = NiceUpperBound(maxVal * 1.15, 1024.0 * 1024.0 * 64.0);
    else if (track.unit == MetricUnit::GHz)         yMax = NiceUpperBound(std::max(maxVal * 1.15, 4.0), 4.0);
    else if (track.unit == MetricUnit::Volts)       yMax = NiceUpperBound(std::max(maxVal * 1.15, 5.0), 5.0);
    else                                            yMax = NiceUpperBound(maxVal * 1.25, 10.0);

    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(FormatMetricValue(yMax * frac, track.unit, true, useBitsPerSec_, useFahrenheit_),
                     D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-45s", L"-30s", L"-15s", L"Now" };
    for (int i = 0; i < 5; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 4) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 24.0f, plot.bottom + 2.0f, gx + 24.0f, card.bottom - 2.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = track.values.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        return plot.bottom - static_cast<float>(std::clamp(v / yMax, 0.0, 1.0)) * plotH;
    };

    D2D1_COLOR_F strokeCol = theme_.seriesTo;
    D2D1_COLOR_F fillCol   = theme_.seriesToFill;
    if (track.unit == MetricUnit::TempC)      { strokeCol = theme_.seriesTemp;     fillCol = theme_.seriesTempFill; }
    else if (track.unit == MetricUnit::Watts) { strokeCol = theme_.seriesPowerDel; fillCol = theme_.seriesPowerDelFill; }
    else if (track.unit == MetricUnit::BytesSize || track.unit == MetricUnit::CountPerSec) {
        strokeCol = theme_.seriesFro; fillCol = theme_.seriesFroFill;
    }

    if (n >= 2) {
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&areaGeo)) && SUCCEEDED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            ID2D1GeometrySink* areaSink = nullptr;
            ID2D1GeometrySink* lineSink = nullptr;
            areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);
            bool inSeg = false;
            float lastX = 0.0f;
            for (size_t i = 0; i < n; ++i) {
                float px = xForIndex(i), py = yForVal(track.values[i]);
                if (track.valid[i]) {
                    if (!inSeg) {
                        areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                        inSeg = true;
                    } else {
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->AddLine(D2D1::Point2F(px, py));
                    }
                    lastX = px;
                } else if (inSeg) {
                    areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                    areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                    inSeg = false;
                }
            }
            if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            areaSink->Close(); lineSink->Close();
            SafeRelease(areaSink); SafeRelease(lineSink);
            brush_->SetColor(fillCol);   rt_->FillGeometry(areaGeo, brush_);
            brush_->SetColor(strokeCol); rt_->DrawGeometry(lineGeo, brush_, 2.2f);
        }
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    }

    if (!menuOpen_ && mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            float cx = xForIndex(idx);
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);
            if (track.valid[idx]) {
                brush_->SetColor(strokeCol);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(track.values[idx])), 4.0f, 4.0f), brush_);
            }
            std::wstring valStr = FormatMetricValue(track.values[idx], track.unit, track.valid[idx], useBitsPerSec_, useFahrenheit_);
            float tw = 160.0f, th = 42.0f;
            float tx = (cx + tw + 12.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
            float ty = plot.top + 6.0f;
            DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(FormatSecondsAgo(n, idx), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
            DrawTextLine(valStr, D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, strokeCol);
        }
    }
}

void AppUI::DrawSysUtilGraph(const D2D1_RECT_F& card, const SysCompInfo& comp) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(comp.utilTitle.empty() ? L"Utilization vs Time (%)" : comp.utilTitle,
                 D2D1::RectF(card.left + 14, card.top + 8, card.right - 200, card.top + 30),
                 fmtHeading_, theme_.textPrimary);

    // Legend
    float lx = card.right - 200.0f;
    brush_->SetColor(theme_.seriesTo);
    rt_->FillRectangle(D2D1::RectF(lx, card.top + 15, lx + 10, card.top + 23), brush_);
    DrawTextLine(comp.utilSeries1Name.empty() ? L"Primary" : comp.utilSeries1Name,
                 D2D1::RectF(lx + 14, card.top + 8, lx + 98, card.top + 30), fmtSmall_, theme_.textSecondary);

    if (!comp.utilSeries2Name.empty()) {
        brush_->SetColor(theme_.seriesFro);
        rt_->FillRectangle(D2D1::RectF(lx + 102, card.top + 15, lx + 112, card.top + 23), brush_);
        DrawTextLine(comp.utilSeries2Name, D2D1::RectF(lx + 116, card.top + 8, card.right - 8, card.top + 30),
                     fmtSmall_, theme_.textSecondary);
    }

    D2D1_RECT_F plot = D2D1::RectF(card.left + 54.0f, card.top + 36.0f, card.right - 16.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        wchar_t lbl[16];
        swprintf_s(lbl, L"%d%%", i * 25);
        DrawTextLine(lbl, D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-30s", L"Now" };
    for (int i = 0; i < 3; ++i) {
        float frac = static_cast<float>(i) / 2.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 2) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 24.0f, plot.bottom + 2.0f, gx + 24.0f, card.bottom - 2.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = comp.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        return plot.bottom - static_cast<float>(std::clamp(v / 100.0, 0.0, 1.0)) * plotH;
    };

    auto drawLine = [&](bool secondary, const D2D1_COLOR_F& strokeCol, const D2D1_COLOR_F& fillCol) {
        if (n < 2) return;
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (FAILED(d2dFactory_->CreatePathGeometry(&areaGeo)) || FAILED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            SafeRelease(areaGeo); SafeRelease(lineGeo); return;
        }
        ID2D1GeometrySink* areaSink = nullptr;
        ID2D1GeometrySink* lineSink = nullptr;
        areaGeo->Open(&areaSink);
        lineGeo->Open(&lineSink);

        bool inSeg = false;
        float lastX = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const auto& s = comp.history[i];
            bool valid = secondary ? s.hasUtil2 : s.hasUtil;
            double val = secondary ? s.util2Pct : s.utilPct;
            float px = xForIndex(i);
            float py = yForVal(val);
            if (valid) {
                if (!inSeg) {
                    areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                    inSeg = true;
                } else {
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->AddLine(D2D1::Point2F(px, py));
                }
                lastX = px;
            } else if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                inSeg = false;
            }
        }
        if (inSeg) {
            areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
            areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        areaSink->Close(); lineSink->Close();
        SafeRelease(areaSink); SafeRelease(lineSink);
        brush_->SetColor(fillCol);   rt_->FillGeometry(areaGeo, brush_);
        brush_->SetColor(strokeCol); rt_->DrawGeometry(lineGeo, brush_, 2.0f);
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    };

    drawLine(false, theme_.seriesTo,  theme_.seriesToFill);
    drawLine(true,  theme_.seriesFro, theme_.seriesFroFill);

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = comp.history[idx];
            float cx = xForIndex(idx);
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);
            if (s.hasUtil) {
                brush_->SetColor(theme_.seriesTo);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.utilPct)), 3.5f, 3.5f), brush_);
            }
            float tw = 148.0f, th = s.hasUtil2 ? 58.0f : 42.0f;
            float tx = (cx + tw + 12.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
            float ty = plot.top + 6.0f;
            DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(FormatSecondsAgo(n, idx), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
            DrawTextLine((comp.utilSeries1Name.empty() ? L"Util: " : comp.utilSeries1Name + L": ") + FormatPercent(s.utilPct, s.hasUtil),
                         D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTo);
            if (s.hasUtil2) {
                DrawTextLine(comp.utilSeries2Name + L": " + FormatPercent(s.util2Pct, s.hasUtil2),
                             D2D1::RectF(tx + 8, ty + 36, tx + tw - 8, ty + 54), fmtMono_, theme_.seriesFro);
            }
        }
    }
}

void AppUI::DrawSysDataGraph(const D2D1_RECT_F& card, const SysCompInfo& comp) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(comp.dataTitle.empty() ? L"Data Throughput vs Time" : comp.dataTitle,
                 D2D1::RectF(card.left + 14, card.top + 8, card.right - 190, card.top + 30),
                 fmtHeading_, theme_.textPrimary);

    float lx = card.right - 190.0f;
    brush_->SetColor(theme_.seriesTo);
    rt_->FillRectangle(D2D1::RectF(lx, card.top + 15, lx + 10, card.top + 23), brush_);
    DrawTextLine(comp.dataSeries1Name.empty() ? L"To" : comp.dataSeries1Name,
                 D2D1::RectF(lx + 14, card.top + 8, lx + 94, card.top + 30), fmtSmall_, theme_.textSecondary);

    brush_->SetColor(theme_.seriesFro);
    rt_->FillRectangle(D2D1::RectF(lx + 96, card.top + 15, lx + 106, card.top + 23), brush_);
    DrawTextLine(comp.dataSeries2Name.empty() ? L"Fro" : comp.dataSeries2Name,
                 D2D1::RectF(lx + 110, card.top + 8, card.right - 8, card.top + 30), fmtSmall_, theme_.textSecondary);

    D2D1_RECT_F plot = D2D1::RectF(card.left + 72.0f, card.top + 36.0f, card.right - 16.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyData = false;
    double maxVal = 0.0;
    for (const auto& s : comp.history) {
        if (s.hasDataTo)  { anyData = true; maxVal = std::max(maxVal, s.dataToVal); }
        if (s.hasDataFro) { anyData = true; maxVal = std::max(maxVal, s.dataFroVal); }
    }
    if (!anyData) {
        DrawTextLine(L"N/A — No Data Telemetry", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = NiceUpperBound(maxVal * 1.15, comp.dataIsBytesNotRate ? (1024.0 * 1024.0 * 128.0) : 1024.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    auto fmtVal = [&](double v, bool avail) {
        return comp.dataIsBytesNotRate ? FormatBytesSize(v, avail) : FormatBytesPerSec(v, avail, useBitsPerSec_);
    };

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(fmtVal(yMax * frac, true),
                     D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-30s", L"Now" };
    for (int i = 0; i < 3; ++i) {
        float frac = static_cast<float>(i) / 2.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 2) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 24.0f, plot.bottom + 2.0f, gx + 24.0f, card.bottom - 2.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = comp.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        return plot.bottom - static_cast<float>(std::clamp(v / yMax, 0.0, 1.0)) * plotH;
    };

    auto drawLine = [&](bool isTo, const D2D1_COLOR_F& strokeCol, const D2D1_COLOR_F& fillCol) {
        if (n < 2) return;
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (FAILED(d2dFactory_->CreatePathGeometry(&areaGeo)) || FAILED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            SafeRelease(areaGeo); SafeRelease(lineGeo); return;
        }
        ID2D1GeometrySink* areaSink = nullptr;
        ID2D1GeometrySink* lineSink = nullptr;
        areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);

        bool inSeg = false;
        float lastX = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            const auto& s = comp.history[i];
            bool valid = isTo ? s.hasDataTo : s.hasDataFro;
            double val = isTo ? s.dataToVal : s.dataFroVal;
            float px = xForIndex(i);
            float py = yForVal(val);
            if (valid) {
                if (!inSeg) {
                    areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                    inSeg = true;
                } else {
                    areaSink->AddLine(D2D1::Point2F(px, py));
                    lineSink->AddLine(D2D1::Point2F(px, py));
                }
                lastX = px;
            } else if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                inSeg = false;
            }
        }
        if (inSeg) {
            areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
            areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
            lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
        }
        areaSink->Close(); lineSink->Close();
        SafeRelease(areaSink); SafeRelease(lineSink);
        brush_->SetColor(fillCol);   rt_->FillGeometry(areaGeo, brush_);
        brush_->SetColor(strokeCol); rt_->DrawGeometry(lineGeo, brush_, 2.0f);
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    };

    drawLine(true,  theme_.seriesTo,  theme_.seriesToFill);
    drawLine(false, theme_.seriesFro, theme_.seriesFroFill);

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = comp.history[idx];
            float cx = xForIndex(idx);
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);

            float tw = 166.0f, th = 58.0f;
            float tx = (cx + tw + 12.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
            float ty = plot.top + 6.0f;
            DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(FormatSecondsAgo(n, idx), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
            DrawTextLine(comp.dataSeries1Name + L": " + fmtVal(s.dataToVal, s.hasDataTo),
                         D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTo);
            DrawTextLine(comp.dataSeries2Name + L": " + fmtVal(s.dataFroVal, s.hasDataFro),
                         D2D1::RectF(tx + 8, ty + 36, tx + tw - 8, ty + 54), fmtMono_, theme_.seriesFro);
        }
    }
}

void AppUI::DrawSysPowerGraph(const D2D1_RECT_F& card, const SysCompInfo& comp) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(L"Power vs Time (W)", D2D1::RectF(card.left + 14, card.top + 8, card.left + 210, card.top + 30),
                 fmtHeading_, theme_.textPrimary);
    if (!comp.powerNote.empty()) {
        DrawTextLine(comp.powerNote, D2D1::RectF(card.left + 180, card.top + 9, card.right - 14, card.top + 30),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    D2D1_RECT_F plot = D2D1::RectF(card.left + 64.0f, card.top + 36.0f, card.right - 16.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyPwr = false;
    double maxW = 0.0;
    for (const auto& s : comp.history) {
        if (s.hasPower) { anyPwr = true; maxW = std::max(maxW, s.powerWatts); }
    }
    if (!anyPwr) {
        DrawTextLine(L"N/A — Power Sensor Not Exposed", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = NiceUpperBound(maxW * 1.25, 1.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        DrawTextLine(FormatPowerPlain(yMax * frac, true),
                     D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-30s", L"Now" };
    for (int i = 0; i < 3; ++i) {
        float frac = static_cast<float>(i) / 2.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 2) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 24.0f, plot.bottom + 2.0f, gx + 24.0f, card.bottom - 2.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = comp.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        return plot.bottom - static_cast<float>(std::clamp(v / yMax, 0.0, 1.0)) * plotH;
    };

    if (n >= 2) {
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&areaGeo)) && SUCCEEDED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            ID2D1GeometrySink* areaSink = nullptr;
            ID2D1GeometrySink* lineSink = nullptr;
            areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);
            bool inSeg = false;
            float lastX = 0.0f;
            for (size_t i = 0; i < n; ++i) {
                const auto& s = comp.history[i];
                float px = xForIndex(i), py = yForVal(s.powerWatts);
                if (s.hasPower) {
                    if (!inSeg) {
                        areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                        inSeg = true;
                    } else {
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->AddLine(D2D1::Point2F(px, py));
                    }
                    lastX = px;
                } else if (inSeg) {
                    areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                    areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                    inSeg = false;
                }
            }
            if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            areaSink->Close(); lineSink->Close();
            SafeRelease(areaSink); SafeRelease(lineSink);
            brush_->SetColor(theme_.seriesPowerDelFill); rt_->FillGeometry(areaGeo, brush_);
            brush_->SetColor(theme_.seriesPowerDel);     rt_->DrawGeometry(lineGeo, brush_, 2.0f);
        }
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    }

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = comp.history[idx];
            float cx = xForIndex(idx);
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);
            if (s.hasPower) {
                brush_->SetColor(theme_.seriesPowerDel);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.powerWatts)), 3.5f, 3.5f), brush_);
            }
            float tw = 128.0f, th = 42.0f;
            float tx = (cx + tw + 12.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
            float ty = plot.top + 6.0f;
            DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(FormatSecondsAgo(n, idx), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
            DrawTextLine(FormatPowerPlain(s.powerWatts, s.hasPower), D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesPowerDel);
        }
    }
}

void AppUI::DrawSysTempGraph(const D2D1_RECT_F& card, const SysCompInfo& comp) {
    DrawRoundedRect(card, 10.0f, theme_.bgSurface, theme_.border, 1.0f);
    DrawTextLine(useFahrenheit_ ? L"Temperature vs Time (\u00B0F)" : L"Temperature vs Time (\u00B0C)",
                 D2D1::RectF(card.left + 14, card.top + 8, card.left + 240, card.top + 30),
                 fmtHeading_, theme_.textPrimary);
    if (!comp.tempNote.empty()) {
        DrawTextLine(comp.tempNote, D2D1::RectF(card.left + 210, card.top + 9, card.right - 14, card.top + 30),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    D2D1_RECT_F plot = D2D1::RectF(card.left + 58.0f, card.top + 36.0f, card.right - 16.0f, card.bottom - 24.0f);
    DrawRoundedRect(plot, 6.0f, theme_.bgChart, theme_.gridLine, 1.0f);

    bool anyTemp = false;
    double maxT = 0.0;
    for (const auto& s : comp.history) {
        if (s.hasTemp) { anyTemp = true; maxT = std::max(maxT, s.tempC); }
    }
    if (!anyTemp) {
        DrawTextLine(L"N/A — Thermal Sensor Not Exposed", plot, fmtBody_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_CENTER);
        return;
    }

    double yMax = NiceUpperBound(std::max(maxT + 15.0, 60.0), 60.0);
    float plotW = plot.right - plot.left;
    float plotH = plot.bottom - plot.top;

    for (int i = 0; i <= 4; ++i) {
        float frac = static_cast<float>(i) / 4.0f;
        float gy = plot.bottom - frac * plotH;
        if (i > 0 && i < 4) {
            brush_->SetColor(theme_.gridLine);
            rt_->DrawLine(D2D1::Point2F(plot.left, gy), D2D1::Point2F(plot.right, gy), brush_, 1.0f);
        }
        double tickC = yMax * frac;
        double tickDisp = useFahrenheit_ ? (tickC * 9.0 / 5.0 + 32.0) : tickC;
        wchar_t lbl[24];
        swprintf_s(lbl, useFahrenheit_ ? L"%.0f\u00B0F" : L"%.0f\u00B0C", tickDisp);
        DrawTextLine(lbl, D2D1::RectF(card.left + 4.0f, gy - 8.0f, plot.left - 6.0f, gy + 8.0f),
                     fmtSmall_, theme_.textMuted, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }

    const wchar_t* xLabels[] = { L"-60s", L"-30s", L"Now" };
    for (int i = 0; i < 3; ++i) {
        float frac = static_cast<float>(i) / 2.0f;
        float gx = plot.left + frac * plotW;
        DWRITE_TEXT_ALIGNMENT al = (i == 0) ? DWRITE_TEXT_ALIGNMENT_LEADING :
                                   (i == 2) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_CENTER;
        DrawTextLine(xLabels[i], D2D1::RectF(gx - 24.0f, plot.bottom + 2.0f, gx + 24.0f, card.bottom - 2.0f),
                     fmtSmall_, theme_.textMuted, al);
    }

    size_t n = comp.history.size();
    auto xForIndex = [&](size_t idx) -> float {
        size_t offset = kMaxHistorySamples - n + idx;
        return plot.left + (static_cast<float>(offset) / static_cast<float>(kMaxHistorySamples - 1)) * plotW;
    };
    auto yForVal = [&](double v) -> float {
        return plot.bottom - static_cast<float>(std::clamp(v / yMax, 0.0, 1.0)) * plotH;
    };

    if (n >= 2) {
        ID2D1PathGeometry* areaGeo = nullptr;
        ID2D1PathGeometry* lineGeo = nullptr;
        if (SUCCEEDED(d2dFactory_->CreatePathGeometry(&areaGeo)) && SUCCEEDED(d2dFactory_->CreatePathGeometry(&lineGeo))) {
            ID2D1GeometrySink* areaSink = nullptr;
            ID2D1GeometrySink* lineSink = nullptr;
            areaGeo->Open(&areaSink); lineGeo->Open(&lineSink);
            bool inSeg = false;
            float lastX = 0.0f;
            for (size_t i = 0; i < n; ++i) {
                const auto& s = comp.history[i];
                float px = xForIndex(i), py = yForVal(s.tempC);
                if (s.hasTemp) {
                    if (!inSeg) {
                        areaSink->BeginFigure(D2D1::Point2F(px, plot.bottom), D2D1_FIGURE_BEGIN_FILLED);
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->BeginFigure(D2D1::Point2F(px, py), D2D1_FIGURE_BEGIN_HOLLOW);
                        inSeg = true;
                    } else {
                        areaSink->AddLine(D2D1::Point2F(px, py));
                        lineSink->AddLine(D2D1::Point2F(px, py));
                    }
                    lastX = px;
                } else if (inSeg) {
                    areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                    areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
                    inSeg = false;
                }
            }
            if (inSeg) {
                areaSink->AddLine(D2D1::Point2F(lastX, plot.bottom));
                areaSink->EndFigure(D2D1_FIGURE_END_CLOSED);
                lineSink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            areaSink->Close(); lineSink->Close();
            SafeRelease(areaSink); SafeRelease(lineSink);
            brush_->SetColor(theme_.seriesTempFill); rt_->FillGeometry(areaGeo, brush_);
            brush_->SetColor(theme_.seriesTemp);     rt_->DrawGeometry(lineGeo, brush_, 2.0f);
        }
        SafeRelease(areaGeo); SafeRelease(lineGeo);
    }

    if (mouseInside_ && PtInRectF(plot, mouseX_, mouseY_) && n > 0) {
        float rel = std::clamp((mouseX_ - plot.left) / plotW, 0.0f, 1.0f);
        int slot  = static_cast<int>(std::round(rel * static_cast<float>(kMaxHistorySamples - 1)));
        int startSlot = static_cast<int>(kMaxHistorySamples - n);
        if (slot >= startSlot && slot < static_cast<int>(kMaxHistorySamples)) {
            size_t idx = static_cast<size_t>(slot - startSlot);
            const auto& s = comp.history[idx];
            float cx = xForIndex(idx);
            brush_->SetColor(theme_.borderStrong);
            rt_->DrawLine(D2D1::Point2F(cx, plot.top), D2D1::Point2F(cx, plot.bottom), brush_, 1.0f);
            if (s.hasTemp) {
                brush_->SetColor(theme_.seriesTemp);
                rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, yForVal(s.tempC)), 3.5f, 3.5f), brush_);
            }
            float tw = 128.0f, th = 42.0f;
            float tx = (cx + tw + 12.0f < plot.right) ? (cx + 8.0f) : (cx - tw - 8.0f);
            float ty = plot.top + 6.0f;
            DrawRoundedRect(D2D1::RectF(tx, ty, tx + tw, ty + th), 6.0f, theme_.tooltipBg, theme_.tooltipBorder, 1.0f);
            DrawTextLine(FormatSecondsAgo(n, idx), D2D1::RectF(tx + 8, ty + 4, tx + tw - 8, ty + 18), fmtSmall_, theme_.textMuted);
            DrawTextLine(FormatTempC(s.tempC, s.hasTemp, useFahrenheit_), D2D1::RectF(tx + 8, ty + 18, tx + tw - 8, ty + 36), fmtMono_, theme_.seriesTemp);
        }
    }
}

} // namespace porttool
