#include <iostream>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <tlhelp32.h>
#include <string>
#include <sstream>
#include <thread>
#include <mmsystem.h>
#include <fstream>
#include <vector>
#include <wininet.h>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cmath>
#include <cctype>
#include <algorithm>

// ==========================================
// CONFIGURATION STRUCT
// ==========================================
struct RouterConfig {
    int outputDeviceId = -1;
    int sdrInputDeviceId = -1;
    int spectrumInputDeviceId = -1; // -1 = disabled (optional 2nd input)
    std::wstring targetProcess = L"RadioDJ.exe";

    std::string sameFipsList = "000001-000002-000003-000004";
    std::vector<std::string> sdrMatchFips = {"000005", "000006", "000000"};
    std::string originatorId = "STATION1";
    std::string rwtDuration = "0015";
    std::string alertDuration = "0100";
    std::string easTestAudioPath = "Z:\\EAS-TEST.wav";
    std::string ipawsTestAudioPath = "";
    std::string ipawsTestUrl = "http://example.invalid/ipaws_test.txt";

    std::string nwsZones = "ZZC001,ZZC002,ZZC003,ZZC004";
    DWORD pollIntervalMs = 60000;
    DWORD holdPollIntervalMs = 300000;
    std::vector<std::string> yieldKeywords = {"000005", "ZZC005", "COUNTY_A", "000006", "COUNTY_B"};

    int weeklyTestDay = 3; // Wednesday
    int wavTestHour = 12;
    int wavTestMinute = 0;
    int ttsTestHour = 12;
    int ttsTestMinute = 16;
};

RouterConfig g_config;

// ==========================================
// GLOBAL VARIABLES & BUFFERS (AUDIO)
// ==========================================
WAVEFORMATEX wfx = {};
HWAVEOUT hWaveOut = nullptr;

const int NUM_BUFFERS = 4;
const int BUFFER_SAMPLES = 4410;

// SDR (Weather) Hardware & Pipes
HWAVEIN hWaveInSDR = nullptr;
WAVEHDR inHeadersSDR[NUM_BUFFERS];
short inBuffersSDR[NUM_BUFFERS][BUFFER_SAMPLES];
WAVEHDR outHeadersSDR[NUM_BUFFERS];
short outBuffersSDR[NUM_BUFFERS][BUFFER_SAMPLES];
HANDLE hDecoderInputWriteSDR = nullptr;
HANDLE hDecoderOutputReadSDR = nullptr;

// Optional Spectrum (Non-Weather) Hardware & Pipes
std::atomic<bool> g_spectrumEnabled{false};
HWAVEIN hWaveInSpectrum = nullptr;
WAVEHDR inHeadersSpectrum[NUM_BUFFERS];
short inBuffersSpectrum[NUM_BUFFERS][BUFFER_SAMPLES];
WAVEHDR outHeadersSpectrum[NUM_BUFFERS];
short outBuffersSpectrum[NUM_BUFFERS][BUFFER_SAMPLES];
HANDLE hDecoderInputWriteSpectrum = nullptr;
HANDLE hDecoderOutputReadSpectrum = nullptr;

// System States
std::atomic<bool> manualWeatherHold(false);
std::atomic<bool> autoWeatherHold(false);
std::atomic<bool> ipawsIsTalking(false);
std::atomic<bool> sdrIsTalking(false);
std::atomic<bool> spectrumIsTalking(false);

// ==========================================
// CONFIG LOADER (INI)
// ==========================================
static std::string Trim(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) ++start;
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) --end;
    return s.substr(start, end - start);
}

static std::vector<std::string> SplitCsv(const std::string& csv) {
    std::vector<std::string> out;
    std::stringstream ss(csv);
    std::string item;
    while (std::getline(ss, item, ',')) {
        std::string t = Trim(item);
        if (!t.empty()) out.push_back(t);
    }
    return out;
}

static std::wstring ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring ws(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &ws[0], len);
    if (!ws.empty() && ws.back() == L'\0') ws.pop_back();
    return ws;
}

static std::string GetConfigPath() {
    char exePath[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, exePath, MAX_PATH);
    std::string path(exePath);
    size_t slash = path.find_last_of("\\/");
    std::string dir = (slash == std::string::npos) ? "." : path.substr(0, slash);
    return dir + "\\eas_config.ini";
}

bool LoadConfig(RouterConfig& cfg) {
    std::string path = GetConfigPath();
    std::ifstream in(path);
    if (!in.is_open()) {
        in.open("eas_config.ini");
    }
    if (!in.is_open()) {
        std::cerr << "[WARN] eas_config.ini not found; using built-in defaults.\n";
        return false;
    }

    std::string line;
    while (std::getline(in, line)) {
        size_t commentPos = line.find_first_of(";#");
        if (commentPos != std::string::npos) line = line.substr(0, commentPos);
        line = Trim(line);
        if (line.empty() || line.front() == '[') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key = Trim(line.substr(0, eq));
        std::string val = Trim(line.substr(eq + 1));

        if (key == "output_device_id") cfg.outputDeviceId = std::stoi(val);
        else if (key == "sdr_input_device_id") cfg.sdrInputDeviceId = std::stoi(val);
        else if (key == "spectrum_input_device_id") cfg.spectrumInputDeviceId = std::stoi(val);
        else if (key == "target_process") cfg.targetProcess = ToWide(val);
        else if (key == "same_fips_list") {
            std::vector<std::string> parts = SplitCsv(val);
            std::string joined;
            for (size_t i = 0; i < parts.size(); ++i) {
                if (i > 0) joined += "-";
                joined += parts[i];
            }
            if (!joined.empty()) cfg.sameFipsList = joined;
        } else if (key == "sdr_match_fips") {
            auto parts = SplitCsv(val);
            if (!parts.empty()) cfg.sdrMatchFips = parts;
        } else if (key == "originator_id") cfg.originatorId = val;
        else if (key == "rwt_duration") cfg.rwtDuration = val;
        else if (key == "alert_duration") cfg.alertDuration = val;
        else if (key == "eas_test_audio_path" || key == "wav_test_path") cfg.easTestAudioPath = val;
        else if (key == "ipaws_test_audio_path") cfg.ipawsTestAudioPath = val;
        else if (key == "ipaws_test_url") cfg.ipawsTestUrl = val;
        else if (key == "nws_zones") cfg.nwsZones = val;
        else if (key == "poll_interval_ms") cfg.pollIntervalMs = static_cast<DWORD>(std::stoul(val));
        else if (key == "hold_poll_interval_ms") cfg.holdPollIntervalMs = static_cast<DWORD>(std::stoul(val));
        else if (key == "yield_keywords") {
            auto parts = SplitCsv(val);
            if (!parts.empty()) cfg.yieldKeywords = parts;
        } else if (key == "weekly_test_day") cfg.weeklyTestDay = std::stoi(val);
        else if (key == "wav_test_hour") cfg.wavTestHour = std::stoi(val);
        else if (key == "wav_test_minute") cfg.wavTestMinute = std::stoi(val);
        else if (key == "tts_test_hour") cfg.ttsTestHour = std::stoi(val);
        else if (key == "tts_test_minute") cfg.ttsTestMinute = std::stoi(val);
    }

    return true;
}

