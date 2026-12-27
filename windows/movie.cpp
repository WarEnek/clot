#include "movie.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <codecapi.h>
#include <aclapi.h>

#pragma comment(lib, "advapi32.lib")

using winrt::check_hresult;
using winrt::com_ptr;
namespace fs = std::filesystem;

bool hasEncoder(bool hevc, bool hardwareOnly) {
    MFT_REGISTER_TYPE_INFO input{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO output{MFMediaType_Video, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264};
    IMFActivate **list = nullptr;
    UINT32 count = 0;
    if (FAILED(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                         hardwareOnly ? MFT_ENUM_FLAG_HARDWARE : MFT_ENUM_FLAG_ALL, &input, &output, &list,
                         &count)))
        return false;
    for (UINT32 i = 0; i < count; i++)
        list[i]->Release();
    CoTaskMemFree(list);
    return count != 0;
}

static void check(HRESULT hr, const char *why) {
    if (FAILED(hr)) {
        char code[32];
        sprintf_s(code, " (0x%08X)", unsigned(hr));
        throw std::runtime_error(std::string(why) + code);
    }
}

static com_ptr<IMFMediaType> media(GUID kind, GUID subtype) {
    com_ptr<IMFMediaType> type;
    check_hresult(MFCreateMediaType(type.put()));
    check_hresult(type->SetGUID(MF_MT_MAJOR_TYPE, kind));
    check_hresult(type->SetGUID(MF_MT_SUBTYPE, subtype));
    return type;
}

static com_ptr<IMFMediaType> audioType(bool compressed) {
    auto type = media(MFMediaType_Audio, compressed ? MFAudioFormat_AAC : MFAudioFormat_PCM);
    check_hresult(type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2));
    check_hresult(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000));
    check_hresult(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16));
    check_hresult(type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, compressed ? 24000 : 192000));
    if (!compressed) check_hresult(type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4));
    return type;
}

// A shared output folder may grant read access to other accounts. Create
// the staging directory with an explicit, inheritable user-only ACL before
// Media Foundation opens the first byte. Keep that ACL on publication.
struct Staging {
    fs::path requested, dir, tmp;
    bool keep = false;
    alignas(DWORD) BYTE aclBytes[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE]{};
    PACL acl = reinterpret_cast<PACL>(aclBytes);
    explicit Staging(fs::path path) : requested(std::move(path)) {
        dir = requested.parent_path() / (L".clot-" + newId());
        tmp = dir / L"recording.mp4";
        DWORD flags = 0;
        wchar_t root[MAX_PATH]{};
        winrt::check_bool(GetVolumePathNameW(requested.parent_path().c_str(), root, MAX_PATH));
        winrt::check_bool(GetVolumeInformationW(root, nullptr, 0, nullptr, nullptr, &flags, nullptr, 0));
        if (!(flags & FILE_PERSISTENT_ACLS))
            throw std::runtime_error("Choose an output volume with file permissions, such as NTFS.");
        alignas(TOKEN_USER) BYTE user[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
        DWORD length = 0;
        winrt::check_bool(GetTokenInformation(GetCurrentProcessToken(), TokenUser, user, sizeof(user), &length));
        winrt::check_bool(InitializeAcl(acl, sizeof(aclBytes), ACL_REVISION));
        winrt::check_bool(AddAccessAllowedAceEx(acl, ACL_REVISION, OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE,
                                              FILE_ALL_ACCESS, reinterpret_cast<TOKEN_USER *>(user)->User.Sid));
        SECURITY_DESCRIPTOR sd{};
        winrt::check_bool(InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION));
        winrt::check_bool(SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE));
        winrt::check_bool(SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED));
        SECURITY_ATTRIBUTES attrs{sizeof(SECURITY_ATTRIBUTES), &sd, FALSE};
        winrt::check_bool(CreateDirectoryW(dir.c_str(), &attrs));
    }
    ~Staging() {
        if (!keep) DeleteFileW(tmp.c_str());
        RemoveDirectoryW(dir.c_str());
    }
    fs::path publish() {
        keep = true;
        DWORD status = SetNamedSecurityInfoW(const_cast<wchar_t *>(tmp.c_str()), SE_FILE_OBJECT,
                                             DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                             nullptr, nullptr, acl, nullptr);
        if (status != ERROR_SUCCESS) return tmp;
        if (MoveFileW(tmp.c_str(), requested.c_str())) return requested;
        auto fallback = requested.parent_path() / (L"clot-recovered-" + newId() + L".mp4");
        return MoveFileW(tmp.c_str(), fallback.c_str()) ? fallback : tmp;
    }
};

