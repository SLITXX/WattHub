#pragma once

#include "Models.h"
#include <atomic>
#include <functional>

namespace MyFinderBattery
{
    class EngineClient
    {
    public:
        using SnapshotHandler = std::function<void(Models::Snapshot const&)>;

        EngineClient(winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dispatcher, SnapshotHandler handler);
        ~EngineClient();

        EngineClient(EngineClient const&) = delete;
        EngineClient& operator=(EngineClient const&) = delete;

        void RequestPoll(bool force);
        void RequestPollDevice(std::wstring const& deviceId);
        void RequestReady();
        void RequestSetDpi(std::wstring const& deviceId, int dpi, int expectedDpi, std::wstring const& targetToken);
        void Shutdown();

    private:
        bool EnsureStarted();
        bool WriteLine(std::string const& line);
        void ReaderLoop(HANDLE readPipe);
        void HandleSnapshot(std::string const& line);
        void StopProcess();

        static std::wstring FindEngineRoot();

        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        SnapshotHandler m_handler;

        std::mutex m_writeMutex;
        std::mutex m_processMutex;
        HANDLE m_process{ nullptr };
        HANDLE m_stdin{ nullptr };
        HANDLE m_stdout{ nullptr };
        std::thread m_reader;
        std::atomic<bool> m_readerRunning{ false };
        std::atomic<int> m_requestId{ 0 };
        std::wstring m_engineRoot;
    };
}