// ==========================================
// UTILITY: TIMESTAMP, DATES, WEB, EVENT FILTER
// ==========================================
std::string GetTimestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    char buffer[30];
    snprintf(buffer, sizeof(buffer), "[%02d/%02d/%04d %02d:%02d:%02d]",
             st.wMonth, st.wDay, st.wYear, st.wHour, st.wMinute, st.wSecond);
    return std::string(buffer);
}

static void LogTestAudioCheck(const char* configKey, const std::string& path) {
    if (path.empty()) {
        std::cout << GetTimestamp() << " [CONFIG] " << configKey << " is empty (will play nothing).\n";
        return;
    }

    DWORD attrs = GetFileAttributesA(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        std::cout << GetTimestamp() << " [CONFIG] " << configKey << " NOT FOUND on disk: " << path << " (will play nothing).\n";
        return;
    }

    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        std::cout << GetTimestamp() << " [CONFIG] " << configKey << " exists but could not be opened: " << path << "\n";
        return;
    }

    std::streamsize size = file.tellg();
    if (size <= 44) {
        std::cout << GetTimestamp() << " [CONFIG] " << configKey << " exists but is empty/invalid (" << size << " bytes): " << path << "\n";
        return;
    }

    std::cout << GetTimestamp() << " [CONFIG] " << configKey << " OK (" << size << " bytes): " << path << "\n";
}

static void ValidateTestAudioPaths(const RouterConfig& cfg) {
    std::cout << "\n--- TEST AUDIO VALIDATION ---\n";
    LogTestAudioCheck("eas_test_audio_path", cfg.easTestAudioPath);
    LogTestAudioCheck("ipaws_test_audio_path", cfg.ipawsTestAudioPath);
    std::cout << "-----------------------------\n\n";
}

