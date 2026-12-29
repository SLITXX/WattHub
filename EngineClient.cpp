#include "pch.h"
#include "EngineClient.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.h>

#include <shlobj.h>
#include <vector>

using namespace winrt::Windows::Data::Json;
namespace winrt
{
    using namespace Microsoft::UI::Dispatching;
}

namespace MyFinderBattery
{
    namespace
    {
        std::wstring GetModuleDirectory()
        {
            std::vector<wchar_t> buffer(MAX_PATH);
            for (;;)
            {
                DWORD written = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
                if (written == 0)
                {
                    return {};
                }
                if (written < buffer.size())
                {
                    std::wstring path(buffer.data(), written);
                    auto slash = path.find_last_of(L"\\/");
                    return slash == std::wstring::npos ? path : path.substr(0, slash);
                }
                buffer.resize(buffer.size() * 2);
            }
        }

        bool LooksLikeEngine(std::wstring const& root)
        {
            if (root.empty())
            {
                return false;
            }
            return GetFileAttributesW((root + L"\\runtime\\python.exe").c_str()) != INVALID_FILE_ATTRIBUTES &&
                GetFileAttributesW((root + L"\\server.py").c_str()) != INVALID_FILE_ATTRIBUTES;
        }

        std::wstring ReadEnvironment(std::wstring const& name)
        {
            DWORD size = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
            if (size == 0)
            {
                return {};
            }
            std::wstring value(size, L'\0');
            DWORD written = GetEnvironmentVariableW(name.c_str(), value.data(), size);
            value.resize(written);
            return value;
        }

        std::wstring FindLatestDevicePack()
        {
            auto localAppData = ReadEnvironment(L"LOCALAPPDATA");
            if (localAppData.empty())
            {
                return {};
            }
            std::vector<std::wstring> directories{
                GetModuleDirectory() + L"\\engine\\device-pack\\current",
                GetModuleDirectory() + L"\\device-pack\\current",
                localAppData + L"\\MyFinderDeviceBattery\\device-pack\\current"
            };
            std::wstring directory;
            WIN32_FIND_DATAW data{};
            HANDLE search = INVALID_HANDLE_VALUE;
            for (auto const& candidate : directories)
            {
                search = FindFirstFileW((candidate + L"\\*.json").c_str(), &data);
                if (search != INVALID_HANDLE_VALUE)
                {
                    directory = candidate;
                    break;
                }
            }
            if (search == INVALID_HANDLE_VALUE)
            {
                return {};
            }
            std::wstring best;
            do
            {
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                {
                    continue;
                }
                std::wstring name = data.cFileName;
                if (best.empty() || name > best)
                {
                    best = name;
                }
            } while (FindNextFileW(search, &data));
            FindClose(search);
            if (best.empty())
            {
                return {};
            }
            return directory + L"\\" + best;
        }

        std::wstring GetString(JsonObject const& object, wchar_t const* key, std::wstring const& fallback)
        {
            if (!object.HasKey(key))
            {
                return fallback;
            }
            auto value = object.GetNamedValue(key);
            if (value.ValueType() != JsonValueType::String)
            {
                return fallback;
            }
            return std::wstring(value.GetString());
        }

        bool GetBool(JsonObject const& object, wchar_t const* key, bool fallback)
        {
            if (!object.HasKey(key))
            {
                return fallback;
            }
            auto value = object.GetNamedValue(key);
            if (value.ValueType() != JsonValueType::Boolean)
            {
                return fallback;
            }
            return value.GetBoolean();
        }

        double GetNumber(JsonObject const& object, wchar_t const* key, double fallback)
        {
            if (!object.HasKey(key))
            {
                return fallback;
            }
            auto value = object.GetNamedValue(key);
            if (value.ValueType() != JsonValueType::Number)
            {
                return fallback;
            }
            return value.GetNumber();
        }
    }

    EngineClient::EngineClient(winrt::DispatcherQueue const& dispatcher, SnapshotHandler handler)
        : m_dispatcher(dispatcher), m_handler(std::move(handler))
    {
        m_engineRoot = FindEngineRoot();
        EnsureStarted();
    }

    EngineClient::~EngineClient()
    {
        Shutdown();
    }

    std::wstring EngineClient::FindEngineRoot()
    {
        auto moduleDirectory = GetModuleDirectory();

        auto environment = ReadEnvironment(L"MYFINDER_ENGINE");
        if (LooksLikeEngine(environment))
        {
            return environment;
        }

        auto localAppData = ReadEnvironment(L"LOCALAPPDATA");
        std::vector<std::wstring> candidates{
            moduleDirectory + L"\\engine",
            moduleDirectory + L"\\..\\engine",
            localAppData + L"\\Programs\\MyFinderDeviceBattery\\engine",
            GetModuleDirectory() + L"\\..\\..\\engine",
        };

        for (auto const& candidate : candidates)
        {
            if (LooksLikeEngine(candidate))
            {
                return candidate;
            }
        }
        return {};
    }

