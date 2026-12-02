// SPDX-License-Identifier: MIT
// Media Foundation event flow and activation adapted from Simon Mourier's VCamSample.
// See LICENSE and SOURCE.md for attribution.
#include "FrameReader.h"

#include <mfapi.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <wrl/implements.h>

#include <atomic>

namespace tartcam {
namespace {
using Microsoft::WRL::ChainInterfaces;
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::FtmBase;
using Microsoft::WRL::Make;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;

constexpr GUID CameraClsid{
    0xba16e73b, 0x923c, 0x4aa4, {0x9a, 0x38, 0xa1, 0xad, 0x6f, 0xaf, 0x57, 0x16}
};
constexpr DWORD StreamId = 0;
std::atomic<unsigned> ObjectCount{};
std::atomic<unsigned> ServerLocks{};

struct ModuleReference {
    ModuleReference() { ++ObjectCount; }
    ~ModuleReference() { --ObjectCount; }
};

HRESULT UnsupportedControl(ULONG* returned) {
    if (returned) *returned = 0;
    return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
}

class Source;

class Stream final : public IMFMediaStream2, public IKsControl {
public:
    explicit Stream(Source& owner) : owner_(owner) {}

    STDMETHODIMP QueryInterface(REFIID iid, void** object) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;
    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override;
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override;
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override;
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override;
    STDMETHODIMP GetMediaSource(IMFMediaSource** source) override;
    STDMETHODIMP GetStreamDescriptor(IMFStreamDescriptor** descriptor) override;
    STDMETHODIMP RequestSample(IUnknown* token) override;
    STDMETHODIMP SetStreamState(MF_STREAM_STATE state) override;
    STDMETHODIMP GetStreamState(MF_STREAM_STATE* state) override;
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }

private:
    Source& owner_;
};

class Source final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
    ChainInterfaces<IMFMediaSourceEx, IMFMediaSource, IMFMediaEventGenerator>,
    IMFGetService, IKsControl, IMFSampleAllocatorControl, FtmBase> {
public:
    HRESULT Initialize(IMFAttributes* attributes);

    STDMETHODIMP GetEvent(DWORD flags, IMFMediaEvent** event) override { return sourceEvents_->GetEvent(flags, event); }
    STDMETHODIMP BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) override { return sourceEvents_->BeginGetEvent(callback, state); }
    STDMETHODIMP EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) override { return sourceEvents_->EndGetEvent(result, event); }
    STDMETHODIMP QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) override {
        return sourceEvents_->QueueEventParamVar(type, extended, status, value);
    }
    STDMETHODIMP GetCharacteristics(DWORD* characteristics) override;
    STDMETHODIMP CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor) override;
    STDMETHODIMP Start(IMFPresentationDescriptor* descriptor, const GUID* timeFormat, const PROPVARIANT* position) override;
    STDMETHODIMP Stop() override;
    STDMETHODIMP Pause() override { return IsShutdown() ? MF_E_SHUTDOWN : MF_E_INVALID_STATE_TRANSITION; }
    STDMETHODIMP Shutdown() override;

    STDMETHODIMP GetSourceAttributes(IMFAttributes** output) override;
    STDMETHODIMP GetStreamAttributes(DWORD id, IMFAttributes** output) override;
    STDMETHODIMP SetD3DManager(IUnknown*) override { return IsShutdown() ? MF_E_SHUTDOWN : S_OK; }
    STDMETHODIMP GetService(REFGUID, REFIID, void** output) override;
    STDMETHODIMP KsProperty(PKSPROPERTY, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }
    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }
    STDMETHODIMP KsEvent(PKSEVENT, ULONG, void*, ULONG, ULONG* returned) noexcept override { return UnsupportedControl(returned); }
    STDMETHODIMP SetDefaultAllocator(DWORD id, IUnknown*) override;
    STDMETHODIMP GetAllocatorUsage(DWORD id, DWORD* input, MFSampleAllocatorUsage* usage) override;

private:
    friend class Stream;
    bool IsShutdown() const { return shutDown_.load(); }
    HRESULT ValidateStream(IMFPresentationDescriptor* descriptor);
    HRESULT SetStreamState(MF_STREAM_STATE state);

    ModuleReference module_;
    Stream stream_{*this};
    FrameReader reader_;
    std::mutex stateLock_;
    std::atomic<bool> shutDown_{false};
    std::atomic<MF_STREAM_STATE> streamState_{MF_STREAM_STATE_STOPPED};
    bool started_ = false;
    bool announced_ = false;
    ComPtr<IMFAttributes> sourceAttributes_;
    ComPtr<IMFMediaEventQueue> sourceEvents_;
    ComPtr<IMFMediaEventQueue> streamEvents_;
    ComPtr<IMFStreamDescriptor> streamDescriptor_;
    ComPtr<IMFPresentationDescriptor> presentation_;
};