std::string GetJulianDateAndUtc() {
    SYSTEMTIME st;
    GetSystemTime(&st);
    int daysInMonth[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if ((st.wYear % 4 == 0 && st.wYear % 100 != 0) || (st.wYear % 400 == 0)) daysInMonth[1] = 29;

    int julianDay = st.wDay;
    for (int i = 0; i < st.wMonth - 1; ++i) julianDay += daysInMonth[i];

    char buf[20];
    snprintf(buf, sizeof(buf), "%03d%02d%02d", julianDay, st.wHour, st.wMinute);
    return std::string(buf);
}

std::string ExtractJsonValue(const std::string& block, const std::string& key) {
    std::string searchKey = "\"" + key + "\": \"";
    size_t start = block.find(searchKey);
    if (start == std::string::npos) return "";
    start += searchKey.length();

    size_t end = start;
    while (end < block.length()) {
        if (block[end] == '"' && block[end - 1] != '\\') break;
        end++;
    }
    return block.substr(start, end - start);
}

bool IsWeatherEvent(const std::string& code) {
    static const std::vector<std::string> wxCodes = {
        "TOR", "TOA", "SVR", "SVA", "FFW", "FFA", "FLW", "FLA",
        "WSW", "WSA", "BZW", "SPS", "SMW", "HWW", "HWA", "CFW",
        "CFA", "HUW", "HUA", "HIW", "TSW", "TSA", "SVS", "FFS",
        "FLS", "MWS", "RWC", "SQW"
    };
    return std::find(wxCodes.begin(), wxCodes.end(), code) != wxCodes.end();
}

bool MatchesConfiguredFips(const std::string& decodedBuffer) {
    for (const auto& fips : g_config.sdrMatchFips) {
        if (!fips.empty() && decodedBuffer.find(fips) != std::string::npos) return true;
    }
    return false;
}

bool ShouldYieldToHardware(const std::string& upperBlock) {
    for (const auto& kw : g_config.yieldKeywords) {
        std::string upperKw = kw;
        for (char& c : upperKw) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (!upperKw.empty() && upperBlock.find(upperKw) != std::string::npos) return true;
    }
    return false;
}

static bool LaunchSameDecPipe(HANDLE& outReadPipe, HANDLE& inWritePipe, const char* label) {
    SECURITY_ATTRIBUTES saAttr = {sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE hReadIn = nullptr, hWriteIn = nullptr, hReadOut = nullptr, hWriteOut = nullptr;

    CreatePipe(&hReadIn, &hWriteIn, &saAttr, 0);
    SetHandleInformation(hWriteIn, HANDLE_FLAG_INHERIT, 0);
    CreatePipe(&hReadOut, &hWriteOut, &saAttr, 0);
    SetHandleInformation(hReadOut, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si = {};
    PROCESS_INFORMATION pi = {};
    si.cb = sizeof(STARTUPINFOA);
    si.hStdError = hWriteOut;
    si.hStdOutput = hWriteOut;
    si.hStdInput = hReadIn;
    si.dwFlags |= STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    char cmd[] = "samedec.exe --rate 44100";
    if (!CreateProcessA(nullptr, cmd, nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        std::cout << "[ERROR] Could not launch samedec.exe for " << label << "!\n";
        CloseHandle(hReadIn);
        CloseHandle(hWriteIn);
        CloseHandle(hReadOut);
        CloseHandle(hWriteOut);
        return false;
    }

    CloseHandle(hReadIn);
    CloseHandle(hWriteOut);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);

    inWritePipe = hWriteIn;
    outReadPipe = hReadOut;
    return true;
}

// ==========================================
// 1. START DECODERS & OPEN AUDIO
// ==========================================
bool InitializeSystem() {
    if (!LaunchSameDecPipe(hDecoderOutputReadSDR, hDecoderInputWriteSDR, "SDR")) {
        return false;
    }

    wfx.nSamplesPerSec = 44100;
    wfx.wBitsPerSample = 16;
    wfx.nChannels = 1;
    wfx.cbSize = 0;
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nBlockAlign = 2;
    wfx.nAvgBytesPerSec = 88200;

    int numOutDevices = static_cast<int>(waveOutGetNumDevs());
    std::cout << "\n--- AVAILABLE AUDIO OUTPUTS ---\n[-1] Default Windows Device\n";
    for (int i = 0; i < numOutDevices; i++) {
        WAVEOUTCAPS woc;
        waveOutGetDevCaps(i, &woc, sizeof(woc));
        std::cout << "[" << i << "] " << woc.szPname << "\n";
    }

    int outDeviceID = g_config.outputDeviceId;
    if (outDeviceID < -1 || outDeviceID >= numOutDevices) {
        std::cout << "\nEnter the number for your Broadcast Output: ";
        std::cin >> outDeviceID;
    } else {
        std::cout << "\nUsing configured Broadcast Output ID: " << outDeviceID << "\n";
    }

    if (waveOutOpen(&hWaveOut, outDeviceID, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        std::cout << "[ERROR] Failed to open Output device.\n";
        return false;
    }

    int numInDevices = static_cast<int>(waveInGetNumDevs());
    std::cout << "\n--- AVAILABLE AUDIO INPUTS ---\n";
    for (int i = 0; i < numInDevices; i++) {
        WAVEINCAPS wic;
        waveInGetDevCaps(i, &wic, sizeof(wic));
        std::cout << "[" << i << "] " << wic.szPname << "\n";
    }

    int sdrDeviceID = g_config.sdrInputDeviceId;
    if (sdrDeviceID < 0 || sdrDeviceID >= numInDevices) {
        std::cout << "\nEnter the number for your SDR Audio Input (WEATHER): ";
        std::cin >> sdrDeviceID;
    } else {
        std::cout << "\nUsing configured SDR Input ID: " << sdrDeviceID << "\n";
    }

    if (sdrDeviceID < 0 || sdrDeviceID >= numInDevices ||
        waveInOpen(&hWaveInSDR, sdrDeviceID, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
        std::cout << "[ERROR] Invalid SDR Input device selected.\n";
        return false;
    }

    for (int i = 0; i < NUM_BUFFERS; i++) {
        inHeadersSDR[i].lpData = reinterpret_cast<char*>(inBuffersSDR[i]);
        inHeadersSDR[i].dwBufferLength = BUFFER_SAMPLES * sizeof(short);
        inHeadersSDR[i].dwFlags = 0;
        waveInPrepareHeader(hWaveInSDR, &inHeadersSDR[i], sizeof(WAVEHDR));
        waveInAddBuffer(hWaveInSDR, &inHeadersSDR[i], sizeof(WAVEHDR));
    }
    waveInStart(hWaveInSDR);

    // Optional 2nd input for non-weather alerts (-1 disables)
    int specDeviceID = g_config.spectrumInputDeviceId;
    if (specDeviceID >= 0 && specDeviceID < numInDevices) {
        if (LaunchSameDecPipe(hDecoderOutputReadSpectrum, hDecoderInputWriteSpectrum, "Spectrum") &&
            waveInOpen(&hWaveInSpectrum, specDeviceID, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
            for (int i = 0; i < NUM_BUFFERS; i++) {
                inHeadersSpectrum[i].lpData = reinterpret_cast<char*>(inBuffersSpectrum[i]);
                inHeadersSpectrum[i].dwBufferLength = BUFFER_SAMPLES * sizeof(short);
                inHeadersSpectrum[i].dwFlags = 0;
                waveInPrepareHeader(hWaveInSpectrum, &inHeadersSpectrum[i], sizeof(WAVEHDR));
                waveInAddBuffer(hWaveInSpectrum, &inHeadersSpectrum[i], sizeof(WAVEHDR));
            }
            waveInStart(hWaveInSpectrum);
            g_spectrumEnabled = true;
            std::cout << GetTimestamp() << " [OK] Optional Spectrum Input ID " << specDeviceID
                      << " enabled for non-weather alerts.\n";
        } else {
            std::cout << "[WARN] Could not open optional Spectrum Input ID " << specDeviceID
                      << "; continuing without 2nd input.\n";
            g_spectrumEnabled = false;
        }
    } else {
        g_spectrumEnabled = false;
        std::cout << GetTimestamp() << " [INFO] Optional Spectrum Input disabled (spectrum_input_device_id="
                  << specDeviceID << ").\n";
    }

    std::cout << "\n" << GetTimestamp() << " [OK] Audio routing established.\n";
    return true;
}

// ==========================================
// 2. RADIODJ VOLUME CONTROLS
// ==========================================
DWORD GetProcessIdByName(const std::wstring& processName) {
    DWORD processId = 0;
    HANDLE hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnapshot != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe32;
        pe32.dwSize = sizeof(PROCESSENTRY32W);
        if (Process32FirstW(hSnapshot, &pe32)) {
            do {
                if (processName == pe32.szExeFile) {
                    processId = pe32.th32ProcessID;
                    break;
                }
            } while (Process32NextW(hSnapshot, &pe32));
        }
        CloseHandle(hSnapshot);
    }
    return processId;
}

bool SetProcessMuteState(DWORD processId, bool mute) {
    if (processId == 0) return false;
    IMMDeviceEnumerator* pEnumerator = nullptr;
    IMMDeviceCollection* pEndpoints = nullptr;

    CoInitialize(nullptr);
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&pEnumerator)))) {
        CoUninitialize();
        return false;
    }

    if (FAILED(pEnumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &pEndpoints))) {
        pEnumerator->Release();
        CoUninitialize();
        return false;
    }

    UINT deviceCount = 0;
    pEndpoints->GetCount(&deviceCount);

    for (UINT i = 0; i < deviceCount; i++) {
        IMMDevice* pDevice = nullptr;
        if (SUCCEEDED(pEndpoints->Item(i, &pDevice))) {
            IAudioSessionManager2* pSessionManager = nullptr;
            if (SUCCEEDED(pDevice->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                            reinterpret_cast<void**>(&pSessionManager)))) {
                IAudioSessionEnumerator* pSessionEnumerator = nullptr;
                if (SUCCEEDED(pSessionManager->GetSessionEnumerator(&pSessionEnumerator))) {
                    int sessionCount = 0;
                    pSessionEnumerator->GetCount(&sessionCount);

                    for (int j = 0; j < sessionCount; j++) {
                        IAudioSessionControl* pSessionControl = nullptr;
                        IAudioSessionControl2* pSessionControl2 = nullptr;
                        if (SUCCEEDED(pSessionEnumerator->GetSession(j, &pSessionControl))) {
                            if (SUCCEEDED(pSessionControl->QueryInterface(__uuidof(IAudioSessionControl2),
                                                                           reinterpret_cast<void**>(&pSessionControl2)))) {
                                DWORD sessionId = 0;
                                pSessionControl2->GetProcessId(&sessionId);
                                if (sessionId == processId) {
                                    ISimpleAudioVolume* pVolume = nullptr;
                                    if (SUCCEEDED(pSessionControl->QueryInterface(__uuidof(ISimpleAudioVolume),
                                                                                   reinterpret_cast<void**>(&pVolume)))) {
                                        pVolume->SetMasterVolume(mute ? 0.0f : 1.0f, nullptr);
                                        pVolume->Release();
                                    }
                                }
                                pSessionControl2->Release();
                            }
                            pSessionControl->Release();
                        }
                    }
                    pSessionEnumerator->Release();
                }
                pSessionManager->Release();
            }
            pDevice->Release();
        }
    }

    pEndpoints->Release();
    pEnumerator->Release();
    CoUninitialize();
    return true;
}

