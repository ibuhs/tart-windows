#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mfvirtualcamera.h>
#include <wrl/client.h>

#include <cstdio>
#include <cwchar>
#include <new>
#include <utility>
#include <vector>

#include "frame-verification.h"

using Microsoft::WRL::ComPtr;
using namespace TartCamera;

namespace {
constexpr wchar_t CameraName[] = L"Tart Camera";
constexpr wchar_t SourceId[] = L"{BA16E73B-923C-4AA4-9A38-A1AD6FAF5716}";

int Failure(const char* stage, HRESULT status)
{
    std::printf("{\"status\":\"error\",\"stage\":\"%s\",\"hresult\":\"0x%08X\"}\n", stage,
                static_cast<unsigned>(status));
    return 1;
}

class MediaFoundation {
public:
    HRESULT Start()
    {
        auto result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(result)) return result;
        comReady_ = true;
        result = MFStartup(MF_VERSION, MFSTARTUP_FULL);
        mfReady_ = SUCCEEDED(result);
        return result;
    }

    ~MediaFoundation()
    {
        if (mfReady_) MFShutdown();
        if (comReady_) CoUninitialize();
    }

private:
    bool comReady_ = false;
    bool mfReady_ = false;
};

bool IsNativeConsole()
{
    DWORD session = 0;
    return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session != 0 &&
           session == WTSGetActiveConsoleSessionId();
}

bool IsCameraName(const wchar_t* name)
{
    if (name == nullptr) return false;
    // Windows adds a suffix to the friendly name when it publishes this camera.
    return _wcsicmp(name, L"Tart Camera (Windows Virtual Camera)") == 0 ||
           _wcsicmp(name, L"Tart Camera Windows Virtual Camera") == 0;
}

HRESULT FindCamera(ComPtr<IMFActivate>& camera)
{
    ComPtr<IMFAttributes> filter;
    auto result = MFCreateAttributes(filter.GetAddressOf(), 1);
    if (FAILED(result)) return result;
    result = filter->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                             MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    if (FAILED(result)) return result;

    IMFActivate** entries = nullptr;
    UINT32 count = 0;
    result = MFEnumDeviceSources(filter.Get(), &entries, &count);
    if (FAILED(result)) return result;

    unsigned matches = 0;
    for (UINT32 index = 0; index < count; ++index) {
        wchar_t* name = nullptr;
        UINT32 nameLength = 0;
        if (SUCCEEDED(entries[index]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
                                                        &name, &nameLength)) && IsCameraName(name)) {
            ++matches;
            camera = entries[index];
        }
        CoTaskMemFree(name);
        entries[index]->Release();
    }
    CoTaskMemFree(entries);
    if (matches != 1) camera.Reset();
    return matches > 1 ? HRESULT_FROM_WIN32(ERROR_DUP_NAME) : (matches == 1 ? S_OK : S_FALSE);
}

int RegisterOrRemove(bool remove)
{
    ComPtr<IMFVirtualCamera> camera;
    auto result = MFCreateVirtualCamera(MFVirtualCameraType_SoftwareCameraSource,
        MFVirtualCameraLifetime_System, MFVirtualCameraAccess_CurrentUser, CameraName, SourceId,
        nullptr, 0, camera.GetAddressOf());
    if (FAILED(result)) return Failure("MFCreateVirtualCamera", result);

    result = remove ? camera->Remove() : camera->Start(nullptr);
    if (remove && (result == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) || result == MF_E_NOT_FOUND)) {
        std::puts("{\"status\":\"already_removed\"}");
        return 0;
    }
    if (FAILED(result)) return Failure(remove ? "Remove" : "Start", result);

    result = camera->Shutdown();
    if (FAILED(result)) return Failure("ShutdownVirtualCamera", result);
    std::puts(remove ? "{\"status\":\"removed\"}" :
                       "{\"status\":\"registered\",\"scope\":\"current_user\",\"lifetime\":\"system\"}");
    return 0;
}

HRESULT CheckNativeFormat(IMFMediaType* type)
{
    GUID major{}, format{};
    UINT32 width = 0, height = 0, numerator = 0, denominator = 0;
    if (FAILED(type->GetGUID(MF_MT_MAJOR_TYPE, &major)) ||
        FAILED(type->GetGUID(MF_MT_SUBTYPE, &format)) ||
        FAILED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height)) ||
        FAILED(MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &numerator, &denominator)) ||
        major != MFMediaType_Video || format != MFVideoFormat_NV12 ||
        width != Width || height != Height || denominator == 0 ||
        numerator != static_cast<std::uint64_t>(denominator) * FramesPerSecond) {
        return MF_E_INVALIDMEDIATYPE;
    }
    return S_OK;
}