HRESULT Source::Initialize(IMFAttributes* attributes) {
    HRESULT hr;
    if (FAILED(hr = MFCreateEventQueue(&sourceEvents_)) ||
        FAILED(hr = MFCreateEventQueue(&streamEvents_)) ||
        FAILED(hr = MFCreateAttributes(&sourceAttributes_, 4)) ||
        (attributes && FAILED(hr = attributes->CopyAllItems(sourceAttributes_.Get()))))
        return hr;

    if (FAILED(hr = sourceAttributes_->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)) ||
        FAILED(hr = sourceAttributes_->SetString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, L"Tart Camera")))
        return hr;

    ComPtr<IMFMediaType> type;
    if (FAILED(hr = MFCreateMediaType(&type)) ||
        FAILED(hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video)) ||
        FAILED(hr = type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12)) ||
        FAILED(hr = MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, Width, Height)) ||
        FAILED(hr = MFSetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, FramesPerSecond, 1)) ||
        FAILED(hr = MFSetAttributeRatio(type.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1)) ||
        FAILED(hr = type->SetUINT32(MF_MT_DEFAULT_STRIDE, Width)) ||
        FAILED(hr = type->SetUINT32(MF_MT_SAMPLE_SIZE, FrameBytes)) ||
        FAILED(hr = type->SetUINT32(MF_MT_AVG_BITRATE, FrameBytes * FramesPerSecond * 8)) ||
        FAILED(hr = type->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE)) ||
        FAILED(hr = type->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE)) ||
        FAILED(hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive)))
        return hr;

    IMFMediaType* types[] = {type.Get()};
    if (FAILED(hr = MFCreateStreamDescriptor(StreamId, 1, types, &streamDescriptor_)) ||
        FAILED(hr = streamDescriptor_->SetGUID(MF_DEVICESTREAM_STREAM_CATEGORY, PINNAME_VIDEO_CAPTURE)) ||
        FAILED(hr = streamDescriptor_->SetUINT32(MF_DEVICESTREAM_STREAM_ID, StreamId)) ||
        FAILED(hr = streamDescriptor_->SetUINT32(MF_DEVICESTREAM_FRAMESERVER_SHARED, TRUE)) ||
        FAILED(hr = streamDescriptor_->SetUINT32(MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1)))
        return hr;

    ComPtr<IMFMediaTypeHandler> handler;
    if (FAILED(hr = streamDescriptor_->GetMediaTypeHandler(&handler)) ||
        FAILED(hr = handler->SetCurrentMediaType(type.Get())))
        return hr;
    IMFStreamDescriptor* streams[] = {streamDescriptor_.Get()};
    if (FAILED(hr = MFCreatePresentationDescriptor(1, streams, &presentation_))) return hr;
    return presentation_->SelectStream(0);
}

STDMETHODIMP Source::GetCharacteristics(DWORD* characteristics) {
    if (!characteristics) return E_POINTER;
    if (IsShutdown()) return MF_E_SHUTDOWN;
    *characteristics = MFMEDIASOURCE_IS_LIVE;
    return S_OK;
}

STDMETHODIMP Source::CreatePresentationDescriptor(IMFPresentationDescriptor** descriptor) {
    if (!descriptor) return E_POINTER;
    *descriptor = nullptr;
    if (IsShutdown()) return MF_E_SHUTDOWN;
    return presentation_->Clone(descriptor);
}

HRESULT Source::ValidateStream(IMFPresentationDescriptor* descriptor) {
    DWORD streams = 0;
    HRESULT hr = descriptor->GetStreamDescriptorCount(&streams);
    if (FAILED(hr)) return hr;
    if (streams != 1) return MF_E_INVALIDSTREAMNUMBER;

    BOOL selected = FALSE;
    DWORD id = 0;
    ComPtr<IMFStreamDescriptor> stream;
    if (FAILED(hr = descriptor->GetStreamDescriptorByIndex(0, &selected, &stream)) ||
        FAILED(hr = stream->GetStreamIdentifier(&id)))
        return hr;
    if (!selected || id != StreamId) return MF_E_INVALIDSTREAMNUMBER;

    ComPtr<IMFMediaTypeHandler> handler;
    ComPtr<IMFMediaType> mediaType;
    if (FAILED(hr = stream->GetMediaTypeHandler(&handler)) ||
        FAILED(hr = handler->GetCurrentMediaType(&mediaType)))
        return hr;

    GUID subtype{};
    UINT32 width = 0, height = 0, fps = 0, denominator = 0;
    if (FAILED(hr = mediaType->GetGUID(MF_MT_SUBTYPE, &subtype)) ||
        FAILED(hr = MFGetAttributeSize(mediaType.Get(), MF_MT_FRAME_SIZE, &width, &height)) ||
        FAILED(hr = MFGetAttributeRatio(mediaType.Get(), MF_MT_FRAME_RATE, &fps, &denominator)))
        return hr;
    return subtype == MFVideoFormat_NV12 && width == Width && height == Height &&
           fps == FramesPerSecond && denominator == 1 ? S_OK : MF_E_INVALIDMEDIATYPE;
}

