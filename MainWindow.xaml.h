#pragma once

#include "MainWindow.g.h"
#include "pch.h"

#include "EngineClient.h"
#include "MaterialColor.h"
#include "Models.h"
#include "TrayIcon.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <unordered_map>

#include <mmdeviceapi.h>
#include <endpointvolume.h>

namespace winrt::MyFinderBattery::implementation
{
    using namespace ::MyFinderBattery;

    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();

    private:
        void ConfigureWindow();
        void CreateTray();
        void StartTimers();
        void CreateInputSink();
        void StopInputSink();
        static LRESULT CALLBACK InputSinkProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
        void TickInputPolling();
        void PollKindDevices(std::wstring const& kind, uint64_t now);
        void PollHeadsets(uint64_t now);
        void PollChargingDevices(uint64_t now);
        void ApplyInputInactivity(Models::Snapshot& snapshot);
        bool InputKindActive(std::wstring const& kind, uint64_t now) const;
        void RefreshHeadsetAudioMeter(uint64_t now, bool force);
        bool HeadsetAudioActive(uint64_t now) const;
        bool IsHeadsetAudioEndpoint() const;
        void MarkManualRefresh();

        void OnTrayEvent(TrayEvent event, int iconId);
        void UpdateTrayIcons();
        void UpdateSystemBattery();
        void ConfigureFlyout();
        void ConfigureHoverFlyout();
        void UpdateHoverFlyoutContent();
        void ShowHoverFlyout(RECT const& iconRect);
        void HideHoverFlyout();
        void AnimateRootHeight(double from, double to, std::function<void()> completed);
        void StopNavigationAnimation();
        void TickNavigationHeight();
        HWND FindFlyoutPopupWindow();
        double MeasurePageHeight(Microsoft::UI::Xaml::FrameworkElement const& page);
        void UpdateSettingsScrollMaxHeight();
        void WarmSettingsLayout();
        void AnimateRootHeightElastic(double from, double to);
        bool AnimateFlyoutWindowHeight(double fromDip, double toDip);
        void SetDpiForDevice(std::wstring const& deviceId, int dpi);
        void ApplyDpiSlider();
        void HookDpiSlider();
        void UpdateDpiSliderVisuals();
        void UpdateDpiSliderFromPointer(double x);
        void StartDpiSliderSpring();
        void TickDpiSliderSpring();
        void StopDpiSliderSpring();
        void BeginDpiValueEdit();
        void CommitDpiValueEdit();
        void CancelDpiValueEdit();
        void FinishDpiValueEditOnDismiss();
        void UpdateDpiEditHint();
        bool TryParseDpiEditValue(std::wstring const& text, int& value) const;
        std::wstring DpiRangeText() const;
        void AnimateDpiValueChip(bool editing);
        void StartDpiChipSpring();
        void TickDpiChipSpring();
        void StopDpiChipSpring();
        void ScheduleDpiDeferredRefresh();
        void ShowPopup();
        void HidePopup();
        void TogglePopup();
        void ResizeToContent();
        void PositionNearTray();

        void ApplySnapshot(Models::Snapshot const& snapshot);
        void RebuildDeviceCards();
        void RebuildDeviceTiles(std::vector<Models::DeviceInfo> const& devices);
        Microsoft::UI::Xaml::Controls::Border CreateDeviceCapsule(Models::DeviceInfo const& device, bool compact);

        struct DeviceLiquidItem
        {
            std::wstring Id;
            bool Online{ true };
            Microsoft::UI::Xaml::Controls::Border Root{ nullptr };
            Microsoft::UI::Xaml::FrameworkElement CompactLayer{ nullptr };
            Microsoft::UI::Xaml::Controls::Grid FocusLayer{ nullptr };
            Microsoft::UI::Xaml::Controls::Border Wash{ nullptr };
            Microsoft::UI::Xaml::Media::RectangleGeometry FocusClip{ nullptr };
            double BaseX{ 0.0 }, BaseY{ 0.0 }, BaseW{ 0.0 }, BaseH{ 0.0 };
            double FocusX{ 0.0 }, FocusY{ 0.0 }, FocusW{ 0.0 }, FocusH{ 0.0 };
            // 当前帧几何与本次过渡的起点。切换聚焦时从 Cur 直接过渡到新的 Focus，
            // 不再先收起到基础布局，避免鼠标原地被另一台设备抢走。
            double CurX{ 0.0 }, CurY{ 0.0 }, CurW{ 0.0 }, CurH{ 0.0 };
            double StartX{ 0.0 }, StartY{ 0.0 }, StartW{ 0.0 }, StartH{ 0.0 };
        };

        Microsoft::UI::Xaml::Controls::Grid CreateFocusCardContent(Models::DeviceInfo const& device);
        void CreateDeviceItemVisual(Models::DeviceInfo const& device, int index,
            double capW, double capH, bool overlay,
            Microsoft::UI::Xaml::Controls::Canvas const& host);
        void AttachDeviceItemEvents(DeviceLiquidItem& item, int index, bool overlay);
        void CloseDeviceOverlay(bool restoreBase);
        void SetBaseDeviceLayerVisible(bool visible);
        void SwitchDeviceFocus(int index);
        int DeviceIndexAtScreen(POINT const& cursor);
        void SetDeviceStartFromCurrent();
        void ResetDeviceFocusSprings();
        void ApplyDeviceLiquid(double pos, double size, double radius);
        void UpdateDeviceFocusTargets();
        void RequestDeviceFocus(int index);
        void ExpandDeviceFocus(int index);
        void CollapseDeviceFocus();
        void StartDeviceFocusDriver();
        void TickDeviceFocus();
        void StopDeviceFocus(bool snapToBase);
        static double DeviceFocusHeight() { return 196.0; }
        void ShowDeviceDetail(std::wstring const& deviceId);
        void HideDeviceDetail();
        void RebuildDetailPage();
        void ObserveHistory(Models::Snapshot const& snapshot);
        void EvaluateNotifications(Models::Snapshot const& snapshot);
        std::wstring EstimateTextFor(Models::DeviceInfo const& device) const;
        void BuildHistoryCard(Microsoft::UI::Xaml::Controls::StackPanel const& content,
            Models::DeviceInfo const& device);
        void BuildAlertCard(Microsoft::UI::Xaml::Controls::StackPanel const& content,
            Models::DeviceInfo const& device);
        void UpdateAlertCardVisuals();
        void AdjustDeviceAlertThreshold(int delta);
        void AnimateAlertValue(int value, int direction);
        void RefreshHistoryChart();
        void SetHistoryRange(std::wstring const& range);
        void UpdateHistoryRangeButtons();