HRESULT ChooseFormat(IMFSourceReader* reader, LONG& stride)
{
    auto result = reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
    if (FAILED(result)) return result;
    result = reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (FAILED(result)) return result;
    for (DWORD index = 0; index < 64; ++index) {
        ComPtr<IMFMediaType> type;
        result = reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, index,
                                            type.GetAddressOf());
        if (result == MF_E_NO_MORE_TYPES) return MF_E_INVALIDMEDIATYPE;
        if (FAILED(result)) return result;
        if (FAILED(CheckNativeFormat(type.Get()))) continue;

        result = reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, type.Get());
        if (FAILED(result)) return result;
        type.Reset();
        result = reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, type.GetAddressOf());
        if (FAILED(result)) return result;
        result = CheckNativeFormat(type.Get());
        if (FAILED(result)) return result;
        UINT32 defaultStride = 0;
        if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE, &defaultStride))) {
            if (defaultStride < Width || defaultStride > 16384) return MF_E_INVALIDMEDIATYPE;
            stride = static_cast<LONG>(defaultStride);
        } else {
            stride = static_cast<LONG>(Width);
        }
        return S_OK;
    }
    return MF_E_INVALIDMEDIATYPE;
}

HRESULT ReadFrame(IMFSample* sample, LONG stride, std::vector<std::uint8_t>& frame)
{
    ComPtr<IMFMediaBuffer> buffer;
    auto result = sample->ConvertToContiguousBuffer(buffer.GetAddressOf());
    if (FAILED(result)) return result;
    ComPtr<IMF2DBuffer> buffer2d;
    if (SUCCEEDED(buffer.As(&buffer2d))) {
        DWORD length = 0;
        result = buffer2d->GetContiguousLength(&length);
        if (FAILED(result)) return result;
        if (length != FrameBytes) return MF_E_INVALIDMEDIATYPE;
        return buffer2d->ContiguousCopyTo(frame.data(), length);
    }

    BYTE* bytes = nullptr;
    DWORD length = 0;
    result = buffer->Lock(&bytes, nullptr, &length);
    if (FAILED(result)) return result;
    const std::size_t pitch = length == FrameBytes ? Width : static_cast<std::size_t>(stride);
    const std::size_t rows = Height * 3 / 2;
    if (bytes == nullptr || length < pitch * (rows - 1) + Width) {
        buffer->Unlock();
        return MF_E_BUFFERTOOSMALL;
    }
    for (std::size_t i = 0; i < rows; ++i) {
        std::copy_n(bytes + pitch * i, Width, frame.data() + Width * i);
    }
    return buffer->Unlock();
}

struct SourceActivation {
    ComPtr<IMFActivate> camera;
    ComPtr<IMFMediaSource> source;

    ~SourceActivation()
    {
        if (source) source->Shutdown();
        if (camera) camera->ShutdownObject();
    }
};

