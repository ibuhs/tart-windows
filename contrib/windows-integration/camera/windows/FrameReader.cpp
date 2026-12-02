// SPDX-License-Identifier: MIT
#include "FrameReader.h"

#include <mfapi.h>
#include <mferror.h>

#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <new>
#include <utility>

namespace tartcam {
namespace {
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Frame = std::array<BYTE, FrameBytes>;

constexpr unsigned short Port = 47837;
constexpr char Greeting[] = "TARTCAM1\n";
constexpr auto SampleInterval = 1s / static_cast<double>(FramesPerSecond);
constexpr LONGLONG SampleDuration = 10000000 / FramesPerSecond;

class LoopbackFrames {
public:
    explicit LoopbackFrames(Frame* frames)
        : incoming_(&frames[0]), latest_(&frames[1]) {}

    ~LoopbackFrames() { Disconnect(); }

    const Frame* Latest(Clock::time_point now) const {
        return ready_ && now - lastFrame_ < 500ms ? latest_ : nullptr;
    }

    void Advance(Clock::time_point now) {
        if (socket_ == INVALID_SOCKET) {
            if (now < nextAttempt_) return;
            nextAttempt_ = now + 250ms;
            if (!Connect(now)) {
                Disconnect();
                return;
            }
        }

        if (now - lastProgress_ > 1s) {
            Disconnect();
            return;
        }

        if (connecting_ && !FinishConnect()) return;
        while (helloSent_ < sizeof(Greeting) - 1) {
            int written = send(socket_, Greeting + helloSent_,
                               static_cast<int>(sizeof(Greeting) - 1 - helloSent_), 0);
            if (written <= 0) {
                if (written == 0 || WSAGetLastError() != WSAEWOULDBLOCK) Disconnect();
                return;
            }
            helloSent_ += written;
            lastProgress_ = now;
        }

        // Bound work each iteration to keep cancellation and sample delivery responsive.
        for (unsigned attempt = 0; attempt < 8; ++attempt) {
            int received = recv(socket_, reinterpret_cast<char*>(incoming_->data() + frameUsed_),
                                static_cast<int>(FrameBytes - frameUsed_), 0);
            if (received <= 0) {
                if (received == 0 || WSAGetLastError() != WSAEWOULDBLOCK) Disconnect();
                return;
            }
            lastProgress_ = now;
            frameUsed_ += received;
            if (frameUsed_ == FrameBytes) {
                std::swap(incoming_, latest_);
                frameUsed_ = 0;
                ready_ = true;
                lastFrame_ = now;
            }
        }
    }

private:
    bool Connect(Clock::time_point now) {
        socket_ = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
        if (socket_ == INVALID_SOCKET) return false;

        u_long nonblocking = 1;
        if (ioctlsocket(socket_, FIONBIO, &nonblocking) == SOCKET_ERROR) return false;

        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(Port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        lastProgress_ = now;
        if (connect(socket_, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0)
            return true;

        connecting_ = WSAGetLastError() == WSAEWOULDBLOCK;
        return connecting_;
    }

    bool FinishConnect() {
        fd_set writable;
        fd_set failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(socket_, &writable);
        FD_SET(socket_, &failed);
        timeval immediate{};
        int status = select(0, nullptr, &writable, &failed, &immediate);
        if (status == 0) return false;
        int error = 0;
        int length = sizeof(error);
        if (status == SOCKET_ERROR ||
            getsockopt(socket_, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error) {
            Disconnect();
            return false;
        }
        connecting_ = false;
        return true;
    }

    void Disconnect() {
        if (socket_ != INVALID_SOCKET) closesocket(socket_);
        socket_ = INVALID_SOCKET;
        connecting_ = false;
        ready_ = false;
        helloSent_ = 0;
        frameUsed_ = 0;
    }

    Frame* incoming_;
    Frame* latest_;
    SOCKET socket_ = INVALID_SOCKET;
    Clock::time_point nextAttempt_{};
    Clock::time_point lastProgress_{};
    Clock::time_point lastFrame_{};
    size_t helloSent_ = 0;
    size_t frameUsed_ = 0;
    bool connecting_ = false;
    bool ready_ = false;
};

void SetOfflineImage(Frame& frame) {
    for (DWORD y = 0; y < Height; ++y) {
        for (DWORD x = 0; x < Width; ++x) {
            frame[y * Width + x] = static_cast<BYTE>(28 + (((x + y) / 48) % 2) * 16);
        }
    }
    std::memset(frame.data() + Width * Height, 128, FrameBytes - Width * Height);
}

HRESULT Publish(IMFMediaEventQueue* events, const Frame& frame, IUnknown* token) {
    ComPtr<IMFSample> sample;
    HRESULT hr = MFCreateSample(&sample);
    if (FAILED(hr)) return hr;

    ComPtr<IMFMediaBuffer> buffer;
    hr = MFCreate2DMediaBuffer(Width, Height, MFVideoFormat_NV12.Data1, FALSE, &buffer);
    if (FAILED(hr)) return hr;

    ComPtr<IMF2DBuffer> plane;
    hr = buffer.As(&plane);
    if (FAILED(hr)) return hr;
    hr = plane->ContiguousCopyFrom(frame.data(), FrameBytes);
    if (FAILED(hr)) return hr;
    hr = buffer->SetCurrentLength(FrameBytes);
    if (FAILED(hr)) return hr;

    if (FAILED(hr = sample->AddBuffer(buffer.Get())) ||
        FAILED(hr = sample->SetSampleTime(MFGetSystemTime())) ||
        FAILED(hr = sample->SetSampleDuration(SampleDuration)))
        return hr;

    if (token && FAILED(hr = sample->SetUnknown(MFSampleExtension_Token, token))) return hr;
    return events->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample.Get());
}
}

FrameReader::~FrameReader() { Stop(); }

HRESULT FrameReader::Start(IMFMediaEventQueue* events) {
    std::lock_guard guard(lock_);
    if (active_) return S_OK;
    active_ = true;
    requested_ = false;
    try {
        worker_ = std::thread([this, queue = ComPtr<IMFMediaEventQueue>(events)] { Run(queue.Get()); });
    } catch (...) {
        active_ = false;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

void FrameReader::Stop() {
    std::array<ComPtr<IUnknown>, 16> abandoned;
    {
        std::lock_guard guard(lock_);
        active_ = false;
        tokens_.swap(abandoned);
        first_ = 0;
        count_ = 0;
    }
    changed_.notify_one();
    if (worker_.joinable()) worker_.join();
}

HRESULT FrameReader::Request(IUnknown* token) {
    {
        std::lock_guard guard(lock_);
        if (!active_) return MF_E_INVALIDREQUEST;
        if (count_ == tokens_.size()) return MF_E_NOTACCEPTING;
        tokens_[(first_ + count_) % tokens_.size()] = token;
        ++count_;
        requested_ = true;
    }
    changed_.notify_one();
    return S_OK;
}

void FrameReader::Run(IMFMediaEventQueue* events) {
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    WSADATA wsa{};
    const bool winsock = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    {
        std::unique_ptr<Frame[]> frames(new (std::nothrow) Frame[3]);
        if (!frames) {
            events->QueueEventParamVar(MEError, GUID_NULL, E_OUTOFMEMORY, nullptr);
        } else {
            LoopbackFrames peer(frames.get());
            const Frame& offline = frames[2];
            SetOfflineImage(frames[2]);
            auto nextSample = Clock::now();

            for (;;) {
                ComPtr<IUnknown> token;
                Clock::time_point now;
                bool take = false;
                {
                    std::unique_lock guard(lock_);
                    changed_.wait(guard, [this] { return !active_ || requested_; });
                    if (!active_) break;
                    now = Clock::now();
                    if (count_ && now >= nextSample) {
                        token = std::move(tokens_[first_]);
                        first_ = (first_ + 1) % tokens_.size();
                        --count_;
                        take = true;
                    }
                }

                if (winsock) peer.Advance(now);
                if (take) {
                    const Frame* online = peer.Latest(now);
                    HRESULT hr = Publish(events, online ? *online : offline, token.Get());
                    if (FAILED(hr)) events->QueueEventParamVar(MEError, GUID_NULL, hr, nullptr);
                    const auto interval = std::chrono::duration_cast<Clock::duration>(SampleInterval);
                    nextSample += interval;
                    if (nextSample <= now) nextSample = now + interval;
                }
                std::unique_lock guard(lock_);
                if (active_) changed_.wait_for(guard, 5ms);
                if (!active_) break;
            }
        }
    }
    if (winsock) WSACleanup();
    if (SUCCEEDED(initialized)) CoUninitialize();
}
}