// ==========================================
// 3. FILE-BACKED TEST AUDIO PLAYBACK
// ==========================================
bool PlayWavFileIfExists(const std::string& wavPath, DWORD targetPid, const char* label) {
    if (wavPath.empty()) {
        std::cout << "\n" << GetTimestamp() << " [" << label << "] No audio path configured; playing nothing.\n";
        return false;
    }

    std::ifstream file(wavPath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        std::cout << "\n" << GetTimestamp() << " [" << label << "] Audio not found (" << wavPath << "); playing nothing.\n";
        return false;
    }

    std::streamsize size = file.tellg();
    if (size <= 44) {
        std::cout << "\n" << GetTimestamp() << " [" << label << "] Audio file empty/invalid (" << wavPath << "); playing nothing.\n";
        return false;
    }

    ipawsIsTalking = true;
    std::cout << "\n" << GetTimestamp() << " [" << label << "] Playing " << wavPath << "...\n";
    SetProcessMuteState(targetPid, true);

    file.seekg(44, std::ios::beg);
    size -= 44;
    std::vector<char> buffer(static_cast<size_t>(size));
    if (file.read(buffer.data(), size)) {
        WAVEHDR hdr = {};
        hdr.lpData = buffer.data();
        hdr.dwBufferLength = static_cast<DWORD>(size);
        waveOutPrepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
        waveOutWrite(hWaveOut, &hdr, sizeof(WAVEHDR));
        while (!(hdr.dwFlags & WHDR_DONE)) Sleep(50);
        waveOutUnprepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
    }
    file.close();

    Sleep(1500);
    std::cout << GetTimestamp() << " [" << label << "] Complete. Unmuting target process...\n";
    SetProcessMuteState(targetPid, false);
    ipawsIsTalking = false;
    return true;
}