int ReadCamera(ComPtr<IMFActivate> camera, bool verifyPattern)
{
    SourceActivation activation{std::move(camera), {}};
    auto result = activation.camera->ActivateObject(IID_PPV_ARGS(activation.source.GetAddressOf()));
    if (FAILED(result)) return Failure("ActivateRegisteredCamera", result);

    ComPtr<IMFAttributes> options;
    result = MFCreateAttributes(options.GetAddressOf(), 1);
    if (FAILED(result)) return Failure("CreateSourceReaderOptions", result);
    result = options->SetUINT32(MF_READWRITE_DISABLE_CONVERTERS, TRUE);
    if (FAILED(result)) return Failure("DisableMediaConverters", result);

    ComPtr<IMFSourceReader> reader;
    result = MFCreateSourceReaderFromMediaSource(activation.source.Get(), options.Get(),
                                                 reader.GetAddressOf());
    if (FAILED(result)) return Failure("CreateSourceReader", result);
    LONG stride = 0;
    result = ChooseFormat(reader.Get(), stride);
    if (FAILED(result)) return Failure("SelectNativeNV12_640x480_15", result);

    const unsigned frames = verifyPattern ? 45u : 14u;
    constexpr unsigned warmupLimit = 90;
    constexpr unsigned metadataWarmup = 30;
    FrameVerification warmup, verification;
    unsigned metadataWarmupFrames = 0;
    unsigned consecutiveReady = 0;
    bool collecting = !verifyPattern;
    std::vector<std::uint8_t> pixels(verifyPattern ? FrameBytes : 0);
    LONGLONG firstTimestamp = 0;
    LONGLONG previousTimestamp = 0;
    unsigned framesRead = 0;
    unsigned increasingTimestamps = 0;
    const unsigned maxAttempts = (frames + (verifyPattern ? warmupLimit : metadataWarmup)) * 4;
    for (unsigned attempt = 0; attempt < maxAttempts && framesRead < frames; ++attempt) {
        DWORD flags = 0;
        LONGLONG timestamp = 0;
        ComPtr<IMFSample> sample;
        result = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags,
                                     &timestamp, sample.GetAddressOf());
        if (FAILED(result)) return Failure("ReadSample", result);
        if (flags & (MF_SOURCE_READERF_ERROR | MF_SOURCE_READERF_ENDOFSTREAM))
            return Failure("CaptureStreamEnded", E_FAIL);
        if (flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) {
            ComPtr<IMFMediaType> changedType;
            result = reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                                 changedType.GetAddressOf());
            if (FAILED(result) || FAILED(CheckNativeFormat(changedType.Get())))
                return Failure("UnexpectedMediaTypeChange", MF_E_INVALIDMEDIATYPE);
        }
        if (!sample) continue;
        if (!verifyPattern && metadataWarmupFrames < metadataWarmup) {
            ++metadataWarmupFrames;
            continue;
        }

        if (verifyPattern) {
            result = ReadFrame(sample.Get(), stride, pixels);
            if (FAILED(result)) return Failure("ReadNV12Frame", result);
            if (!collecting) {
                if (!warmup.Add(pixels.data(), pixels.size())) return Failure("VerifyNV12Warmup", E_FAIL);
                consecutiveReady = warmup.LastMatched() ? consecutiveReady + 1 : 0;
                collecting = consecutiveReady >= 3;
                if (!collecting && warmup.frames >= warmupLimit) break;
                continue;
            }
            if (!verification.Add(pixels.data(), pixels.size()))
                return Failure("VerifyNV12Frame", E_FAIL);
        }
        if (framesRead == 0) firstTimestamp = timestamp;
        else if (timestamp > previousTimestamp) ++increasingTimestamps;
        previousTimestamp = timestamp;
        ++framesRead;
    }

    const bool timely = framesRead == frames && increasingTimestamps >= frames - 2;
    if (!verifyPattern) {
        // Live diagnostics deliberately never map, inspect, or copy sample buffers.
        std::printf("{\"status\":\"%s\",\"format\":\"NV12\",\"width\":640,\"height\":480,\"fps\":15,"
                    "\"frames\":%u,\"increasingTimestamps\":%u,"
                    "\"firstTimestamp100ns\":%lld,\"lastTimestamp100ns\":%lld}\n",
                    timely ? "frames_read" : "insufficient_frames_or_timestamps", framesRead,
                    increasingTimestamps, static_cast<long long>(firstTimestamp),
                    static_cast<long long>(previousTimestamp));
        return timely ? 0 : 2;
    }
    const bool verified = timely && verification.Verified();
    std::printf("{\"status\":\"%s\",\"format\":\"NV12\",\"width\":640,\"height\":480,\"fps\":15,"
                "\"warmupFrames\":%u,\"warmupPatternFrames\":%u,"
                "\"frames\":%u,\"patternFrames\":%u,\"movingFrames\":%u,"
                "\"increasingTimestamps\":%u,\"minLuma\":%u,\"maxLuma\":%u,"
                "\"upperSwatches\":[%.2f,%.2f,%.2f],\"meanLowerDelta\":%.3f,\"maxLowerDelta\":%.3f,"
                "\"observationSeconds\":%.3f}\n",
                verified ? "verified" : "pattern_not_verified", warmup.frames,
                warmup.patternFrames, verification.frames, verification.patternFrames, verification.movingFrames, increasingTimestamps,
                verification.frames ? verification.minimumLuma : 0, verification.maximumLuma,
                verification.Swatch(0), verification.Swatch(1), verification.Swatch(2),
                verification.MeanLowerDelta(), verification.maximumLowerDelta,
                framesRead > 1 ? (previousTimestamp - firstTimestamp) / 10000000.0 : 0.0);
    return verified ? 0 : 2;
}
}

int wmain(int argc, wchar_t** argv)
{
    if (argc != 2) {
        std::fputs("Usage: TartCameraCtl register|remove|list|verify|read\n", stderr);
        return 64;
    }
    if (!IsNativeConsole()) return Failure("NotNativeConsoleSession", E_ACCESSDENIED);
    try {
        MediaFoundation runtime;
        auto result = runtime.Start();
        if (FAILED(result)) return Failure("InitializeMediaFoundation", result);

        if (wcscmp(argv[1], L"register") == 0) return RegisterOrRemove(false);
        if (wcscmp(argv[1], L"remove") == 0) return RegisterOrRemove(true);
        const bool verify = wcscmp(argv[1], L"verify") == 0;
        const bool read = wcscmp(argv[1], L"read") == 0;
        if (!verify && !read && wcscmp(argv[1], L"list") != 0) return 64;

        const bool capture = verify || read;
        ComPtr<IMFActivate> camera;
        for (unsigned attempt = 0; attempt < (capture ? 12u : 1u); ++attempt) {
            result = FindCamera(camera);
            if (result != S_FALSE) break;
            if (capture) Sleep(400);
        }
        if (FAILED(result)) return Failure("FindUniqueTartCamera", result);
        if (!capture) {
            std::puts(camera ? "{\"status\":\"present\"}" : "{\"status\":\"not_present\"}");
            return 0;
        }
        if (!camera) return Failure("FindTartCamera", HRESULT_FROM_WIN32(ERROR_NOT_FOUND));
        return ReadCamera(std::move(camera), verify);
    } catch (const std::bad_alloc&) {
        return Failure("AllocateVerificationBuffers", E_OUTOFMEMORY);
    }
}
