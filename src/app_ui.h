#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <string>
#include <vector>

#include "port_types.h"
#include "ui_theme.h"
#include "audio_waveform.h"
#include "telemetry_logger.h"

namespace porttool {

struct HitButton {
    D2D1_RECT_F  rect{};
    int          actionId = 0;
    std::wstring payload;
};

class AppUI {
public:
    AppUI();
    ~AppUI();

    bool Initialize(HWND hwnd);
    void Shutdown();
    void AttachRecorder(TelemetryRecorder* recorder);

    void Resize(UINT width, UINT height);
    void UpdateData(std::vector<PortInfo> ports, std::vector<SysCompInfo> sysComps);
    void Render();

    // Input handlers
    void OnMouseMove(float dipX, float dipY);
    void OnMouseLeave();
    void OnLButtonDown(float dipX, float dipY);
    void OnMouseWheel(int delta);
    void OnKeyDown(WPARAM vk);

    bool     IsDarkMode() const { return isDark_; }
    void     SetDarkMode(bool dark);
    bool     NeedsFastRedraw() const;
    uint32_t GetSampleIntervalMs() const { return sampleIntervalMs_; }
    bool     GetMinimizeToTray() const { return minimizeToTray_; }
    void     OnHiddenToTray();

private:
    enum MainTab {
        kTabPorts = 0,
        kTabSystem,
        kTabHistory,
        kTabSettings
    };

    enum ActionId {
        kActNone = 0,
        kActToggleTheme,
        kActToggleMenu,
        kActCloseMenu,
        kActSwitchTabPorts,
        kActSwitchTabSystem,
        kActSwitchTabHistory,
        kActSwitchTabSettings,
        kActFilterAll,
        kActFilterUSB,
        kActFilterNet,
        kActFilterPower,
        kActFilterDisplay,
        kActFilterAudio,
        kActFilterSerial,
        kActBackToMain,
        kActOpenPort,
        kActBackToSysMain,
        kActOpenSysComp,
        // Settings actions
        kActSetThemeDark,
        kActSetThemeLight,
        kActSetRate500,
        kActSetRate1000,
        kActSetRate2000,
        kActSetTempC,
        kActSetTempF,
        kActSetDataBytes,
        kActSetDataBits,
        kActToggleShowUnused,
        kActToggleAudioWave,
        kActToggleStartWithWin,
        kActToggleMinimizeToTray,
        kActToggleCaptureLog,
        kActSetLogHrs1,
        kActSetLogHrs6,
        kActSetLogHrs12,
        kActSetLogHrs24,
        kActChooseLogFolder,
        // History & Logs actions
        kActHistRefresh,
        kActHistBrowseFile,
        kActHistLoadFile,
        kActHistSelectEntity,
        kActHistSelectMetric,
        // On-demand click-to-graph stat actions
        kActToggleStatGraph,
        kActCloseStatGraph
    };

    bool CreateDeviceResources();
    void DiscardDeviceResources();
    void ApplyWindowTheme();

    void DrawTopBar(float width);
    void DrawBurgerMenuOverlay(float width, float height);
    void DrawHistoryPage(float width, float height);
    void DrawHistoryTimelineChart(const D2D1_RECT_F& card, const std::vector<LogSeriesPoint>& pts, bool isDataMode);
    void DrawHistoryMetricChart(const D2D1_RECT_F& card, const LogEntitySeries::LogMetricSeries& ms);
    void DrawHistoryFlowBars(const D2D1_RECT_F& card);
    void DrawSettingsPage(float width, float height);
    void RefreshHistoryFileList();
    void LoadHistoryFile(const std::wstring& path);
    void SyncRecorderConfig();

    // Ports Tab
    void DrawMainPage(float width, float height);
    void DrawDetailPage(float width, float height);
    void DrawDataGraph(const D2D1_RECT_F& cardRect, const PortInfo& port);
    void DrawPowerGraph(const D2D1_RECT_F& cardRect, const PortInfo& port);
    void DrawAudioWaveformGraph(const D2D1_RECT_F& cardRect, const PortInfo& port);
    void SyncAudioWaveformTarget();