// ==========================================
// 4. IPAWS TONE SYNTHESIS & STREAMER
// ==========================================
void PlayAFSKBurst(const std::string& data) {
    const double SAMPLE_RATE = 44100.0;
    const double BAUD = 520.8333;
    const double MARK_FREQ = 1041.6667;
    const double SPACE_FREQ = 1562.5;
    const double SAMPLES_PER_BIT = SAMPLE_RATE / BAUD;

    std::vector<short> audioBuffer;
    double phase = 0.0;
    double exactSampleCount = 0.0;
    int generatedSamples = 0;

    auto addBit = [&](int bit) {
        double freq = (bit == 1) ? MARK_FREQ : SPACE_FREQ;
        double phaseInc = 2.0 * 3.14159265358979323846 * freq / SAMPLE_RATE;
        exactSampleCount += SAMPLES_PER_BIT;
        int targetSamples = static_cast<int>(std::round(exactSampleCount));
        while (generatedSamples < targetSamples) {
            audioBuffer.push_back(static_cast<short>(std::sin(phase) * 32767.0 * 0.8));
            phase += phaseInc;
            generatedSamples++;
        }
    };

    auto addByte = [&](unsigned char b) {
        for (int i = 0; i < 8; ++i) addBit((b >> i) & 1);
    };

    for (int i = 0; i < 16; ++i) addByte(0xAB);
    for (char c : data) addByte(static_cast<unsigned char>(c));
    for (int i = 0; i < static_cast<int>(SAMPLE_RATE); ++i) audioBuffer.push_back(0);

    WAVEHDR hdr = {};
    hdr.lpData = reinterpret_cast<char*>(audioBuffer.data());
    hdr.dwBufferLength = static_cast<DWORD>(audioBuffer.size() * sizeof(short));
    waveOutPrepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
    waveOutWrite(hWaveOut, &hdr, sizeof(WAVEHDR));
    while (!(hdr.dwFlags & WHDR_DONE)) Sleep(10);
    waveOutUnprepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
}

void PlayEasAttentionTone() {
    const int duration = 8;
    const int numSamples = wfx.nSamplesPerSec * duration;
    std::vector<short> toneBuffer(numSamples);
    const double PI = 3.14159265358979323846;

    for (int i = 0; i < numSamples; ++i) {
        double t = static_cast<double>(i) / wfx.nSamplesPerSec;
        double sine1 = std::sin(2.0 * PI * 853.0 * t);
        double sine2 = std::sin(2.0 * PI * 960.0 * t);
        toneBuffer[i] = static_cast<short>((sine1 + sine2) * 0.5 * 32767.0 * 0.8);
    }

    WAVEHDR hdr = {};
    hdr.lpData = reinterpret_cast<char*>(toneBuffer.data());
    hdr.dwBufferLength = static_cast<DWORD>(toneBuffer.size() * sizeof(short));
    waveOutPrepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
    waveOutWrite(hWaveOut, &hdr, sizeof(WAVEHDR));
    while (!(hdr.dwFlags & WHDR_DONE)) Sleep(100);
    waveOutUnprepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
}

void SpeakTextToStream(std::string eventCode, std::string alertText, DWORD rDjPid) {
    ipawsIsTalking = true;

    std::cout << "\n" << GetTimestamp() << " [IPAWS] Generating Digital Voice Audio...\n";
    std::string durationStr = (eventCode == "RWT") ? g_config.rwtDuration : g_config.alertDuration;
    std::string sameHeader = "ZCZC-CIV-" + eventCode + "-" + g_config.sameFipsList + "+" +
                             durationStr + "-" + GetJulianDateAndUtc() + "-" + g_config.originatorId + "-";

    std::string cleanText = alertText;
    auto replaceAll = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = cleanText.find(from, pos)) != std::string::npos) {
            cleanText.replace(pos, from.length(), to);
            pos += to.length();
        }
    };

    replaceAll("<", " ");
    replaceAll(">", " ");
    replaceAll("&", " and ");
    replaceAll("|", " ");
    replaceAll("$", " ");
    replaceAll("\\n", " ");
    replaceAll("\\\"", "");
    replaceAll("'", "");
    replaceAll("\"", "");
    replaceAll("\n", " ");
    replaceAll("\r", " ");
    replaceAll("[PAUSE]", "'); $pb.AppendBreak([TimeSpan]::FromMilliseconds(2500)); $pb.AppendText('");

    std::string psCommand =
        "powershell -Command \"Add-Type -AssemblyName System.Speech; "
        "$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer; "
        "$synth.Rate = -1; "
        "$fmt = New-Object System.Speech.AudioFormat.SpeechAudioFormatInfo(44100, "
        "[System.Speech.AudioFormat.AudioBitsPerSample]::Sixteen, "
        "[System.Speech.AudioFormat.AudioChannel]::Mono); "
        "$synth.SetOutputToWaveFile('Z:\\IPAWS-TEMP.wav', $fmt); "
        "$pb = New-Object System.Speech.Synthesis.PromptBuilder; "
        "$pb.AppendText('" + cleanText + "'); "
        "$synth.Speak($pb); $synth.Dispose();\"";

    std::system(psCommand.c_str());
    SetProcessMuteState(rDjPid, true);

    std::cout << GetTimestamp() << " [IPAWS] Transmitting SAME Data Bursts (" << eventCode << ")...\n";
    for (int i = 0; i < 3; i++) PlayAFSKBurst(sameHeader);

    std::cout << GetTimestamp() << " [IPAWS] Transmitting 8-Second Attention Tone...\n";
    PlayEasAttentionTone();

    std::cout << GetTimestamp() << " [IPAWS] Reading Alert Voice to Stream...\n";
    std::ifstream file("Z:\\IPAWS-TEMP.wav", std::ios::binary | std::ios::ate);
    if (file) {
        std::streamsize size = file.tellg();
        file.seekg(44, std::ios::beg);
        size -= 44;
        if (size > 0) {
            std::vector<char> buffer(static_cast<size_t>(size));
            if (file.read(buffer.data(), size)) {
                WAVEHDR hdr = {};
                hdr.lpData = buffer.data();
                hdr.dwBufferLength = static_cast<DWORD>(size);
                waveOutPrepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
                waveOutWrite(hWaveOut, &hdr, sizeof(WAVEHDR));
                while (!(hdr.dwFlags & WHDR_DONE)) Sleep(50);
                waveOutUnprepareHeader(hWaveOut, &hdr, sizeof(WAVEHDR));
            }
        }
        file.close();
        std::remove("Z:\\IPAWS-TEMP.wav");
    }

    std::cout << GetTimestamp() << " [IPAWS] Transmitting End-of-Message (EOM) Bursts...\n";
    for (int i = 0; i < 3; i++) PlayAFSKBurst("NNNN");

    Sleep(1500);
    std::cout << GetTimestamp() << " [EAS END] Alert complete. Unmuting target process...\n";
    SetProcessMuteState(rDjPid, false);
    ipawsIsTalking = false;
}