struct Movie::Impl {
    Staging file;
    int w, h, fps;
    bool hardware = false;
    com_ptr<IMFSinkWriter> writer;
    DWORD videoIndex = 0, audioIndex = 0;
    int64_t audioSamples = 0;
    bool hasAudio;

    Impl(const Settings &s, int width, int height)
        : file(s.out), w(width), h(height), fps(s.fps), hasAudio(s.audio != L"none") {
        com_ptr<IMFAttributes> attr;
        check_hresult(MFCreateAttributes(attr.put(), 4));
        check_hresult(attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
        // Keep default throttling so a slow encoder cannot queue unbounded
        // raw frames on long takes.
        check_hresult(attr->SetUINT32(MF_LOW_LATENCY, TRUE));
        check_hresult(attr->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4));
        com_ptr<IMFByteStream> stream;
        check(MFCreateFile(MF_ACCESSMODE_READWRITE, MF_OPENMODE_FAIL_IF_EXIST, MF_FILEFLAGS_NONE,
                           file.tmp.c_str(), stream.put()),
              "Cannot create MP4 in this directory");
        check(MFCreateSinkWriterFromURL(nullptr, stream.get(), attr.get(), writer.put()),
              "Cannot open MP4 writer");
        const bool hevc = s.codec == L"hevc";
        auto videoType = [&](GUID format) {
            auto type = media(MFMediaType_Video, format);
            auto m = type.get();
            check_hresult(MFSetAttributeSize(m, MF_MT_FRAME_SIZE, w, h));
            check_hresult(MFSetAttributeRatio(m, MF_MT_FRAME_RATE, fps, 1));
            check_hresult(MFSetAttributeRatio(m, MF_MT_PIXEL_ASPECT_RATIO, 1, 1));
            check_hresult(m->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
            check_hresult(m->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709));
            check_hresult(m->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709));
            check_hresult(m->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709));
            check_hresult(m->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235));
            return type;
        };
        auto encoded = videoType(hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
        check_hresult(encoded->SetUINT32(MF_MT_AVG_BITRATE, w == 1920 ? 16000000 : 48000000));
        check_hresult(encoded->SetUINT32(MF_MT_MPEG2_PROFILE, hevc ? UINT32(eAVEncH265VProfile_Main_420_8)
                                                                   : UINT32(eAVEncH264VProfile_High)));
        auto raw = videoType(MFVideoFormat_NV12);
        check_hresult(raw->SetUINT32(MF_MT_DEFAULT_STRIDE, w));
        check(writer->AddStream(encoded.get(), &videoIndex), "Cannot configure video stream");
        check(writer->SetInputMediaType(videoIndex, raw.get(), nullptr),
              hevc ? "HEVC encoder unavailable for this mode. Try --codec h264"
                   : "H.264 encoder unavailable for this mode. Try --res 1080p --fps 30");
        if (hasAudio) {
            check(writer->AddStream(audioType(true).get(), &audioIndex), "Cannot configure AAC stream");
            check(writer->SetInputMediaType(audioIndex, audioType(false).get(), nullptr),
                  "AAC encoder unavailable");
        }
        check(writer->BeginWriting(), "Cannot start MP4 encoding");
        // Hardware video MFTs expose an asynchronous transform. Query the
        // actual stream, since the writer may choose a software encoder.
        auto ex = writer.try_as<IMFSinkWriterEx>();
        for (DWORD i = 0; ex && i < 16; i++) {
            GUID category{};
            com_ptr<IMFTransform> transform;
            if (FAILED(ex->GetTransformForStream(videoIndex, i, &category, transform.put()))) break;
            com_ptr<IMFAttributes> a;
            if (category == MFT_CATEGORY_VIDEO_ENCODER && SUCCEEDED(transform->GetAttributes(a.put())))
                hardware = MFGetAttributeUINT32(a.get(), MF_TRANSFORM_ASYNC, FALSE) != FALSE;
        }
    }

    template <typename Fill>
    void append(DWORD stream, DWORD bytes, int64_t begin, int64_t end, int rate, Fill fill) {
        com_ptr<IMFSample> sample;
        com_ptr<IMFMediaBuffer> buffer;
        check_hresult(MFCreateSample(sample.put()));
        check_hresult(MFCreateMemoryBuffer(bytes, buffer.put()));
        BYTE *pixels = nullptr;
        check_hresult(buffer->Lock(&pixels, nullptr, nullptr));
        try {
            fill(pixels);
        } catch (...) {
            buffer->Unlock();
            throw;
        }
        check_hresult(buffer->Unlock());
        check_hresult(buffer->SetCurrentLength(bytes));
        check_hresult(sample->AddBuffer(buffer.get()));
        auto timestamp = [rate](int64_t n) { return (n * 10000000LL + rate / 2) / rate; };
        check_hresult(sample->SetSampleTime(timestamp(begin)));
        check_hresult(sample->SetSampleDuration(timestamp(end) - timestamp(begin)));
        check(writer->WriteSample(stream, sample.get()), "Media Foundation could not encode a sample");
    }

    fs::path finish(int frames) {
        check(writer->Finalize(), "MP4 finalization failed");
        writer = nullptr;
        // Reopen in passthrough mode. Verify the compressed frame count
        // without requiring a separately installed HEVC decoder.
        com_ptr<IMFSourceReader> reader;
        check(MFCreateSourceReaderFromURL(file.tmp.c_str(), nullptr, reader.put()),
              "Cannot reopen recorded MP4");
        constexpr DWORD video = MF_SOURCE_READER_FIRST_VIDEO_STREAM;
        check_hresult(reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE));
        check_hresult(reader->SetStreamSelection(video, TRUE));
        int count = 0;
        for (;;) {
            DWORD flags = 0;
            com_ptr<IMFSample> sample;
            check(reader->ReadSample(video, 0, nullptr, &flags, nullptr, sample.put()),
                  "MP4 verification failed");
            if (flags & MF_SOURCE_READERF_ERROR) throw std::runtime_error("MP4 stream read failed");
            if (sample) count++;
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        }
        if (count != frames || !count)
            throw std::runtime_error("MP4 frame count mismatch: " + std::to_string(count) + "/" +
                                     std::to_string(frames));
        if (hasAudio) {
            com_ptr<IMFMediaType> audio;
            check(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, audio.put()),
                  "Missing AAC track");
        }
        reader = nullptr;
        return file.publish();
    }
};

Movie::Movie(const Settings &s, int width, int height) : p(new Impl(s, width, height)) {}
Movie::~Movie() = default;
bool Movie::hardware() const {
    return p->hardware;
}
void Movie::frame(int index, Scene &scene, Render &render) {
    p->append(p->videoIndex, p->w * p->h * 3 / 2, index, index + 1, p->fps,
              [&](BYTE *data) { render.draw(scene, data); });
}
void Movie::sound(Audio &audio, int64_t through) {
    while (p->audioSamples < through) {
        int n = int(std::min<int64_t>(through - p->audioSamples, 2048));
        p->append(p->audioIndex, n * 4, p->audioSamples, p->audioSamples + n, 48000,
                  [&](BYTE *data) { audio.read(n, reinterpret_cast<int16_t *>(data)); });
        p->audioSamples += n;
    }
}
fs::path Movie::finish(int frames) {
    return p->finish(frames);
}