    // System Hardware Tab (CPU, GPU(s), Disk(s), Memory)
    void DrawSystemMainPage(float width, float height);
    void DrawSystemDetailPage(float width, float height);
    void DrawSysUtilGraph(const D2D1_RECT_F& cardRect, const SysCompInfo& comp);
    void DrawSysDataGraph(const D2D1_RECT_F& cardRect, const SysCompInfo& comp);
    void DrawSysPowerGraph(const D2D1_RECT_F& cardRect, const SysCompInfo& comp);
    void DrawSysTempGraph(const D2D1_RECT_F& cardRect, const SysCompInfo& comp);
    void DrawMetricTrackGraph(const D2D1_RECT_F& cardRect, const MetricTrack& track);

    void DrawRoundedRect(const D2D1_RECT_F& r, float radius, const D2D1_COLOR_F& fill, const D2D1_COLOR_F& stroke, float strokeWidth = 1.0f);
    void DrawTextLine(const std::wstring& text, const D2D1_RECT_F& r, IDWriteTextFormat* fmt, const D2D1_COLOR_F& color,
                      DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING);

    std::vector<const PortInfo*> GetFilteredPorts() const;
    const PortInfo*    FindSelectedPort() const;
    const SysCompInfo* FindSelectedSysComp() const;

    HWND hwnd_ = nullptr;

    ID2D1Factory*          d2dFactory_ = nullptr;
    ID2D1HwndRenderTarget* rt_         = nullptr;
    ID2D1SolidColorBrush*  brush_      = nullptr;

    IDWriteFactory*     dwFactory_  = nullptr;
    IDWriteTextFormat*  fmtTitle_   = nullptr;
    IDWriteTextFormat*  fmtHeading_ = nullptr;
    IDWriteTextFormat*  fmtBody_    = nullptr;
    IDWriteTextFormat*  fmtBold_    = nullptr;
    IDWriteTextFormat*  fmtSmall_   = nullptr;
    IDWriteTextFormat*  fmtMono_    = nullptr;
    IDWriteTextFormat*  fmtKpi_     = nullptr;

    bool         isDark_ = true;
    ThemePalette theme_{};

    // Navigation & View state
    MainTab      activeTab_      = kTabPorts;
    bool         menuOpen_       = false;
    bool         inDetailView_   = false;
    std::wstring selectedPortId_;
    int          categoryFilter_ = -1;
    float        scrollY_        = 0.0f;
    float        maxScrollY_     = 0.0f;

    bool         inSysDetailView_ = false;
    std::wstring selectedSysId_;
    float        sysScrollY_      = 0.0f;
    float        sysMaxScrollY_   = 0.0f;

    // On-demand click-to-graph state & detail page scrolling
    std::wstring activeStatGraphKey_;
    float        detailScrollY_    = 0.0f;
    float        detailMaxScrollY_ = 0.0f;

    // App-only Settings (never modifies Windows device properties)
    uint32_t     sampleIntervalMs_   = kSampleIntervalMs;
    bool         useFahrenheit_      = false;
    bool         useBitsPerSec_      = false;
    bool         showUnusedPorts_    = true;
    bool         enableAudioWave_    = true;
    bool         startWithWindows_   = false;
    bool         minimizeToTray_     = true;
    bool         captureLogEnabled_  = true;
    uint32_t     captureMaxHours_    = 24;
    std::wstring captureLogDir_;
    float        settingsScrollY_    = 0.0f;
    float        settingsMaxScrollY_ = 0.0f;

    // History & Logs tab state (independent from live recording!)
    TelemetryRecorder*        recorder_ = nullptr;
    std::vector<LogFileEntry> histFiles_;
    LoadedLogSession          histSession_{};
    bool                      histLoaded_ = false;
    int                       histSelectedEntity_ = -1; // -1 = Overview, >= 0 = index into histSession_.entities
    std::wstring              histSelectedMetricKey_;   // Non-empty => plot this extra metric in History right chart!
    float                     histFileScrollY_    = 0.0f;
    float                     histFileMaxScrollY_ = 0.0f;

    // Hover state
    float mouseX_ = -1.0f;
    float mouseY_ = -1.0f;
    bool  mouseInside_ = false;

    // Interactive hit-test regions rebuilt every frame
    std::vector<HitButton> hitButtons_;

    // Latest snapshots
    std::vector<PortInfo>    ports_;
    std::vector<SysCompInfo> sysComps_;
    AudioWaveformTap         audioTap_;
};

} // namespace porttool