    bool EngineClient::EnsureStarted()
    {
        std::scoped_lock lock(m_processMutex);
        if (m_process != nullptr)
        {
            DWORD exitCode = 0;
            if (GetExitCodeProcess(m_process, &exitCode) && exitCode == STILL_ACTIVE)
            {
                return true;
            }
            if (m_reader.joinable())
            {
                m_reader.join();
            }
            StopProcess();
        }
        if (m_engineRoot.empty())
        {
            Models::Snapshot failure{};
            failure.Error = L"未找到设备读取引擎（engine 目录）";
            m_dispatcher.TryEnqueue([handler = m_handler, failure]
            {
                if (handler)
                {
                    handler(failure);
                }
            });
            return false;
        }

        SECURITY_ATTRIBUTES attributes{};
        attributes.nLength = sizeof(attributes);
        attributes.bInheritHandle = TRUE;

        HANDLE childIn = nullptr;
        HANDLE parentOut = nullptr;
        HANDLE parentIn = nullptr;
        HANDLE childOut = nullptr;

        if (!CreatePipe(&childIn, &parentIn, &attributes, 0) ||
            !CreatePipe(&parentOut, &childOut, &attributes, 0))
        {
            return false;
        }

        SetHandleInformation(parentIn, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentOut, HANDLE_FLAG_INHERIT, 0);

        std::wstring commandLine = L"\"" + m_engineRoot + L"\\runtime\\python.exe\" -I -B -u \"" +
            m_engineRoot + L"\\server.py\"";
        auto packPath = FindLatestDevicePack();
        if (!packPath.empty())
        {
            commandLine += L" --device-pack \"" + packPath + L"\"";
        }

        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
        startup.wShowWindow = SW_HIDE;
        startup.hStdInput = childIn;
        startup.hStdOutput = childOut;
        startup.hStdError = childOut;

        PROCESS_INFORMATION process{};
        BOOL created = CreateProcessW(nullptr, commandLine.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, m_engineRoot.c_str(), &startup, &process);

        CloseHandle(childIn);
        CloseHandle(childOut);

        if (!created)
        {
            CloseHandle(parentIn);
            CloseHandle(parentOut);
            return false;
        }

        CloseHandle(process.hThread);
        m_process = process.hProcess;
        m_stdin = parentIn;
        m_stdout = parentOut;
        m_readerRunning = true;
        m_reader = std::thread(&EngineClient::ReaderLoop, this, parentOut);
        return true;
    }

    void EngineClient::StopProcess()
    {
        if (m_process != nullptr)
        {
            DWORD exitCode = 0;
            if (GetExitCodeProcess(m_process, &exitCode) && exitCode == STILL_ACTIVE)
            {
                TerminateProcess(m_process, 0);
            }
            CloseHandle(m_process);
            m_process = nullptr;
        }
        if (m_stdin != nullptr)
        {
            CloseHandle(m_stdin);
            m_stdin = nullptr;
        }
        if (m_stdout != nullptr)
        {
            CloseHandle(m_stdout);
            m_stdout = nullptr;
        }
    }

    void EngineClient::Shutdown()
    {
        std::scoped_lock lock(m_processMutex);
        if (m_reader.joinable())
        {
            WriteLine("{\"command\":\"exit\"}");
            if (m_process != nullptr)
            {
                WaitForSingleObject(m_process, 1500);
                DWORD exitCode = 0;
                if (GetExitCodeProcess(m_process, &exitCode) && exitCode == STILL_ACTIVE)
                {
                    TerminateProcess(m_process, 0);
                }
            }
            m_reader.join();
        }
        StopProcess();
    }

    bool EngineClient::WriteLine(std::string const& line)
    {
        std::scoped_lock lock(m_writeMutex);
        if (m_stdin == nullptr)
        {
            return false;
        }
        DWORD written = 0;
        std::string payload = line + "\n";
        return WriteFile(m_stdin, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) != FALSE &&
            written == payload.size();
    }

    void EngineClient::RequestPoll(bool force)
    {
        if (!EnsureStarted())
        {
            return;
        }
        int requestId = ++m_requestId;
        std::string line = "{\"command\":\"poll\",\"requestId\":" + std::to_string(requestId) +
            ",\"generation\":1,\"force\":" + (force ? "true" : "false") + "}";
        WriteLine(line);
    }

    void EngineClient::RequestPollDevice(std::wstring const& deviceId)
    {
        if (!EnsureStarted() || deviceId.empty())
        {
            return;
        }
        int requestId = ++m_requestId;
        std::string line = "{\"command\":\"poll\",\"requestId\":" + std::to_string(requestId) +
            ",\"generation\":1,\"force\":false,\"deviceId\":\"" + winrt::to_string(deviceId) + "\"}";
        WriteLine(line);
    }

    void EngineClient::RequestReady()
    {
        if (!EnsureStarted())
        {
            return;
        }
        int requestId = ++m_requestId;
        std::string line = "{\"command\":\"ready\",\"requestId\":" + std::to_string(requestId) +
            ",\"generation\":1}";
        WriteLine(line);
    }