// ==========================================
// 5. SCHEDULE AND HOTKEYS LOOP
// ==========================================
void ScheduleAndHotkeysLoop() {
    bool rwtWavPlayedThisWeek = false;
    bool rwtIpawsPlayedThisWeek = false;
    bool f8WasPressed = false;

    while (true) {
        bool holdActive = manualWeatherHold || autoWeatherHold;
        bool otherActive = ipawsIsTalking || sdrIsTalking || (g_spectrumEnabled && spectrumIsTalking);
        SYSTEMTIME st;
        GetLocalTime(&st);

        if (GetAsyncKeyState(VK_F8) & 0x8000) {
            if (!f8WasPressed) {
                manualWeatherHold = !manualWeatherHold;
                std::cout << "\n" << GetTimestamp() << " [SYSTEM] MANUAL WEATHER HOLD TOGGLED: "
                          << (manualWeatherHold ? "ON" : "OFF") << "\n";
                f8WasPressed = true;
            }
        } else {
            f8WasPressed = false;
        }

        if (st.wDayOfWeek == g_config.weeklyTestDay) {
            if (st.wHour == g_config.wavTestHour && st.wMinute == g_config.wavTestMinute) {
                if (!rwtWavPlayedThisWeek && !holdActive && !otherActive) {
                    DWORD targetPid = GetProcessIdByName(g_config.targetProcess);
                    std::thread([=]() {
                        PlayWavFileIfExists(g_config.easTestAudioPath, targetPid, "EAS TEST");
                    }).detach();
                    rwtWavPlayedThisWeek = true;
                }
            }
            if (st.wHour == g_config.ttsTestHour && st.wMinute == g_config.ttsTestMinute) {
                if (!rwtIpawsPlayedThisWeek && !holdActive && !otherActive) {
                    DWORD targetPid = GetProcessIdByName(g_config.targetProcess);
                    std::thread([=]() {
                        PlayWavFileIfExists(g_config.ipawsTestAudioPath, targetPid, "IPAWS TEST");
                    }).detach();
                    rwtIpawsPlayedThisWeek = true;
                }
            }
        } else {
            rwtWavPlayedThisWeek = false;
            rwtIpawsPlayedThisWeek = false;
        }

        if (GetAsyncKeyState(VK_F6) & 0x8000) {
            if (!otherActive && !holdActive) {
                DWORD targetPid = GetProcessIdByName(g_config.targetProcess);
                std::thread([=]() {
                    PlayWavFileIfExists(g_config.easTestAudioPath, targetPid, "EAS TEST");
                }).detach();
                Sleep(1000);
            }
        }

        if (GetAsyncKeyState(VK_F7) & 0x8000) {
            if (!otherActive && !holdActive) {
                DWORD targetPid = GetProcessIdByName(g_config.targetProcess);
                std::thread([=]() {
                    PlayWavFileIfExists(g_config.ipawsTestAudioPath, targetPid, "IPAWS TEST");
                }).detach();
                Sleep(1000);
            }
        }

        Sleep(50);
    }
}