STDMETHODIMP Source::Start(IMFPresentationDescriptor* descriptor, const GUID* format, const PROPVARIANT* position) {
    if (!descriptor || !position) return E_POINTER;
    if (format && *format != GUID_NULL) return MF_E_UNSUPPORTED_TIME_FORMAT;
    if (position->vt != VT_EMPTY && position->vt != VT_I8)
        return MF_E_INVALIDREQUEST;

    std::lock_guard guard(stateLock_);
    if (IsShutdown()) return MF_E_SHUTDOWN;
    if (started_) return MF_E_INVALID_STATE_TRANSITION;
    HRESULT hr = ValidateStream(descriptor);
    if (FAILED(hr)) return hr;

    hr = reader_.Start(streamEvents_.Get());
    if (FAILED(hr)) return hr;
    streamState_ = MF_STREAM_STATE_RUNNING;
    started_ = true;

    PROPVARIANT start{};
    start.vt = VT_I8;
    start.hVal.QuadPart = MFGetSystemTime();
    MediaEventType announcement = announced_ ? MEUpdatedStream : MENewStream;
    if (FAILED(hr = sourceEvents_->QueueEventParamUnk(announcement, GUID_NULL, S_OK,
                                                      static_cast<IMFMediaStream2*>(&stream_))) ||
        FAILED(hr = streamEvents_->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &start)) ||
        FAILED(hr = sourceEvents_->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &start))) {
        reader_.Stop();
        started_ = false;
        streamState_ = MF_STREAM_STATE_STOPPED;
        return hr;
    }

    announced_ = true;
    return S_OK;
}

STDMETHODIMP Source::Stop() {
    std::lock_guard guard(stateLock_);
    if (IsShutdown()) return MF_E_SHUTDOWN;
    if (!started_) return S_OK;
    streamState_ = MF_STREAM_STATE_STOPPED;
    reader_.Stop();
    started_ = false;
    HRESULT hr = streamEvents_->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    if (FAILED(hr)) return hr;
    return sourceEvents_->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
}

STDMETHODIMP Source::Shutdown() {
    std::lock_guard guard(stateLock_);
    if (shutDown_.exchange(true)) return MF_E_SHUTDOWN;
    streamState_ = MF_STREAM_STATE_STOPPED;
    reader_.Stop();
    started_ = false;
    streamEvents_->Shutdown();
    sourceEvents_->Shutdown();
    return S_OK;
}

STDMETHODIMP Source::GetSourceAttributes(IMFAttributes** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    if (IsShutdown()) return MF_E_SHUTDOWN;
    return sourceAttributes_.CopyTo(output);
}

STDMETHODIMP Source::GetStreamAttributes(DWORD id, IMFAttributes** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    if (IsShutdown()) return MF_E_SHUTDOWN;
    if (id != StreamId) return MF_E_INVALIDSTREAMNUMBER;
    return streamDescriptor_.CopyTo(output);
}

STDMETHODIMP Source::GetService(REFGUID, REFIID, void** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    return IsShutdown() ? MF_E_SHUTDOWN : MF_E_UNSUPPORTED_SERVICE;
}

STDMETHODIMP Source::SetDefaultAllocator(DWORD id, IUnknown*) {
    if (IsShutdown()) return MF_E_SHUTDOWN;
    return id == StreamId ? S_OK : MF_E_INVALIDSTREAMNUMBER;
}

STDMETHODIMP Source::GetAllocatorUsage(DWORD id, DWORD* input, MFSampleAllocatorUsage* usage) {
    if (!input || !usage) return E_POINTER;
    if (IsShutdown()) return MF_E_SHUTDOWN;
    if (id != StreamId) return MF_E_INVALIDSTREAMNUMBER;
    *input = StreamId;
    *usage = MFSampleAllocatorUsage_UsesCustomAllocator;
    return S_OK;
}