    void EngineClient::RequestSetDpi(std::wstring const& deviceId, int dpi, int expectedDpi, std::wstring const& targetToken)
    {
        if (!EnsureStarted() || deviceId.empty() || targetToken.empty())
        {
            return;
        }
        int requestId = ++m_requestId;
        std::string line = "{\"command\":\"set_dpi\",\"requestId\":" + std::to_string(requestId) +
            ",\"generation\":1,\"deviceId\":\"" + winrt::to_string(deviceId) +
            "\",\"dpi\":" + std::to_string(dpi) +
            ",\"expectedDpi\":" + std::to_string(expectedDpi) +
            ",\"targetToken\":\"" + winrt::to_string(targetToken) + "\"}";
        WriteLine(line);
    }

    void EngineClient::ReaderLoop(HANDLE readPipe)
    {
        std::string pending;
        std::vector<char> buffer(8192);
        for (;;)
        {
            DWORD read = 0;
            if (!ReadFile(readPipe, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr) || read == 0)
            {
                break;
            }
            pending.append(buffer.data(), read);
            size_t newline = 0;
            while ((newline = pending.find('\n')) != std::string::npos)
            {
                std::string line = pending.substr(0, newline);
                pending.erase(0, newline + 1);
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                HandleSnapshot(line);
            }
            if (pending.size() > 4 * 1024 * 1024)
            {
                pending.clear();
            }
        }
        m_readerRunning = false;
    }

    void EngineClient::HandleSnapshot(std::string const& line)
    {
        if (line.empty())
        {
            return;
        }

        try
        {
            auto json = JsonObject::Parse(winrt::to_hstring(line));
            Models::Snapshot snapshot{};

            snapshot.Error = GetString(json, L"error", L"");
            snapshot.Complete = GetBool(json, L"complete", false);
            snapshot.Ready = GetBool(json, L"ready", false);

            if (json.HasKey(L"devices"))
            {
                for (auto const& item : json.GetNamedArray(L"devices", nullptr))
                {
                    auto object = item.GetObjectW();
                    Models::DeviceInfo device{};
                    device.Id = GetString(object, L"id", L"");
                    device.Name = GetString(object, L"name", L"无线设备");
                    device.Kind = GetString(object, L"kind", L"");
                    device.Transport = GetString(object, L"transport", L"");
                    device.ConnectionState = GetString(object, L"connectionState", L"");
                    device.Online = GetBool(object, L"online", false);
                    device.ChargingKnown = GetBool(object, L"chargingKnown", false);
                    device.Charging = GetBool(object, L"charging", false);
                    device.Approximate = GetBool(object, L"approximate", false);
                    device.Fresh = GetBool(object, L"fresh", false);
                    device.MeasurementState = GetString(object, L"measurementState", L"");
                    device.SourceQuality = GetString(object, L"sourceQuality", L"");
                    device.Provider = GetString(object, L"provider", L"");
                    device.Percent = static_cast<int>(GetNumber(object, L"percent", -1));

                    if (object.HasKey(L"dpi"))
                    {
                        auto dpiValue = object.GetNamedValue(L"dpi");
                        if (dpiValue.ValueType() == JsonValueType::Object)
                        {
                            auto dpi = dpiValue.GetObjectW();
                            device.Dpi.Supported = GetBool(dpi, L"supported", false);
                            device.Dpi.CanSet = GetBool(dpi, L"canSet", false);
                            device.Dpi.Current = static_cast<int>(GetNumber(dpi, L"current", 0));
                            device.Dpi.TargetToken = GetString(dpi, L"targetToken", L"");
                            if (dpi.HasKey(L"stages"))
                            {
                                for (auto const& stage : dpi.GetNamedArray(L"stages", nullptr))
                                {
                                    if (stage.ValueType() == JsonValueType::Number)
                                    {
                                        device.Dpi.Stages.push_back(static_cast<int>(stage.GetNumber()));
                                    }
                                }
                            }
                            if (dpi.HasKey(L"custom"))
                            {
                                auto customValue = dpi.GetNamedValue(L"custom");
                                if (customValue.ValueType() == JsonValueType::Object)
                                {
                                    auto custom = customValue.GetObjectW();
                                    int minimum = static_cast<int>(GetNumber(custom, L"min", 0));
                                    int maximum = static_cast<int>(GetNumber(custom, L"max", 0));
                                    int step = static_cast<int>(GetNumber(custom, L"step", 0));
                                    if (minimum > 0 && maximum > minimum && step > 0)
                                    {
                                        device.Dpi.HasCustom = true;
                                        device.Dpi.CustomMin = minimum;
                                        device.Dpi.CustomMax = maximum;
                                        device.Dpi.CustomStep = step;
                                    }
                                }
                            }
                        }
                    }

                    snapshot.Devices.push_back(std::move(device));
                }
            }

            auto handler = m_handler;
            m_dispatcher.TryEnqueue([handler, snapshot = std::move(snapshot)]
            {
                if (handler)
                {
                    handler(snapshot);
                }
            });
        }
        catch (...)
        {
        }
    }
}