// ==========================================
// 6. IPAWS ALERT SNIPER THREAD
// ==========================================
void IpawsPollingLoop() {
    std::vector<std::string> playedHeadlines;
    std::string nwsApiUrl = "https://api.weather.gov/alerts/active?zone=" + g_config.nwsZones;

    while (true) {
        if (!ipawsIsTalking && !sdrIsTalking && (!g_spectrumEnabled || !spectrumIsTalking)) {
            HINTERNET hInternet = InternetOpenA("EAS_Router/1.0", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
            if (hInternet) {
                HINTERNET hConnect = InternetOpenUrlA(hInternet, nwsApiUrl.c_str(), nullptr, 0,
                                                      INTERNET_FLAG_RELOAD | INTERNET_FLAG_SECURE, 0);
                if (hConnect) {
                    std::string jsonResponse;
                    char buffer[4096];
                    DWORD bytesRead;
                    while (InternetReadFile(hConnect, buffer, sizeof(buffer), &bytesRead) && bytesRead > 0) {
                        jsonResponse.append(buffer, bytesRead);
                    }
                    InternetCloseHandle(hConnect);

                    size_t featureStart = 0;
                    while ((featureStart = jsonResponse.find("\"type\": \"Feature\"", featureStart)) != std::string::npos) {
                        size_t nextFeature = jsonResponse.find("\"type\": \"Feature\"", featureStart + 15);
                        size_t blockEnd = (nextFeature == std::string::npos) ? jsonResponse.length() : nextFeature;
                        std::string featureBlock = jsonResponse.substr(featureStart, blockEnd - featureStart);
                        featureStart = blockEnd;

                        std::string eventName = ExtractJsonValue(featureBlock, "event");
                        std::string messageType = ExtractJsonValue(featureBlock, "messageType");
                        std::string headline = ExtractJsonValue(featureBlock, "headline");
                        std::string description = ExtractJsonValue(featureBlock, "description");

                        if (eventName.empty() || messageType != "Alert") continue;
                        if (headline.empty()) headline = eventName + " - " + description.substr(0, 50);

                        bool isTargetEvent = (eventName == "Severe Thunderstorm Warning" ||
                                              eventName == "Tornado Warning" ||
                                              eventName == "Flash Flood Warning");
                        if (!isTargetEvent) continue;

                        if (std::find(playedHeadlines.begin(), playedHeadlines.end(), headline) != playedHeadlines.end()) {
                            continue;
                        }

                        std::string upperBlock = featureBlock;
                        for (char& c : upperBlock) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                        if (ShouldYieldToHardware(upperBlock)) {
                            std::cout << "\n" << GetTimestamp() << " [IPAWS] Yielding to Hardware feed...\n";
                            playedHeadlines.push_back(headline);
                            if (playedHeadlines.size() > 50) playedHeadlines.erase(playedHeadlines.begin());
                            continue;
                        }

                        playedHeadlines.push_back(headline);
                        if (playedHeadlines.size() > 50) playedHeadlines.erase(playedHeadlines.begin());

                        std::string easCode = "CEM";
                        if (eventName == "Severe Thunderstorm Warning") easCode = "SVR";
                        else if (eventName == "Tornado Warning") easCode = "TOR";
                        else if (eventName == "Flash Flood Warning") easCode = "FFW";

                        DWORD rDjPid = GetProcessIdByName(g_config.targetProcess);
                        std::string fullBroadcastText = headline + "... " + description;
                        std::thread([=]() { SpeakTextToStream(easCode, fullBroadcastText, rDjPid); }).detach();
                        break;
                    }
                }
                InternetCloseHandle(hInternet);
            }
        }
        Sleep(g_config.pollIntervalMs);
    }
}

// ==========================================
// 7. PRECISION AUTO WEATHER HOLD SCANNER
// ==========================================
void AutoWeatherHoldLoop() {
    std::string nwsApiUrl = "https://api.weather.gov/alerts/active?zone=" + g_config.nwsZones;
    bool lastHoldState = false;

    while (true) {
        bool threatFound = false;
        HINTERNET hInternet = InternetOpenA("EAS_Router/1.0", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
        if (hInternet) {
            HINTERNET hConnectApi = InternetOpenUrlA(hInternet, nwsApiUrl.c_str(), nullptr, 0,
                                                         INTERNET_FLAG_RELOAD | INTERNET_FLAG_SECURE, 0);
            if (hConnectApi) {
                std::string jsonResponse;
                char buffer[4096];
                DWORD bytesRead;
                while (InternetReadFile(hConnectApi, buffer, sizeof(buffer), &bytesRead) && bytesRead > 0) {
                    jsonResponse.append(buffer, bytesRead);
                }
                InternetCloseHandle(hConnectApi);

                size_t featureStart = 0;
                while ((featureStart = jsonResponse.find("\"type\": \"Feature\"", featureStart)) != std::string::npos) {
                    size_t nextFeature = jsonResponse.find("\"type\": \"Feature\"", featureStart + 15);
                    size_t blockEnd = (nextFeature == std::string::npos) ? jsonResponse.length() : nextFeature;
                    std::string featureBlock = jsonResponse.substr(featureStart, blockEnd - featureStart);
                    featureStart = blockEnd;

                    std::string upperEvent = ExtractJsonValue(featureBlock, "event");
                    for (char& c : upperEvent) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                    if (upperEvent.find("SEVERE THUNDERSTORM") != std::string::npos ||
                        upperEvent.find("TORNADO") != std::string::npos ||
                        upperEvent.find("FLASH FLOOD") != std::string::npos) {
                        threatFound = true;
                        break;
                    }
                }
            }
            InternetCloseHandle(hInternet);
        }

        autoWeatherHold = threatFound;
        if (autoWeatherHold != lastHoldState) {
            std::cout << "\n" << GetTimestamp() << " [SYSTEM] AUTO-WEATHER HOLD is now "
                      << (autoWeatherHold ? "ON" : "OFF") << "\n";
            lastHoldState = autoWeatherHold;
        }

        Sleep(g_config.holdPollIntervalMs);
    }
}

// ==========================================
// 8. SDR ROUTING LOOP (WEATHER)
// ==========================================
void SdrAudioRoutingLoop() {
    int curBuf = 0;
    std::string decoderBuffer;

    while (true) {
        if (inHeadersSDR[curBuf].dwFlags & WHDR_DONE) {
            DWORD written;
            WriteFile(hDecoderInputWriteSDR, inHeadersSDR[curBuf].lpData, inHeadersSDR[curBuf].dwBufferLength, &written, nullptr);

            if (sdrIsTalking) {
                memcpy(outBuffersSDR[curBuf], inBuffersSDR[curBuf], BUFFER_SAMPLES * sizeof(short));
                outHeadersSDR[curBuf].lpData = reinterpret_cast<char*>(outBuffersSDR[curBuf]);
                outHeadersSDR[curBuf].dwBufferLength = BUFFER_SAMPLES * sizeof(short);
                outHeadersSDR[curBuf].dwFlags = 0;
                waveOutPrepareHeader(hWaveOut, &outHeadersSDR[curBuf], sizeof(WAVEHDR));
                waveOutWrite(hWaveOut, &outHeadersSDR[curBuf], sizeof(WAVEHDR));
            }

            inHeadersSDR[curBuf].dwFlags = 0;
            waveInPrepareHeader(hWaveInSDR, &inHeadersSDR[curBuf], sizeof(WAVEHDR));
            waveInAddBuffer(hWaveInSDR, &inHeadersSDR[curBuf], sizeof(WAVEHDR));
            curBuf = (curBuf + 1) % NUM_BUFFERS;
        }

        DWORD bytesAvailable = 0;
        PeekNamedPipe(hDecoderOutputReadSDR, nullptr, 0, nullptr, &bytesAvailable, nullptr);
        if (bytesAvailable > 0) {
            char outBuf[256];
            DWORD bytesRead = 0;
            ReadFile(hDecoderOutputReadSDR, outBuf, sizeof(outBuf) - 1, &bytesRead, nullptr);
            outBuf[bytesRead] = '\0';

            if (ipawsIsTalking || (g_spectrumEnabled && spectrumIsTalking)) {
                decoderBuffer.clear();
            } else {
                decoderBuffer += outBuf;
                if (decoderBuffer.find("ZCZC") != std::string::npos &&
                    decoderBuffer.find("+") != std::string::npos && !sdrIsTalking) {
                    std::string eventCode = "UNKNOWN";
                    size_t zczcPos = decoderBuffer.find("ZCZC");
                    if (zczcPos + 12 <= decoderBuffer.length()) eventCode = decoderBuffer.substr(zczcPos + 9, 3);

                    if (MatchesConfiguredFips(decoderBuffer) && IsWeatherEvent(eventCode)) {
                        sdrIsTalking = true;
                        SetProcessMuteState(GetProcessIdByName(g_config.targetProcess), true);
                        std::cout << "\n" << GetTimestamp() << " [SDR] Weather match [" << eventCode << "].\n";
                    }
                    decoderBuffer.clear();
                }

                if (decoderBuffer.find("NNNN") != std::string::npos) {
                    if (sdrIsTalking) {
                        Sleep(1500);
                        SetProcessMuteState(GetProcessIdByName(g_config.targetProcess), false);
                        sdrIsTalking = false;
                    }
                    decoderBuffer.clear();
                }
            }
        }
        Sleep(1);
    }
}

// ==========================================
// 9. OPTIONAL SPECTRUM ROUTING LOOP (NON-WEATHER)
// ==========================================
void SpectrumAudioRoutingLoop() {
    if (!g_spectrumEnabled) return;

    int curBuf = 0;
    std::string decoderBuffer;

    while (true) {
        if (inHeadersSpectrum[curBuf].dwFlags & WHDR_DONE) {
            DWORD written;
            WriteFile(hDecoderInputWriteSpectrum, inHeadersSpectrum[curBuf].lpData,
                      inHeadersSpectrum[curBuf].dwBufferLength, &written, nullptr);

            if (spectrumIsTalking) {
                memcpy(outBuffersSpectrum[curBuf], inBuffersSpectrum[curBuf], BUFFER_SAMPLES * sizeof(short));
                outHeadersSpectrum[curBuf].lpData = reinterpret_cast<char*>(outBuffersSpectrum[curBuf]);
                outHeadersSpectrum[curBuf].dwBufferLength = BUFFER_SAMPLES * sizeof(short);
                outHeadersSpectrum[curBuf].dwFlags = 0;
                waveOutPrepareHeader(hWaveOut, &outHeadersSpectrum[curBuf], sizeof(WAVEHDR));
                waveOutWrite(hWaveOut, &outHeadersSpectrum[curBuf], sizeof(WAVEHDR));
            }

            inHeadersSpectrum[curBuf].dwFlags = 0;
            waveInPrepareHeader(hWaveInSpectrum, &inHeadersSpectrum[curBuf], sizeof(WAVEHDR));
            waveInAddBuffer(hWaveInSpectrum, &inHeadersSpectrum[curBuf], sizeof(WAVEHDR));
            curBuf = (curBuf + 1) % NUM_BUFFERS;
        }

        DWORD bytesAvailable = 0;
        PeekNamedPipe(hDecoderOutputReadSpectrum, nullptr, 0, nullptr, &bytesAvailable, nullptr);
        if (bytesAvailable > 0) {
            char outBuf[256];
            DWORD bytesRead = 0;
            ReadFile(hDecoderOutputReadSpectrum, outBuf, sizeof(outBuf) - 1, &bytesRead, nullptr);
            outBuf[bytesRead] = '\0';

            if (ipawsIsTalking || sdrIsTalking) {
                decoderBuffer.clear();
            } else {
                decoderBuffer += outBuf;
                if (decoderBuffer.find("ZCZC") != std::string::npos &&
                    decoderBuffer.find("+") != std::string::npos && !spectrumIsTalking) {
                    std::string eventCode = "UNKNOWN";
                    size_t zczcPos = decoderBuffer.find("ZCZC");
                    if (zczcPos + 12 <= decoderBuffer.length()) eventCode = decoderBuffer.substr(zczcPos + 9, 3);

                    if (MatchesConfiguredFips(decoderBuffer) && !IsWeatherEvent(eventCode)) {
                        spectrumIsTalking = true;
                        SetProcessMuteState(GetProcessIdByName(g_config.targetProcess), true);
                        std::cout << "\n" << GetTimestamp() << " [SPECTRUM] Non-weather match [" << eventCode << "].\n";
                    }
                    decoderBuffer.clear();
                }

                if (decoderBuffer.find("NNNN") != std::string::npos) {
                    if (spectrumIsTalking) {
                        Sleep(1500);
                        SetProcessMuteState(GetProcessIdByName(g_config.targetProcess), false);
                        spectrumIsTalking = false;
                    }
                    decoderBuffer.clear();
                }
            }
        }
        Sleep(1);
    }
}

// ==========================================
// 10. ENTRY POINT
// ==========================================
int main() {
    LoadConfig(g_config);

    std::cout << "========================================\n"
              << "      STARTING HYBRID EAS ROUTER        \n"
              << "========================================\n\n";

    ValidateTestAudioPaths(g_config);

    if (!InitializeSystem()) return 1;

    std::thread scheduleThread(ScheduleAndHotkeysLoop);
    std::thread sdrThread(SdrAudioRoutingLoop);
    std::thread ipawsThread(IpawsPollingLoop);
    std::thread autoHoldThread(AutoWeatherHoldLoop);

    if (g_spectrumEnabled) {
        std::thread spectrumThread(SpectrumAudioRoutingLoop);
        spectrumThread.join();
    }

    scheduleThread.join();
    sdrThread.join();
    ipawsThread.join();
    autoHoldThread.join();
    return 0;
}
