// SPDX-License-Identifier: MIT
#pragma once

#include <winsock2.h>
#include <windows.h>
#include <mfidl.h>
#include <wrl/client.h>

#include <array>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace tartcam {
inline constexpr DWORD Width = 640;
inline constexpr DWORD Height = 480;
inline constexpr DWORD FramesPerSecond = 15;
inline constexpr DWORD FrameBytes = Width * Height * 3 / 2;

class FrameReader {
public:
    ~FrameReader();
    HRESULT Start(IMFMediaEventQueue* events);
    void Stop();
    HRESULT Request(IUnknown* token);

private:
    void Run(IMFMediaEventQueue* events);

    std::mutex lock_;
    std::condition_variable changed_;
    std::thread worker_;
    bool active_ = false;
    bool requested_ = false;
    std::array<Microsoft::WRL::ComPtr<IUnknown>, 16> tokens_;
    size_t first_ = 0;
    size_t count_ = 0;
};
}