        // M3E 分段胶囊：外层轨道 + 内部指示器，只跑 X 一条弹簧（ζ0.62 / k520）。
        struct SegmentState
        {
            Microsoft::UI::Xaml::Controls::Border Track{ nullptr };
            Microsoft::UI::Xaml::Controls::Grid Host{ nullptr };
            Microsoft::UI::Xaml::Controls::Border Pill{ nullptr };
            Microsoft::UI::Xaml::Media::TranslateTransform Offset{ nullptr };
            std::vector<Microsoft::UI::Xaml::Controls::Button> Buttons;
            std::vector<Microsoft::UI::Xaml::Controls::TextBlock> Labels;
            int Selected{ -1 };
            double X{ 0.0 };
            double Velocity{ 0.0 };
            double TargetX{ 0.0 };
            double SlotWidth{ 0.0 };
            bool Placed{ false };
        };
        std::shared_ptr<SegmentState> BuildSegmentControl(
            std::vector<std::wstring> const& labels, int selected,
            double buttonWidth, double buttonHeight, double fontSize,
            std::function<void(int)> onSelect);
        void SelectSegment(std::shared_ptr<SegmentState> const& state, int index, bool animate);
        void PlaceSegmentIndicator(SegmentState& state, bool animate);
        void StartSegmentRendering();
        void TickSegmentRendering();
        void StopSegmentRendering();
        void ResetSegments();
        static int64_t NowMs();
        static std::wstring FormatDuration(double hours);
        void PlayEntranceAnimation();
        void PlayPanelEntrance();
        void StartAccentWatcher();
        void StartCursorGuard();
        void StartRefreshIndicator();
        void TickRefreshIndicator();
        void ShowSettingsPage(bool immediate = false);
        void HideSettingsPage();
        void ShowDevicePage();
        void ResetPanelAfterClose();
        void CloseComboDropDowns();
        void ConfigureTrayMenu();
        void ShowTrayMenuAt(POINT cursor);
        void NavigateToPage(Microsoft::UI::Xaml::Controls::Grid const& target,
            std::function<void()> afterNavigation = nullptr);
        void RebuildSettingsPage();
        void UpdateNotificationSettings(bool animate, bool animateChips = false);
        void TickNotifySwitchAnimation();
        void AnimateNotifySwitchCheck(bool on);
        void AnimateNotifySwitchPress(bool pressed);
        void AttachNotifyChipRow();
        void NotifyChipPress(int index);
        void ResetNotifyChipRow();
        void StartNotifyChipRendering();
        void StopNotifyChipRendering();
        void TickNotifyChipRow();
        void AdjustNotifyThreshold(int delta);
        void ApplyProgressStyle(std::wstring const& style);
        void UpdateProgressButtons(bool animateSelection = false);
        void UpdateLayoutButtons(bool animateSelection = false);
        void ApplyPanelLayout(std::wstring const& layout);
        void ApplyMultiTrayState(bool on);
        void UpdateMultiTrayVisuals(bool on, bool animate);
        void TickSwitchAnimation();
        void AnimateSwitchPress(bool pressed);
        void AnimateSwitchCheck(bool on);
        bool IsWavyProgress() const;
        bool MotionEnabled() const { return m_motionEnabled; }
        struct FooterSegment
        {
            Microsoft::UI::Xaml::FrameworkElement Element{ nullptr };
            double BaseWidth{ 0.0 };
            double Offset{ 0.0 };
            double Velocity{ 0.0 };
            double TargetOffset{ 0.0 };
            double MinWidth{ 0.0 };
            Microsoft::UI::Xaml::Controls::ColumnDefinition Column{ nullptr };
        };

        struct FooterGroupState
        {
            std::vector<FooterSegment> Segments;
            int Pressed{ -1 };
            int HoverSegment{ -1 };
            bool Active{ false };
            bool KeepTotal{ false };
            bool UseColumns{ false };
        };