HRESULT Source::SetStreamState(MF_STREAM_STATE state) {
    std::lock_guard guard(stateLock_);
    if (IsShutdown()) return MF_E_SHUTDOWN;
    if (state == streamState_) return S_OK;
    if (!started_) return MF_E_INVALID_STATE_TRANSITION;
    if (state == MF_STREAM_STATE_RUNNING) {
        HRESULT hr = reader_.Start(streamEvents_.Get());
        if (FAILED(hr)) return hr;
    } else if (state == MF_STREAM_STATE_STOPPED) {
        reader_.Stop();
    } else {
        return MF_E_INVALID_STATE_TRANSITION;
    }
    streamState_ = state;
    return S_OK;
}

STDMETHODIMP Stream::QueryInterface(REFIID iid, void** object) {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (iid == __uuidof(IUnknown) || iid == __uuidof(IMFMediaEventGenerator) ||
        iid == __uuidof(IMFMediaStream) || iid == __uuidof(IMFMediaStream2)) {
        *object = static_cast<IMFMediaStream2*>(this);
    } else if (iid == __uuidof(IKsControl)) {
        *object = static_cast<IKsControl*>(this);
    } else {
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}

STDMETHODIMP_(ULONG) Stream::AddRef() { return owner_.AddRef(); }
STDMETHODIMP_(ULONG) Stream::Release() { return owner_.Release(); }
STDMETHODIMP Stream::GetEvent(DWORD flags, IMFMediaEvent** event) { return owner_.streamEvents_->GetEvent(flags, event); }
STDMETHODIMP Stream::BeginGetEvent(IMFAsyncCallback* callback, IUnknown* state) { return owner_.streamEvents_->BeginGetEvent(callback, state); }
STDMETHODIMP Stream::EndGetEvent(IMFAsyncResult* result, IMFMediaEvent** event) { return owner_.streamEvents_->EndGetEvent(result, event); }
STDMETHODIMP Stream::QueueEvent(MediaEventType type, REFGUID extended, HRESULT status, const PROPVARIANT* value) {
    return owner_.streamEvents_->QueueEventParamVar(type, extended, status, value);
}
STDMETHODIMP Stream::GetMediaSource(IMFMediaSource** source) {
    if (!source) return E_POINTER;
    *source = nullptr;
    if (owner_.IsShutdown()) return MF_E_SHUTDOWN;
    return owner_.QueryInterface(IID_PPV_ARGS(source));
}
STDMETHODIMP Stream::GetStreamDescriptor(IMFStreamDescriptor** descriptor) {
    if (!descriptor) return E_POINTER;
    *descriptor = nullptr;
    if (owner_.IsShutdown()) return MF_E_SHUTDOWN;
    return owner_.streamDescriptor_.CopyTo(descriptor);
}
STDMETHODIMP Stream::RequestSample(IUnknown* token) {
    if (owner_.IsShutdown()) return MF_E_SHUTDOWN;
    return owner_.reader_.Request(token);
}
STDMETHODIMP Stream::SetStreamState(MF_STREAM_STATE state) { return owner_.SetStreamState(state); }
STDMETHODIMP Stream::GetStreamState(MF_STREAM_STATE* state) {
    if (!state) return E_POINTER;
    if (owner_.IsShutdown()) return MF_E_SHUTDOWN;
    *state = owner_.streamState_;
    return S_OK;
}

class Activator final : public RuntimeClass<RuntimeClassFlags<ClassicCom>,
    ChainInterfaces<IMFActivate, IMFAttributes>, FtmBase> {
public:
    HRESULT Initialize() { return MFCreateAttributes(&attributes_, 4); }
    STDMETHODIMP ActivateObject(REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        ComPtr<Source> source = Make<Source>();
        if (!source) return E_OUTOFMEMORY;
        HRESULT hr = source->Initialize(attributes_.Get());
        if (FAILED(hr)) return hr;
        return source.CopyTo(iid, output);
    }
    STDMETHODIMP ShutdownObject() override { return E_NOTIMPL; }
    STDMETHODIMP DetachObject() override { return E_NOTIMPL; }

#define FORWARD_ATTRIBUTE(name, parameters, arguments) \
    STDMETHODIMP name parameters override { return attributes_->name arguments; }
    FORWARD_ATTRIBUTE(GetItem, (REFGUID key, PROPVARIANT* v), (key, v))
    FORWARD_ATTRIBUTE(GetItemType, (REFGUID key, MF_ATTRIBUTE_TYPE* v), (key, v))
    FORWARD_ATTRIBUTE(CompareItem, (REFGUID key, REFPROPVARIANT v, BOOL* match), (key, v, match))
    FORWARD_ATTRIBUTE(Compare, (IMFAttributes* theirs, MF_ATTRIBUTES_MATCH_TYPE t, BOOL* match), (theirs, t, match))
    FORWARD_ATTRIBUTE(GetUINT32, (REFGUID key, UINT32* v), (key, v))
    FORWARD_ATTRIBUTE(GetUINT64, (REFGUID key, UINT64* v), (key, v))
    FORWARD_ATTRIBUTE(GetDouble, (REFGUID key, double* v), (key, v))
    FORWARD_ATTRIBUTE(GetGUID, (REFGUID key, GUID* v), (key, v))
    FORWARD_ATTRIBUTE(GetStringLength, (REFGUID key, UINT32* size), (key, size))
    FORWARD_ATTRIBUTE(GetString, (REFGUID key, wchar_t* v, UINT32 capacity, UINT32* size), (key, v, capacity, size))
    FORWARD_ATTRIBUTE(GetAllocatedString, (REFGUID key, wchar_t** v, UINT32* size), (key, v, size))
    FORWARD_ATTRIBUTE(GetBlobSize, (REFGUID key, UINT32* size), (key, size))
    FORWARD_ATTRIBUTE(GetBlob, (REFGUID key, UINT8* v, UINT32 capacity, UINT32* size), (key, v, capacity, size))
    FORWARD_ATTRIBUTE(GetAllocatedBlob, (REFGUID key, UINT8** v, UINT32* size), (key, v, size))
    FORWARD_ATTRIBUTE(GetUnknown, (REFGUID key, REFIID iid, void** v), (key, iid, v))
    FORWARD_ATTRIBUTE(SetItem, (REFGUID key, REFPROPVARIANT v), (key, v))
    FORWARD_ATTRIBUTE(DeleteItem, (REFGUID key), (key))
    FORWARD_ATTRIBUTE(DeleteAllItems, (), ())
    FORWARD_ATTRIBUTE(SetUINT32, (REFGUID key, UINT32 v), (key, v))
    FORWARD_ATTRIBUTE(SetUINT64, (REFGUID key, UINT64 v), (key, v))
    FORWARD_ATTRIBUTE(SetDouble, (REFGUID key, double v), (key, v))
    FORWARD_ATTRIBUTE(SetGUID, (REFGUID key, REFGUID v), (key, v))
    FORWARD_ATTRIBUTE(SetString, (REFGUID key, const wchar_t* v), (key, v))
    FORWARD_ATTRIBUTE(SetBlob, (REFGUID key, const UINT8* v, UINT32 size), (key, v, size))
    FORWARD_ATTRIBUTE(SetUnknown, (REFGUID key, IUnknown* v), (key, v))
    FORWARD_ATTRIBUTE(LockStore, (), ())
    FORWARD_ATTRIBUTE(UnlockStore, (), ())
    FORWARD_ATTRIBUTE(GetCount, (UINT32* count), (count))
    FORWARD_ATTRIBUTE(GetItemByIndex, (UINT32 index, GUID* key, PROPVARIANT* v), (index, key, v))
    FORWARD_ATTRIBUTE(CopyAllItems, (IMFAttributes* output), (output))
#undef FORWARD_ATTRIBUTE

private:
    ModuleReference module_;
    ComPtr<IMFAttributes> attributes_;
};

class Factory final : public RuntimeClass<RuntimeClassFlags<ClassicCom>, IClassFactory> {
public:
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID iid, void** output) override {
        if (!output) return E_POINTER;
        *output = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        ComPtr<Activator> activation = Make<Activator>();
        if (!activation) return E_OUTOFMEMORY;
        HRESULT hr = activation->Initialize();
        if (FAILED(hr)) return hr;
        return activation.CopyTo(iid, output);
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock) ++ServerLocks;
        else --ServerLocks;
        return S_OK;
    }

private:
    ModuleReference module_;
};
}
}

STDAPI DllGetClassObject(REFCLSID clsid, REFIID iid, void** output) {
    if (!output) return E_POINTER;
    *output = nullptr;
    if (clsid != tartcam::CameraClsid) return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = Microsoft::WRL::Make<tartcam::Factory>();
    if (!factory) return E_OUTOFMEMORY;
    return factory.CopyTo(iid, output);
}

STDAPI DllCanUnloadNow() {
    return tartcam::ObjectCount == 0 && tartcam::ServerLocks == 0 ? S_OK : S_FALSE;
}