        void UpdateGlassSurfaces();
        void UpdateFlyoutTint();
        void UpdateStaticTextColors();
        UINT TrayDpi();
        winrt::Microsoft::UI::Xaml::Controls::FlyoutPresenter m_flyoutPresenter{ nullptr };
        void UpdateDetailScrollMaxHeight();
        winrt::Microsoft::UI::Xaml::Media::Brush ThemeCardBrush();
        winrt::Microsoft::UI::Xaml::Media::Brush DimCardBrush();
        void UpdateSettingsCardTints();
        void InitFooterWeightMotion();
        void FooterPress(int groupIndex, int segmentIndex);
        void FooterHover(int groupIndex, int segmentIndex, bool on);
        void TickFooterWeightMotion(double dt);
        void ApplyFooterGroupWidths(FooterGroupState& group);
        void StartFooterWeightMotion();
        void StopFooterWeightMotion(bool snapToBase);
        void ApplyCardSurface(Microsoft::UI::Xaml::Controls::Border const& card, double radius);
        double SegmentPillRadius(Microsoft::UI::Xaml::Controls::Button const& button) const;
        void AnimateSegmentShape(Microsoft::UI::Xaml::Controls::Button const& first,
            Microsoft::UI::Xaml::Controls::Button const& second,
            double firstRadius, double secondRadius, bool animate);
        void StartSegmentMorphRendering();
        void StopSegmentMorphRendering();
        void TickSegmentMorph();
        void AttachOptionFeedback(Microsoft::UI::Xaml::Controls::Button const& button);
        void AnimatePressed(Microsoft::UI::Xaml::Controls::Button const& button, bool pressed);
        // 长按 220ms 后的第二段挤压。
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_longPressTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_longPressButton{ nullptr };
        void AnimateTouchSquash(Microsoft::UI::Xaml::Controls::Button const& button, double amount);
        // 主题色色块 / chip 的 M3E 按压：与刷新按钮同款逐帧圆角 morph + 挤压。
        void AnimateAccentPress(Microsoft::UI::Xaml::Controls::Button const& button, bool pressed,
            double restingRadius,
            Microsoft::UI::Xaml::Controls::Border const& dot = nullptr,
            Microsoft::UI::Xaml::Controls::Border const& layer = nullptr,
            bool backJelly = false);
        // M3E icon button：按下圆 → 8 DIP 方圆形 + 轻微挤压，释放弹性回圆。
        void AnimateIconButtonPress(Microsoft::UI::Xaml::Controls::Button const& button, bool pressed);
        void StartIconPressRendering();
        void StopIconPressRendering();
        void TickIconPress();
        winrt::Microsoft::UI::Xaml::Controls::Button m_iconPressButton{ nullptr };
        double m_iconPressRadius{ 20.0 };
        double m_iconPressVel{ 0.0 };
        double m_iconPressTarget{ 20.0 };
        double m_iconPressRest{ 20.0 };
        bool m_iconPressHooked{ false };
        winrt::event_token m_iconPressToken{};
        LARGE_INTEGER m_iconPressQpcFreq{};
        LARGE_INTEGER m_iconPressLastQpc{};
        double m_iconPressAccum{ 0.0 };
        void StartAccentPressRendering();
        void StopAccentPressRendering();
        void TickAccentPress();
        void SetCheckVisible(Microsoft::UI::Xaml::Controls::FontIcon const& icon, bool visible, bool animate);
        void AttachElasticRow(Microsoft::UI::Xaml::Controls::Grid const& row,
            std::vector<Microsoft::UI::Xaml::Controls::Button> const& buttons);
        void ElasticPress(int index);
        void ElasticRelease();
        void TickElasticRow();
        void ResetElasticRow();
        void StartM3eLoader(Microsoft::UI::Xaml::Shapes::Polygon polygon, double size);
        void StopM3eLoader();
        void TickM3eLoader();
        void UpdateM3eShape(double morph, double rotation);
        void StopLowBatteryPulses();
        void FinishOutgoingPage();
        void ResetPageVisual(Microsoft::UI::Xaml::Controls::Grid const& page);
        void AnimateDeviceItems();
        void AnimateValueBounce(Microsoft::UI::Xaml::Controls::TextBlock const& value);
        void UpdateSettingsContentWidth();
        void AnimateDeviceListSwap();
        void StartNameMarquee(Microsoft::UI::Xaml::FrameworkElement const& host,
            Microsoft::UI::Xaml::Controls::StackPanel const& strip,
            Microsoft::UI::Xaml::Controls::TextBlock const& first,
            Microsoft::UI::Xaml::Controls::TextBlock const& second);
        void StopNameMarquee();
        void TickNameMarquee();
        void RebuildSettingsTrayOptions();
        void RebuildSettingsDeviceList();
        void UpdateSettingsSelection();
        void RebuildSettingsDpiSection();
        void RebuildStartupSection();
        void ApplyStartupMode(int mode);
        void RequestStartupModeQuery();
        void RebuildSettingsDpiStages();
        void BeginSettingsDrag(size_t index, double pointerY);
        void MoveSettingsDrag(double pointerY);
        void EndSettingsDrag();
        void CommitSettingsDrag(size_t from, size_t to);
        void ResetSettingsDragVisuals();
        bool m_deviceDragActive{ false };
        size_t m_deviceDragFrom{ 0 };
        size_t m_deviceDragTarget{ 0 };
        double m_deviceDragStartY{ 0.0 };
        double m_deviceDragDy{ 0.0 };
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Border> m_deviceDragRows;
        std::vector<double> m_deviceDragBaseY;
        std::vector<double> m_deviceDragHeights;
        // 拖拽预览和落位统一用 CompositionTarget.Rendering 每显示帧推进（120Hz = 120fps）。
        bool m_deviceDragRenderingHooked{ false };
        winrt::event_token m_deviceDragRenderingToken{};
        void StartDeviceDragRendering();
        void StopDeviceDragRendering();
        std::vector<double> m_deviceDragOffsets;
        std::vector<double> m_deviceDragTargetOffsets;
        std::vector<double> m_deviceDragVelocities;
        std::vector<double> m_deviceDragSettleOffsets;
        std::vector<double> m_deviceDragSettleVelocities;
        LARGE_INTEGER m_deviceDragQpcFreq{};
        LARGE_INTEGER m_deviceDragLastQpc{};
        double m_deviceDragAccum{ 0.0 };
        double m_deviceDragSettleAccum{ 0.0 };
        void TickDeviceDragMotion();
        void TickDeviceDragSettle();
        bool m_orderRebuildPending{ false };
        winrt::Microsoft::UI::Xaml::Controls::Border m_deviceDragSettleRow{ nullptr };
        void ApplyRoundedRegion();
        void InstallMouseHook();
        void UninstallMouseHook();
        static LRESULT CALLBACK MouseHookProc(int code, WPARAM wparam, LPARAM lparam);
        static MainWindow* s_instance;

        Microsoft::UI::Xaml::Controls::Border CreateEmptyCard();
        bool IsDarkTheme();
        static winrt::Windows::UI::Color ToUiColor(Material::Rgba const& color);
        static Microsoft::UI::Xaml::Media::Brush MakeRingBrush(
            Material::Scheme const& scheme, bool low);
        static Microsoft::UI::Xaml::Shapes::Path CreateWavePath(
            double fraction, Microsoft::UI::Xaml::Media::Brush const& stroke,
            double amplitude, double phase, double size, double thickness);
        static Microsoft::UI::Xaml::Shapes::Path CreateFilledBadgePath(
            double amplitude, double size, Microsoft::UI::Xaml::Media::Brush const& fill);
        // 充电环：贴在徽章边缘的同一轮廓细线，1.5 DIP。
        static Microsoft::UI::Xaml::Shapes::Shape CreateChargingRing(
            double size, int badgeShape, double amplitude, Material::Rgba const& color);
        static void UpdateWavePath(Microsoft::UI::Xaml::Shapes::Path const& path,
            double fraction, double amplitude, double phase, double size, double thickness);
        static void UpdateLinearWavePath(Microsoft::UI::Xaml::Shapes::Path const& path,
            double fraction, double width, double height, double amplitude, double phase,
            double startFraction = 0.0, double wavelength = 28.0, double endInset = 0.0);
        void RefreshMaterialVisuals();
        void PrepareRingAnimation();
        void StartRingAnimation();
        void TickRingAnimation();
        void StopRingAnimation();
        void FinishRingAnimation();
        static Microsoft::UI::Xaml::Media::Brush LookupBrush(wchar_t const* key);
        static Microsoft::UI::Xaml::Style LookupStyle(wchar_t const* key);
        static wchar_t const* GlyphForKind(std::wstring const& kind);


        HWND GetWindowHandle();

        HWND m_hwnd{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Flyout m_flyout{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_anchor{ nullptr };
        winrt::Microsoft::UI::Xaml::FrameworkElement m_panelRoot{ nullptr };
        bool m_flyoutOpen{ false };
        winrt::Microsoft::UI::Xaml::Controls::Flyout m_hoverFlyout{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::StackPanel m_hoverContent{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_hoverShowTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_hoverHideTimer{ nullptr };
        bool m_hovering{ false };
        bool m_hoverOpen{ false };
        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        std::unique_ptr<EngineClient> m_engine;
        std::unique_ptr<TrayIcon> m_tray;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_pollTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_inputTimer{ nullptr };
        HWND m_inputSink{ nullptr };
        std::atomic<uint64_t> m_lastKeyboardInput{ 0 };
        std::atomic<uint64_t> m_lastMouseInput{ 0 };
        uint64_t m_lastKeyboardPoll{ 0 };
        uint64_t m_lastMousePoll{ 0 };
        uint64_t m_lastKeyboardPolledInput{ 0 };
        uint64_t m_lastMousePolledInput{ 0 };
        uint64_t m_keyboardGraceUntil{ 0 };
        uint64_t m_mouseGraceUntil{ 0 };
        uint64_t m_lastFallbackDiscovery{ 0 };
        bool m_discoveryAttempted{ false };
        std::unordered_map<std::wstring, uint64_t> m_lastHeadsetsPoll;
        std::unordered_map<std::wstring, uint64_t> m_lastChargingPolls;
        uint64_t m_lastDeviceChangePoll{ 0 };
        bool m_headsetOneShotPoll{ false };
        uint64_t m_headsetSilencePollAt{ 0 };
        std::wstring m_lastEndpointForPoll;
        uint32_t m_lastFormForPoll{ 0 };
        winrt::com_ptr<IMMDeviceEnumerator> m_audioEnumerator;
        winrt::com_ptr<IMMDevice> m_audioEndpoint;
        winrt::com_ptr<IAudioMeterInformation> m_audioMeter;
        std::wstring m_audioEndpointName;
        uint32_t m_audioFormFactor{ 0 };
        uint64_t m_audioMeterRefreshTick{ 0 };
        uint64_t m_lastHeadsetAudioActivity{ 0 };
        bool m_headsetAudioActive{ false };
        bool m_forceHeadsetPoll{ false };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_hideTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_pageAnimTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_warmTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_autoBackTimer{ nullptr };
        struct RingAnimation
        {
            Microsoft::UI::Xaml::Shapes::Path Arc{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock Label{ nullptr };
            double Target{ 0.0 };
            int Percent{ -1 };
            double Amplitude{ 1.4 };
            double Size{ 56.0 };
            double Thickness{ 7.0 };
        };
        std::vector<RingAnimation> m_ringAnimations;
        struct LinearWaveAnimation
        {
            Microsoft::UI::Xaml::Controls::Canvas Host{ nullptr };
            Microsoft::UI::Xaml::Shapes::Path Active{ nullptr };
            Microsoft::UI::Xaml::Shapes::Path Track{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock Label{ nullptr };
            double Target{ 0.0 };
            int Percent{ -1 };
            double Height{ 6.0 };
            double Amplitude{ 1.3 };
            double Gap{ 6.0 };
            double Wavelength{ 0.0 };
            // 接近满值但未满时的终点 stop dot：Scale 0→1 液态弹簧。
            Microsoft::UI::Xaml::Shapes::Ellipse Dot{ nullptr };
            double DotScale{ 0.0 };
            double DotVelocity{ 0.0 };
        };
        std::vector<LinearWaveAnimation> m_waveAnimations;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_ringTimer{ nullptr };
        uint64_t m_ringStartTick{ 0 };
        bool m_ringPlayedForThisOpen{ false };
        bool m_ringPeriodActive{ false };
        winrt::Microsoft::UI::Composition::SystemBackdrops::DesktopAcrylicController m_acrylic{ nullptr };
        winrt::Microsoft::UI::Composition::SystemBackdrops::SystemBackdropConfiguration m_acrylicConfig{ nullptr };
        bool m_acrylicReady{ false };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_sizeTimer{ nullptr };
        bool m_sizeAnimating{ false };
        double m_sizeStartDip{ 0.0 };
        double m_sizeTargetDip{ 0.0 };
        uint64_t m_sizeStartTick{ 0 };
        int m_sizeX{ 0 };
        int m_sizeBottom{ 0 };
        int m_sizeWidth{ 0 };
        double m_sizeScale{ 1.0 };
        double m_navFrom{ 0.0 };
        double m_navTo{ 0.0 };
        LARGE_INTEGER m_navStartQpc{};
        LARGE_INTEGER m_navQpcFreq{};
        LARGE_INTEGER m_navLastApplyQpc{};
        LARGE_INTEGER m_navLastTickQpc{};
        double m_navMaxGapMs{ 0.0 };
        double m_navMaxTickMs{ 0.0 };
        int m_navApplyCount{ 0 };
        bool m_navGrowing{ false };
        int m_lastWindowHeight{ 0 };
        bool m_navRenderingHooked{ false };
        HWND m_popupHwnd{ nullptr };
        int m_popupMarginY{ 0 };
        int m_popupLeft{ 0 };
        int m_popupBottom{ 0 };
        int m_popupWidth{ 0 };
        int m_popupFinalTop{ 0 };
        winrt::Microsoft::UI::Xaml::Media::TranslateTransform m_panelTranslate{ nullptr };
        winrt::event_token m_navRenderingToken{};
        std::function<void()> m_navCompleted;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_pageHeightTimer{ nullptr };
        double m_pageHeightFrom{ 0.0 };
        double m_pageHeightTo{ 0.0 };
        uint64_t m_pageHeightStart{ 0 };
        std::function<void()> m_pageHeightCompleted;
        bool m_useScaleAnim{ false };
        bool m_settingsOpen{ false };
        bool m_pendingSettings{ false };
        bool m_detailOpen{ false };
        std::wstring m_detailDeviceId;
        std::wstring m_historyRange{ L"day" };
        std::wstring m_historyChartDeviceId;
        Microsoft::UI::Xaml::Controls::Canvas m_historyCanvas{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock m_historyEmptyText{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock m_historyEstimateValue{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock m_historyRateValue{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock m_historyChargedValue{ nullptr };
        std::shared_ptr<SegmentState> m_historySegment;
        int64_t m_historyLastRedrawPoint{ -1 };
        size_t m_historyLastRedrawCount{ 0 };
        std::function<void(double)> m_historyApplyHover;
        std::function<void()> m_historyClearHover;
        bool m_historyHoverActive{ false };
        double m_historyHoverX{ 0.0 };
        Microsoft::UI::Xaml::Controls::TextBlock m_detailAlertHint{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock m_detailAlertValue{ nullptr };
        Microsoft::UI::Xaml::Controls::Border m_detailAlertValueChip{ nullptr };
        Microsoft::UI::Xaml::Controls::Grid m_detailAlertStepper{ nullptr };
        std::shared_ptr<SegmentState> m_alertSegment;
        std::vector<std::shared_ptr<SegmentState>> m_segments;
        bool m_segmentRenderingHooked{ false };
        winrt::event_token m_segmentRenderingToken{};
        LARGE_INTEGER m_segmentQpcFreq{};
        LARGE_INTEGER m_segmentLastQpc{};
        double m_segmentAccum{ 0.0 };
        bool m_notifySwitchRenderingHooked{ false };
        winrt::event_token m_notifySwitchRenderingToken{};
        double m_notifySwitchFrom{ 0.0 };
        double m_notifySwitchTo{ 0.0 };
        uint64_t m_notifySwitchStart{ 0 };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_notifyChipRow{ nullptr };
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Button> m_notifyChipButtons;
        std::vector<double> m_notifyChipValues;
        std::vector<double> m_notifyChipVelocity;
        std::vector<double> m_notifyChipTargets;
        std::vector<double> m_notifyChipRadius;
        std::vector<double> m_notifyChipRadiusVelocity;
        std::vector<double> m_notifyChipRadiusTargets;
        int m_notifyChipPressed{ -1 };
        uint64_t m_notifyChipSqueezeUntil{ 0 };
        std::vector<winrt::Microsoft::UI::Xaml::Media::ScaleTransform> m_notifyChipScales;
        std::vector<double> m_notifyChipScaleX;
        std::vector<double> m_notifyChipScaleXVelocity;
        std::vector<double> m_notifyChipScaleXTargets;
        std::vector<double> m_notifyChipScaleY;
        std::vector<double> m_notifyChipScaleYVelocity;
        std::vector<double> m_notifyChipScaleYTargets;
        bool m_notifyChipRenderingHooked{ false };
        winrt::event_token m_notifyChipRenderingToken{};
        LARGE_INTEGER m_notifyChipQpcFreq{};
        LARGE_INTEGER m_notifyChipLastQpc{};
        double m_notifyChipAccum{ 0.0 };
        winrt::Microsoft::UI::Xaml::Controls::MenuFlyout m_contextMenu{ nullptr };
        int m_pcPercent{ -1 };
        bool m_pcCharging{ false };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_currentPage{ nullptr };
        bool m_settingsLoading{ false };
        int m_settingsDpiIndex{ -1 };
        std::wstring m_settingsDpiDeviceId;
        winrt::Microsoft::UI::Xaml::Controls::Button m_dpiSelectedButton{ nullptr };
        double m_dpiSliderMin{ 400.0 };
        double m_dpiSliderMax{ 4000.0 };
        double m_dpiSliderStep{ 100.0 };
        int m_dpiSliderValue{ 800 };
        int m_dpiSliderAppliedValue{ 800 };
        bool m_dpiSliderDragging{ false };
        bool m_dpiSliderHooked{ false };
        bool m_dpiSettingsPending{ false };
        double m_dpiSliderDisplayRatio{ 0.0 };
        double m_dpiSliderTargetRatio{ 0.0 };
        double m_dpiSliderVelocity{ 0.0 };
        bool m_dpiSliderSpringHooked{ false };
        bool m_dpiValueEditing{ false };
        bool m_dpiValueEditPressInside{ false };
        uint64_t m_dpiWritePendingUntil{ 0 };
        int m_dpiWritePendingValue{ 0 };
        winrt::event_token m_dpiSliderSpringToken{};
        LARGE_INTEGER m_dpiSliderSpringFreq{};
        LARGE_INTEGER m_dpiSliderSpringLast{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_dpiSliderTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_dpiApplyTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_dpiChipTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_dpiDeferredRefresh{ nullptr };
        double m_dpiChipFromWidth{ 54.0 };
        double m_dpiChipToWidth{ 54.0 };
        double m_dpiChipFromRadius{ 14.0 };
        double m_dpiChipToRadius{ 14.0 };
        double m_dpiChipWidth{ 54.0 };
        double m_dpiChipRadius{ 14.0 };
        double m_dpiChipWidthVelocity{ 0.0 };
        double m_dpiChipRadiusVelocity{ 0.0 };
        bool m_dpiChipSpringHooked{ false };
        winrt::event_token m_dpiChipSpringToken{};
        LARGE_INTEGER m_dpiChipSpringFreq{};
        LARGE_INTEGER m_dpiChipSpringLast{};
        std::vector<Models::DeviceInfo> m_settingsDevices;

        Models::Snapshot m_snapshot;
        Models::Snapshot m_pendingSnapshot;
        bool m_rebuildPending{ false };
        bool m_visible{ false };
        bool m_autoHide{ true };
        bool m_showOnLaunch{ false };
        bool m_openDetailOnLaunch{ false };
        bool m_menuOpen{ false };
        uint64_t m_lastHideTick{ 0 };
        uint64_t m_shownTick{ 0 };
        uint64_t m_lastTrayClick{ 0 };
        uint64_t m_lastTrayRightClick{ 0 };
        uint64_t m_lastFlyoutClosedTick{ 0 };
        bool m_openAtMouseDown{ false };
        uint64_t m_mouseDownTick{ 0 };
        HHOOK m_mouseHook{ nullptr };
        std::vector<int> m_trayIconIds;
        std::vector<HICON> m_trayIconHandles;
        std::vector<std::wstring> m_trayIconSignatures;
        std::vector<std::wstring> m_lastSettingsOrder;
        int m_lastTrayIconId{ 0 };
        size_t m_lastDeviceCount{ 0 };
        std::wstring m_snapshotSignature;
        bool m_snapshotInitialized{ false };
        int m_startupMode{ 0 };
        bool m_startupModeKnown{ false };
        // 后台线程捕获 shared_ptr，窗口销毁后不会写已释放的成员。
        std::shared_ptr<std::atomic<bool>> m_startupModeQuerying{
            std::make_shared<std::atomic<bool>>(false) };
        std::atomic<bool> m_startupApplying{ false };
        winrt::Windows::UI::ViewManagement::UISettings m_uiSettings{ nullptr };
        winrt::event_token m_accentColorToken{};
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_accentPollTimer{ nullptr };
        Material::Rgba m_lastAccentSeed{};
        bool m_accentSeedKnown{ false };
        // 自定义主题色（直接切换，无圆形揭示）。
        Material::Rgba EffectiveAccentSeed() const;
        static bool TryParseAccentHex(std::wstring const& text, Material::Rgba& color);
        static std::wstring AccentHex(Material::Rgba color);
        void BeginAccentTransition(Material::Rgba seed);
        void ApplyAccentNow(Material::Rgba seed);
        void RebuildAccentSection();
        void SetCustomAccent(std::wstring const& hex);
        // 色块按压：只做 M3E 挤压，形状留给选中 morph。
        void AnimateSwatchPress(winrt::Microsoft::UI::Xaml::Controls::Button const& button,
            bool pressed);
        // 选中 morph：圆 → 18 DIP 方圆形，逐显示帧弹簧驱动。
        void ApplyAccentSwatchShape(int index);
        void StartAccentMorphRendering();
        void StopAccentMorphRendering();
        void TickAccentMorph();
        // 自绘色相滑条（替代 Fluent ColorPicker）。
        void HookAccentHueSlider();
        void UpdateAccentHueFromPointer(double x);
        void UpdateAccentHueThumb();
        // 深浅色模式：空 = 跟随系统，dark / light = 手动固定。
        void ToggleDarkMode();
        void ApplyThemeMode();
        void UpdateDarkModeVisuals(bool animate);
        void AnimateDarkModeSwitchPress(bool pressed);
        void TickDarkThumbAnimation();
        double m_darkThumbFrom{ 0.0 };
        double m_darkThumbTo{ 0.0 };
        uint64_t m_darkThumbStartTick{ 0 };
        bool m_darkThumbRenderingHooked{ false };
        winrt::event_token m_darkThumbRenderingToken{};
        // 停止色相拖动并恢复设置页滚动（面板关闭/失焦兜底）。
        void StopAccentHueDrag();
        // 面板开着时先播完收起，再应用主题色，避免换色刷新和收起抢 UI 线程。
        void RequestCustomAccent(std::wstring const& hex);
        void ApplyPendingAccent();
        std::wstring m_pendingAccentHex;
        bool m_hasPendingAccent{ false };
        // 自定义主题色面板：原地高度展开/收起 + 内容 stagger，不再瞬间弹布局。
        void ToggleAccentPicker();
        void OpenAccentPicker();
        void CloseAccentPicker();
        void ResetAccentPicker();
        void StartAccentPickerRendering();
        void StopAccentPickerRendering();
        void TickAccentPicker();
        void SyncAccentPickerPreview();
        // 色块不重建：点击时原地更新选中态，按压元素必须活着，
        // 否则 PointerReleased 的果冻弹簧作用在已脱离可视树的按钮上，看不到回弹。
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Button> m_accentSwatches;
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Border> m_accentRings;
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Border> m_accentContents;
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Border> m_accentLayers;
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Border> m_accentFocusRings;
        // 每块 4 个象限；预计算浅/深两套，明暗切换时原地重涂。
        std::vector<std::vector<winrt::Microsoft::UI::Xaml::Controls::Border>> m_accentQuads;
        std::vector<Material::Scheme> m_accentSchemeLight;
        std::vector<Material::Scheme> m_accentSchemeDark;
        std::vector<bool> m_accentWasSelected;
        // 每个色块的选中 morph 进度：0 = 圆形，1 = 18 DIP 方圆形。
        struct AccentSwatchMorphState
        {
            double P{ 0.0 };
            double Velocity{ 0.0 };
            double Target{ 0.0 };
            bool Initialized{ false };
        };
        std::vector<AccentSwatchMorphState> m_accentMorphs;
        bool m_accentMorphHooked{ false };
        winrt::event_token m_accentMorphToken{};
        LARGE_INTEGER m_accentMorphQpcFreq{};
        LARGE_INTEGER m_accentMorphLastQpc{};
        double m_accentMorphAccum{ 0.0 };
        // 色相滑条当前值（0–360）与拖动状态。
        double m_accentHue{ 275.0 };
        bool m_accentHueDragging{ false };
        bool m_accentHueHooked{ false };
        // 设置页 ScrollViewer 会吞掉拖动时的 PointerMoved，拖动期间用光标轮询兜底。
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_accentHueTimer{ nullptr };
        int m_accentHuePressScreenX{ 0 };
        double m_accentHuePressLocalX{ 0.0 };
        void TickAccentHueTracking();
        // 主题色按钮按压：逐帧 1/240s 子步推进圆角，和刷新按钮同一套 fast spatial。
        winrt::Microsoft::UI::Xaml::Controls::Button m_accentPressButton{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_accentPressDot{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_accentPressLayer{ nullptr };
        bool m_accentPressHooked{ false };
        winrt::event_token m_accentPressToken{};
        double m_accentPressRadius{ 0.0 };
        double m_accentPressVel{ 0.0 };
        double m_accentPressTarget{ 0.0 };
        double m_accentPressRestRadius{ 0.0 };
        LARGE_INTEGER m_accentPressQpcFreq{};
        LARGE_INTEGER m_accentPressLastQpc{};
        double m_accentPressAccum{ 0.0 };
        bool m_accentPickerOpen{ false };
        bool m_accentPickerMotionHooked{ false };
        winrt::event_token m_accentPickerMotionToken{};
        LARGE_INTEGER m_accentPickerQpcFreq{};
        LARGE_INTEGER m_accentPickerLastQpc{};
        double m_accentPickerElapsed{ 0.0 };
        double m_accentPickerDuration{ 0.32 };
        double m_accentPickerFromHeight{ 0.0 };
        double m_accentPickerToHeight{ 0.0 };
        double m_accentPickerCurrentHeight{ 0.0 };
        double m_accentPickerFromOpacity{ 0.0 };
        bool m_accentPickerCollapseOnFinish{ false };
        int m_accentPickerClosePhase{ 0 }; // 1 = visible fade, 2 = invisible height collapse
        double m_accentPickerCloseElapsed{ 0.0 };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_marqueeTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_deviceAnimTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_hideAnimTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_cursorGuardTimer{ nullptr };
        uint64_t m_cursorGuardStopTick{ 0 };
        struct NameMarqueeState
        {
            winrt::Microsoft::UI::Xaml::FrameworkElement Host{ nullptr };
            winrt::Microsoft::UI::Xaml::Controls::StackPanel Strip{ nullptr };
            winrt::Microsoft::UI::Xaml::Controls::TextBlock First{ nullptr };
            winrt::Microsoft::UI::Xaml::Controls::TextBlock Second{ nullptr };
            double Distance{ 0.0 };
            uint64_t StartTick{ 0 };
            bool Active{ false };
        };
        std::vector<NameMarqueeState> m_nameMarquees;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_refreshTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_settingsSpinTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::FontIcon m_detailRefreshIcon{ nullptr };
        // 刷新按钮：M3E loading indicator（7 形状 morph + 旋转，Primary 色）。
        // 用 CompositionTarget.Rendering 按显示帧推进（120Hz 屏就是 120fps）。
        bool m_refreshRenderingHooked{ false };
        winrt::event_token m_refreshRenderingToken{};
        winrt::Microsoft::UI::Xaml::Controls::Grid m_refreshLoaderContent{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Polygon m_refreshLoaderPolygon{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::RotateTransform m_refreshLoaderRotate{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::FontIcon m_refreshOriginalIcon{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::FontIcon m_refreshRestoreIcon{ nullptr };
        uint64_t m_refreshMorphStart{ 0 };
        uint64_t m_refreshLoaderLastTick{ 0 };
        double m_refreshLoaderSpringPos{ 0.0 };
        double m_refreshLoaderSpringVel{ 0.0 };
        double m_refreshLoaderSpringTarget{ 1.0 };
        int m_refreshLoaderMorphTarget{ 1 };
        int m_refreshLoaderPrevCycle{ 0 };
        bool m_refreshFinishing{ false };
        uint64_t m_refreshFinishStart{ 0 };
        void StartRefreshRendering();
        void StopRefreshRendering();
        void UpdateRefreshLoaderShape(double morph, double rotation);
        void StartRefreshMorph();
        void TickRefreshMorph();
        void FinishRefreshMorph();
        void RestoreRefreshButton();
        // 刷新按钮按下的 M3E icon button shape morph：圆 -> R8 方圆形 + 纵向果冻。
        bool m_refreshPressHooked{ false };
        winrt::event_token m_refreshPressToken{};
        double m_refreshPressRadius{ 18.0 };
        double m_refreshPressVel{ 0.0 };
        double m_refreshPressTarget{ 18.0 };
        LARGE_INTEGER m_refreshPressQpcFreq{};
        LARGE_INTEGER m_refreshPressLastQpc{};
        double m_refreshPressAccum{ 0.0 };
        void AnimateRefreshPress(bool pressed);
        void StartRefreshPressRendering();
        void StopRefreshPressRendering();
        void TickRefreshPress();
        // M3E 分段按钮形状 morph：8 DIP 圆角 <-> 胶囊。
        // M3 Switch 的 thumb 滑动：CompositionTarget.Rendering 每渲染帧推进，
        // 可以从当前位置直接反向，快速连点不会跳回起点。
        bool m_switchRenderingHooked{ false };
        winrt::event_token m_switchRenderingToken{};
        double m_switchFrom{ 0.0 };
        double m_switchTo{ 0.0 };
        uint64_t m_switchStartTick{ 0 };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_switchRebuildTimer{ nullptr };

        // Footer 权重式宽度重排：每渲染帧积分弹簧，直接改 Width 触发真实布局，
        // 让被按的段变宽、同组其它段变窄并让位（参考 MotionScheme fast spatial）。
        FooterGroupState m_footerLeftGroup;
        FooterGroupState m_footerRightGroup;
        FooterGroupState m_progressSegmentGroup;
        FooterGroupState m_layoutSegmentGroup;
        bool m_footerMotionReady{ false };
        bool m_footerRenderingHooked{ false };
        winrt::event_token m_footerRenderingToken{};
        LARGE_INTEGER m_footerLastQpc{};
        LARGE_INTEGER m_footerQpcFreq{};
        double m_footerFrameAccum{ 0.0 };
        uint64_t m_footerHoldUntil{ 0 };

        // 设备面板液体布局 + hover 焦点卡
        std::vector<DeviceLiquidItem> m_deviceLiquidItems;
        // 聚焦时设备层搬到独立的 Popup 覆盖窗里（真正的独立 HWND），
        // 只负责视觉和命中；亚克力、面板底色、footer 仍由基座 Flyout 提供。
        std::vector<DeviceLiquidItem> m_deviceOverlayItems;
        Microsoft::UI::Xaml::Controls::Primitives::Popup m_deviceOverlay{ nullptr };
        Microsoft::UI::Xaml::Controls::Grid m_deviceOverlayRoot{ nullptr };
        Microsoft::UI::Xaml::Controls::Canvas m_deviceOverlayCanvas{ nullptr };
        bool m_deviceOverlayOpen{ false };
        double m_deviceOverlayContentH{ 0.0 };
        double m_deviceOverlayOffsetY{ 0.0 };
        bool m_deviceOverlayOffscreen{ false };
        double m_deviceCurCanvasH{ 0.0 };
        double m_deviceCanvasFrom{ 0.0 };
        double m_deviceCanvasTo{ 0.0 };
        bool m_deviceCollapsing{ false };
        bool m_deviceFocusSettled{ false };
        bool m_deviceFocusCursorValid{ false };
        POINT m_deviceFocusCursor{ 0, 0 };
        POINT m_deviceGuardLastCursor{ 0, 0 };
        uint64_t m_deviceGuardStillSince{ 0 };
        int m_deviceSwitchCandidate{ -1 };
        int m_deviceFocus{ -1 };
        int m_devicePendingFocus{ -1 };
        int m_hoveredDeviceIndex{ -1 };
        uint64_t m_deviceFocusSeq{ 0 };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_deviceHoverTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_deviceExitTimer{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_deviceGuardTimer{ nullptr };
        uint64_t m_deviceOutsideSince{ 0 };
        bool m_deviceSwitchCommitted{ false };
        double m_deviceFocusBottomPad{ 0.0 };
        bool m_deviceFocusHooked{ false };
        winrt::event_token m_deviceFocusToken{};
        struct DeviceFocusSpring
        {
            double Value{ 0.0 };
            double Velocity{ 0.0 };
            double Stiffness{ 800.0 };
            double Zeta{ 0.6 };
        };
        DeviceFocusSpring m_devicePosSpring{ 0.0, 0.0, 380.0, 0.72 };
        DeviceFocusSpring m_deviceSizeSpring{ 0.0, 0.0, 600.0, 1.0 };
        DeviceFocusSpring m_deviceRadiusSpring{ 0.0, 0.0, 700.0, 0.9 };
        double m_deviceFocusTarget{ 0.0 };
        double m_deviceBaseCanvasH{ 0.0 };
        double m_deviceFocusCanvasH{ 0.0 };
        double m_deviceBaseRootH{ 0.0 };
        LARGE_INTEGER m_deviceFocusLastQpc{};
        LARGE_INTEGER m_deviceFocusQpcFreq{};
        double m_deviceFocusAccum{ 0.0 };
        HWND m_deviceFocusPopup{ nullptr };
        int m_deviceFocusPopupLeft{ 0 };
        int m_deviceFocusPopupBottom{ 0 };
        int m_deviceFocusPopupWidth{ 0 };
        int m_deviceFocusPopupMarginY{ 0 };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_chipMorphTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Border m_chipMorphChip{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_chipMorphBrush{ nullptr };
        double m_chipMorphFromRadius{ 12.0 };
        double m_chipMorphToRadius{ 12.0 };
        Material::Rgba m_chipMorphFromColor{};
        Material::Rgba m_chipMorphToColor{};
        uint64_t m_chipMorphStart{ 0 };
        bool m_detailConnectedKnown{ false };
        bool m_detailConnected{ false };
        Material::Rgba m_detailChipFill{};
        bool m_segmentMorphHooked{ false };
        winrt::event_token m_segmentMorphToken{};
        LARGE_INTEGER m_segmentMorphQpcFreq{};
        LARGE_INTEGER m_segmentMorphLastQpc{};
        double m_segmentMorphElapsed{ 0.0 };
        winrt::Microsoft::UI::Xaml::Controls::Button m_segmentMorphFirst{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Button m_segmentMorphSecond{ nullptr };
        double m_segmentMorphFromFirst{ 8.0 };
        double m_segmentMorphFromSecond{ 8.0 };
        double m_segmentMorphToFirst{ 8.0 };
        double m_segmentMorphToSecond{ 8.0 };
        // 指针扫过时的速度挤压：停止移动后由同一个计时器让控件弹回。
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_touchSettleTimer{ nullptr };
        std::function<void()> m_touchSettleAction;
        // DPI 档位行的 transport 弹性权重：按下 1.10，邻位 0.80，弹簧回位。
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_elasticTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Controls::Grid m_elasticRow{ nullptr };
        std::vector<winrt::Microsoft::UI::Xaml::Controls::Button> m_elasticButtons;
        std::vector<double> m_elasticValues;
        std::vector<double> m_elasticVelocity;
        std::vector<double> m_elasticTargets;
        int m_elasticPressed{ -1 };
        uint64_t m_elasticHoldUntil{ 0 };
        uint64_t m_elasticLastTick{ 0 };
        bool m_suppressDeviceItemsAnim{ false };
        bool m_motionEnabled{ true };
        double m_navDurationMs{ 260.0 };
        std::wstring m_detailLastDeviceId;
        int m_detailLastPercent{ -1 };
        std::wstring m_detailLastStatus;
        // 本次快照里电量发生变化的设备：列表数字做一次 spring 弹跳。
        std::vector<std::wstring> m_bouncedDeviceIds;
        winrt::Microsoft::UI::Xaml::Controls::FontIcon m_detailCenterIcon{ nullptr };
        // 空状态 / 正在识别：M3E 7 形状 loading indicator。
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_m3eLoaderTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Polygon m_m3eLoaderPolygon{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::RotateTransform m_m3eLoaderRotate{ nullptr };
        double m_m3eLoaderSize{ 32.0 };
        double m_m3eSpringPos{ 0.0 };
        double m_m3eSpringVel{ 0.0 };
        double m_m3eSpringTarget{ 1.0 };
        int m_m3eMorphTarget{ 1 };
        int m_m3ePrevCycle{ 0 };
        uint64_t m_m3eStartTick{ 0 };
        uint64_t m_m3eLastTick{ 0 };
        // 页面切换：旧页 150ms 滑出/淡出后再折叠。
        winrt::Microsoft::UI::Xaml::Controls::Grid m_navOutgoingPage{ nullptr };
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_pageExitTimer{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::RectangleGeometry m_pagesClip{ nullptr };
        bool m_refreshSpinning{ false };
        uint64_t m_refreshStartTick{ 0 };
        uint64_t m_refreshDoneTick{ 0 };
    };
}

namespace winrt::MyFinderBattery::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
