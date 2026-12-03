// SPDX-License-Identifier: GPL-2.0-or-later
// lbp3: in-engine video recording, encoder side (see lbp3_record.h, research R16_recording.md).
#include "lbp3_record.h"
#include "lbp3_record_input.h"
#include "lbp3_runtime.h"   // lbppc (merge M-R7): the runtime's user folder
#include "bbport_settings.h" // lbppc (merge M-R7): record_* keys live in lbppc.ini

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

namespace Lbp3Record {

namespace {

using Clock = std::chrono::steady_clock;

// Starting: requested, the next frame sets the session up; Opening: the encoder thread opens the
// encoder (NVENC can take seconds while the game loads) - the video clock starts after that.
enum State : int { StateIdle, StateStarting, StateRecording, StateStopping, StateOpening };

Settings settings;
Slot slots[SlotCount];
std::function<void(uint64_t, uint64_t)> gpu_wait;

std::atomic<int> state{StateIdle};
std::mutex queue_mutex;
std::condition_variable queue_cv;
std::deque<int> queue;
std::thread worker;
std::atomic<uint32_t> session_id{0};

struct Session {
    int width = 0, height = 0, fps = 60;
    int codec = CodecHevc, rate_mode = RateBitrate, bitrate_mbps = 80, quality = 22;
    int container = ContainerMp4;
    bool audio = true, inputs = true, motion = false;
    float audio_gain = 1.0f;
    std::string path;
};
Session session;          // written by Claim before the worker starts, then read only
int64_t last_index = -1;  // present thread
std::atomic<int64_t> last_pts{-1};
std::atomic<double> clock_t0{-1.0};
int64_t claimed = 0; // present thread: video frames handed to the encoder (input log frame index) // the recording clock's zero (first frame), -1 before
std::atomic<uint64_t> frames{0}, dropped{0}, late{0};
std::atomic<double> encode_ms{0.0};

std::mutex status_mutex;
std::string status_encoder, status_error, status_file, status_last_file;

// ---- audio: every port's buffers summed into one stereo ring indexed by sample position ----
constexpr int AudioRate = 48000;
constexpr int64_t RingFrames = AudioRate * 4;
std::mutex audio_mutex;
std::vector<float> ring; // RingFrames * 2, guarded by audio_mutex
std::atomic<bool> audio_on{false};
double audio_t0 = 0.0;
int64_t audio_consumed = 0;
int64_t port_next[64];

void AudioStart(double t0) {
    std::scoped_lock lock{audio_mutex};
    ring.assign(size_t(RingFrames) * 2, 0.0f);
    audio_t0 = t0;
    audio_consumed = 0;
    std::fill(std::begin(port_next), std::end(port_next), int64_t(-1));
    audio_on = true;
}

void AudioStop() {
    std::scoped_lock lock{audio_mutex};
    audio_on = false;
    ring.clear();
    ring.shrink_to_fit();
}

void SetStatus(std::string* field, const std::string& value) {
    std::scoped_lock lock{status_mutex};
    *field = value;
}

std::string DefaultFolder() {
    // lbppc (merge M-R7): <user>/videos, the runtime's user folder (lbp3gpu_set_runtime); theirs was
    // <LBP3_DATA_DIR>/user/videos.
    const char* user = Lbp3Runtime::UserDir();
    const char* data = std::getenv("LBP3_DATA_DIR");
    std::filesystem::path base = user && *user   ? std::filesystem::path(user)
                                 : data && *data ? std::filesystem::path(data) / "user"
                                                 : std::filesystem::current_path() / "user";
    std::error_code ec;
    const auto absolute = std::filesystem::absolute(base, ec);
    return ((ec ? base : absolute) / "videos").string();
}

void SizeFor(int resolution, int source_width, int source_height, int& w, int& h) {
    switch (resolution) {
    case Res1080: w = 1920, h = 1080; break;
    case Res1440: w = 2560, h = 1440; break;
    case Res2160: w = 3840, h = 2160; break;
    case ResCustom: w = settings.custom_width, h = settings.custom_height; break;
    default: w = source_width, h = source_height; break;
    }
    w = std::clamp((w + 4) / 8 * 8, 64, 7680);
    h = std::clamp((h + 1) / 2 * 2, 64, 4320);
}

// ---- FFmpeg ----
std::string AvError(int code) {
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, text, sizeof(text));
    return text;
}

// Above -1.5 dBFS the level bends smoothly toward -0.45 dBFS instead of clipping (audio gain > 1).
float SoftLimit(float x) {
    constexpr float knee = 0.84f, ceiling = 0.95f; // -1.5 dBFS knee, -0.45 dBFS ceiling (AAC overshoot)
    const float a = std::fabs(x);
    if (!(a > knee)) {
        return std::isfinite(x) ? x : 0.0f;
    }
    const float y = knee + (ceiling - knee) * std::tanh((a - knee) / (ceiling - knee));
    return x < 0 ? -y : y;
}

void FreeSlot(void* opaque, uint8_t*) {
    slots[reinterpret_cast<intptr_t>(opaque)].state = 0;
}

// A chapter (MP4 chapter track / Matroska chapters): NLEs and players show markers as chapters.
void AddChapter(AVFormatContext* format, int64_t id, double start, double end, const std::string& title) {
    auto* chapter = static_cast<AVChapter*>(av_mallocz(sizeof(AVChapter)));
    if (!chapter) {
        return;
    }
    chapter->id = id;
    chapter->time_base = AVRational{1, 1000};
    chapter->start = int64_t(start * 1000.0 + 0.5);
    chapter->end = int64_t(end * 1000.0 + 0.5);
    av_dict_set(&chapter->metadata, "title", title.c_str(), 0);
    av_dynarray_add(&format->chapters, reinterpret_cast<int*>(&format->nb_chapters), chapter);
}

struct Encoder {
    AVFormatContext* format = nullptr;
    AVCodecContext* video = nullptr;
    AVCodecContext* audio = nullptr;
    AVStream* video_stream = nullptr;
    AVStream* audio_stream = nullptr;
    AVPacket* packet = nullptr;
    int64_t audio_pts = 0;
    std::string name;
    bool header = false;

    bool OpenVideo(const char* encoder, const Session& s) {
        const AVCodec* codec = avcodec_find_encoder_by_name(encoder);
        if (!codec) {
            return false;
        }
        const void* formats = nullptr;
        int count = 0;
        if (avcodec_get_supported_config(nullptr, codec, AV_CODEC_CONFIG_PIX_FORMAT, 0, &formats, &count) >= 0 &&
            formats) {
            const auto* list = static_cast<const AVPixelFormat*>(formats);
            if (std::find(list, list + count, AV_PIX_FMT_NV12) == list + count) {
                return false;
            }
        }
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        ctx->width = s.width;
        ctx->height = s.height;
        ctx->time_base = AVRational{1, s.fps};
        ctx->framerate = AVRational{s.fps, 1};
        ctx->pix_fmt = AV_PIX_FMT_NV12;
        ctx->gop_size = s.fps * 2;
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->colorspace = AVCOL_SPC_BT709;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = AVCOL_TRC_BT709;
        if (format->oformat->flags & AVFMT_GLOBALHEADER) {
            ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        const std::string_view n{encoder};
        const bool nvenc = n.ends_with("_nvenc"), amf = n.ends_with("_amf"), qsv = n.ends_with("_qsv");
        const bool quality = s.rate_mode == RateQuality && (nvenc || amf || qsv);
        if (!quality) {
            ctx->bit_rate = int64_t(s.bitrate_mbps) * 1000000;
            ctx->rc_max_rate = ctx->bit_rate * 3 / 2;
            ctx->rc_buffer_size = int(std::min<int64_t>(ctx->bit_rate * 2, INT32_MAX));
        }
        void* priv = ctx->priv_data;
        if (nvenc) {
            av_opt_set(priv, "preset", "p4", 0);
            av_opt_set(priv, "tune", "hq", 0);
            av_opt_set(priv, "rc", "vbr", 0);
            if (quality) {
                av_opt_set_int(priv, "cq", s.quality, 0);
            }
        } else if (amf) {
            av_opt_set(priv, "quality", "quality", 0);
            if (quality) {
                av_opt_set(priv, "rc", "cqp", 0);
                av_opt_set_int(priv, "qp_i", s.quality, 0);
                av_opt_set_int(priv, "qp_p", s.quality + 2, 0);
                av_opt_set_int(priv, "qp_b", s.quality + 4, 0);
            } else {
                av_opt_set(priv, "rc", "vbr_peak", 0);
            }
        } else if (qsv) {
            av_opt_set(priv, "preset", "slower", 0);
            if (quality) {
                ctx->global_quality = s.quality;
            }
        } else if (n.ends_with("_mf")) {
            av_opt_set(priv, "rate_control", "u_vbr", 0);
            av_opt_set(priv, "scenario", "display_remoting", 0);
            av_opt_set_int(priv, "hw_encoding", 1, 0);
        }
        const int result = avcodec_open2(ctx, codec, nullptr);
        if (result < 0) {
            std::printf("Recording: %s not available (%s)\n", encoder, AvError(result).c_str());
            avcodec_free_context(&ctx);
            return false;
        }
        video = ctx;
        name = encoder;
        return true;
    }

    bool OpenAudio() {
        const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (!codec) {
            return false;
        }
        AVCodecContext* ctx = avcodec_alloc_context3(codec);
        ctx->sample_fmt = AV_SAMPLE_FMT_FLTP;
        ctx->sample_rate = AudioRate;
        ctx->time_base = AVRational{1, AudioRate};
        ctx->bit_rate = 192000;
        av_channel_layout_default(&ctx->ch_layout, 2);
        if (format->oformat->flags & AVFMT_GLOBALHEADER) {
            ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        }
        if (avcodec_open2(ctx, codec, nullptr) < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        audio = ctx;
        return true;
    }

    bool Open(const Session& s, std::string& error) {
        int result = avformat_alloc_output_context2(&format, nullptr,
                                                    s.container == ContainerMkv ? "matroska" : "mp4",
                                                    s.path.c_str());
        if (result < 0 || !format) {
            error = "output format: " + AvError(result);
            return false;
        }
        static const char* const encoders[CodecCount][5] = {
            {"h264_nvenc", "h264_amf", "h264_qsv", "h264_mf", nullptr},
            {"hevc_nvenc", "hevc_amf", "hevc_qsv", "hevc_mf", nullptr},
            {"av1_nvenc", "av1_amf", "av1_qsv", nullptr, nullptr},
        };
        for (const char* const* e = encoders[std::clamp(s.codec, 0, CodecCount - 1)]; *e && !video; ++e) {
            OpenVideo(*e, s);
        }
        if (!video) {
            error = "no hardware encoder for this codec at this size";
            return false;
        }
        video_stream = avformat_new_stream(format, nullptr);
        avcodec_parameters_from_context(video_stream->codecpar, video);
        video_stream->time_base = video->time_base;
        video_stream->avg_frame_rate = video->framerate;
        if (s.audio && OpenAudio()) {
            audio_stream = avformat_new_stream(format, nullptr);
            avcodec_parameters_from_context(audio_stream->codecpar, audio);
            audio_stream->time_base = audio->time_base;
        }
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(s.path).parent_path(), ec);
        result = avio_open(&format->pb, s.path.c_str(), AVIO_FLAG_WRITE);
        if (result < 0) {
            error = "cannot write " + s.path + ": " + AvError(result);
            return false;
        }
        // MP4 makes its chapter track at the header: one chapter now, the markers are added before the trailer.
        if (s.inputs && s.container == ContainerMp4) {
            AddChapter(format, 0, 0.0, 0.001, "Start");
        }
        result = avformat_write_header(format, nullptr);
        if (result < 0) {
            error = "header: " + AvError(result);
            return false;
        }
        header = true;
        packet = av_packet_alloc();
        return true;
    }

    void Drain(AVCodecContext* ctx, AVStream* stream) {
        while (avcodec_receive_packet(ctx, packet) == 0) {
            av_packet_rescale_ts(packet, ctx->time_base, stream->time_base);
            packet->stream_index = stream->index;
            av_interleaved_write_frame(format, packet);
        }
    }

    void Video(int index) {
        Slot& slot = slots[index];
        const int w = video->width, h = video->height;
        AVFrame* frame = av_frame_alloc();
        frame->format = AV_PIX_FMT_NV12;
        frame->width = w;
        frame->height = h;
        frame->color_range = AVCOL_RANGE_MPEG;
        frame->colorspace = AVCOL_SPC_BT709;
        frame->color_primaries = AVCOL_PRI_BT709;
        frame->color_trc = AVCOL_TRC_BT709;
        auto* data = static_cast<uint8_t*>(slot.data);
        frame->buf[0] = av_buffer_create(data, size_t(w) * h * 3 / 2, FreeSlot,
                                         reinterpret_cast<void*>(intptr_t(index)), AV_BUFFER_FLAG_READONLY);
        frame->data[0] = data;
        frame->data[1] = data + size_t(w) * h;
        frame->linesize[0] = frame->linesize[1] = w;
        frame->pts = slot.pts;
        slot.state = 3;
        const int result = avcodec_send_frame(video, frame);
        av_frame_free(&frame); // the slot is free once the encoder has let go of it too
        if (result < 0) {
            std::printf("Recording: video frame %lld rejected (%s)\n", (long long)slot.pts, AvError(result).c_str());
        }
        Drain(video, video_stream);
    }

    // Audio up to `until` seconds of the recording clock.
    void Audio(double until) {
        if (!audio) {
            return;
        }
        const int64_t target = int64_t(until * AudioRate);
        const int n = audio->frame_size > 0 ? audio->frame_size : 1024;
        while (audio_pts + n <= target) {
            AVFrame* frame = av_frame_alloc();
            frame->format = AV_SAMPLE_FMT_FLTP;
            frame->sample_rate = AudioRate;
            frame->nb_samples = n;
            av_channel_layout_default(&frame->ch_layout, 2);
            if (av_frame_get_buffer(frame, 0) < 0) {
                av_frame_free(&frame);
                return;
            }
            auto* left = reinterpret_cast<float*>(frame->data[0]);
            auto* right = reinterpret_cast<float*>(frame->data[1]);
            {
                std::scoped_lock lock{audio_mutex};
                for (int i = 0; i < n; ++i) {
                    const int64_t pos = audio_pts + i;
                    if (ring.empty()) {
                        left[i] = right[i] = 0.0f;
                        continue;
                    }
                    float* sample = &ring[size_t(pos % RingFrames) * 2];
                    left[i] = SoftLimit(sample[0]);
                    right[i] = SoftLimit(sample[1]);
                    sample[0] = sample[1] = 0.0f;
                }
                audio_consumed = audio_pts + n;
            }
            frame->pts = audio_pts;
            audio_pts += n;
            avcodec_send_frame(audio, frame);
            av_frame_free(&frame);
            Drain(audio, audio_stream);
        }
    }

    // The recording's markers as chapters ("Start", "Marker 1", ...), before the trailer.
    void Chapters(double duration) {
        if (!format) {
            return;
        }
        const auto marks = Lbp3RecordInput::Markers();
        for (unsigned i = 0; i < format->nb_chapters; ++i) {
            av_dict_free(&format->chapters[i]->metadata);
            av_freep(&format->chapters[i]);
        }
        av_freep(&format->chapters);
        format->nb_chapters = 0;
        if (marks.empty()) {
            if (format->oformat && std::string_view(format->oformat->name).find("mp4") != std::string_view::npos) {
                AddChapter(format, 0, 0.0, duration, "Start");
            }
            return;
        }
        AddChapter(format, 0, 0.0, marks[0].time, "Start");
        for (size_t i = 0; i < marks.size(); ++i) {
            const double end = i + 1 < marks.size() ? marks[i + 1].time : duration;
            AddChapter(format, marks[i].number, marks[i].time, std::max(end, marks[i].time + 0.001),
                       "Marker " + std::to_string(marks[i].number) + " (P" + std::to_string(marks[i].player) + ")");
        }
    }

    void Finish() {
        if (header) {
            if (video) {
                avcodec_send_frame(video, nullptr);
                Drain(video, video_stream);
            }
            if (audio) {
                avcodec_send_frame(audio, nullptr);
                Drain(audio, audio_stream);
            }
            av_write_trailer(format);
        }
        if (format && format->pb) {
            avio_closep(&format->pb);
        }
        avcodec_free_context(&video);
        avcodec_free_context(&audio);
        av_packet_free(&packet);
        avformat_free_context(format);
        format = nullptr;
    }
};

void Worker() {
    const Session s = session;
    Encoder encoder;
    std::string error;
    if (s.inputs) { // before the encoder opens: the pads are read meanwhile, frame 0 has a state
        static const char* const codec_names[] = {"h264", "hevc", "av1"};
        Lbp3RecordInput::Meta meta;
        meta.video = std::filesystem::path(s.path).filename().string();
        meta.codec = codec_names[std::clamp(s.codec, 0, 2)];
        meta.container = s.container == ContainerMkv ? "mkv" : "mp4";
        meta.width = s.width;
        meta.height = s.height;
        meta.fps = s.fps;
        meta.motion = s.motion;
        std::error_code dir_error;
        std::filesystem::create_directories(std::filesystem::path(s.path).parent_path(), dir_error);
        Lbp3RecordInput::Begin((std::filesystem::path(s.path).parent_path() /
                                std::filesystem::path(s.path).stem()).string(),
                               meta);
    }
    const auto open_start = Clock::now();
    const bool ok = encoder.Open(s, error);
    std::printf("Recording: encoder opened in %.0f ms\n",
                std::chrono::duration<double, std::milli>(Clock::now() - open_start).count());
    if (ok) {
        std::printf("Recording: %s %dx%d %d fps -> %s\n", encoder.name.c_str(), s.width, s.height, s.fps,
                    s.path.c_str());
        SetStatus(&status_encoder, encoder.name);
        SetStatus(&status_error, "");
    } else {
        std::printf("Recording failed: %s\n", error.c_str());
        SetStatus(&status_error, error);
        state = StateStopping;
    }
    if (ok) {
        Lbp3RecordInput::SetEncoder(encoder.name);
    } else {
        Lbp3RecordInput::Abort();
    }
    if (ok) {
        int opening = StateOpening;
        state.compare_exchange_strong(opening, StateRecording); // unless stopped meanwhile
    }
    double busy_total = 0.0, wait_total = 0.0;
    uint64_t busy_frames = 0;
    for (;;) {
        int index = -1;
        {
            std::unique_lock lock{queue_mutex};
            queue_cv.wait_for(lock, std::chrono::milliseconds(20),
                              [] { return !queue.empty() || state == StateStopping; });
            if (!queue.empty()) {
                index = queue.front();
                queue.pop_front();
            } else if (state == StateStopping) {
                // A frame claimed just before the stop is still being recorded: take it too.
                const bool filling = std::any_of(std::begin(slots), std::end(slots),
                                                 [](const Slot& slot) { return slot.state == 1; });
                static int waits = 0;
                if (!filling || ++waits > 50) {
                    waits = 0;
                    break;
                }
                continue;
            }
        }
        if (index >= 0) {
            const auto start = Clock::now();
            if (gpu_wait) {
                gpu_wait(slots[index].semaphore, slots[index].tick);
            }
            const auto ready = Clock::now();
            if (ok) {
                encoder.Video(index);
                ++frames;
                last_pts = slots[index].pts;
            } else {
                slots[index].state = 0;
            }
            const double busy = std::chrono::duration<double, std::milli>(Clock::now() - ready).count();
            if (std::chrono::duration<double, std::milli>(ready - start).count() > 50.0) {
                ++late;
            }
            busy_total += busy;
            wait_total += std::chrono::duration<double, std::milli>(ready - start).count();
            if (++busy_frames % 300 == 0) {
                encode_ms = busy_total / 300.0;
                std::printf("Recording: encoder %.2f ms/frame, GPU wait %.2f ms/frame, %llu frames, %llu dropped\n",
                            busy_total / 300.0, wait_total / 300.0, (unsigned long long)frames.load(),
                            (unsigned long long)dropped.load());
                busy_total = wait_total = 0.0;
            }
        }
        if (ok && clock_t0 >= 0.0) {
            encoder.Audio(Now() - clock_t0 - 0.25);
        }
        Lbp3RecordInput::Flush();
    }
    if (ok && clock_t0 >= 0.0) {
        // Audio to the end of the last frame (the ports write up to ~0.25 s later).
        const double end = double(last_pts.load() + 1) / s.fps;
        for (int i = 0; i < 50 && Now() - clock_t0 < end + 0.25; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        encoder.Audio(end);
    }
    if (ok && s.inputs) {
        encoder.Chapters(double(last_pts.load() + 1) / s.fps);
    }
    encoder.Finish();
    AudioStop();
    Lbp3RecordInput::End(frames);
    for (Slot& slot : slots) { // only when an encoder failed to open
        int queued = 2;
        slot.state.compare_exchange_strong(queued, 0);
    }
    if (ok) {
        std::printf("Recording: finished %s (%llu frames, %llu dropped)\n", s.path.c_str(),
                    (unsigned long long)frames.load(), (unsigned long long)dropped.load());
        SetStatus(&status_last_file, s.path);
    }
    SetStatus(&status_file, "");
    state = StateIdle;
}

std::string TimeName(int container) {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char name[64];
    std::strftime(name, sizeof(name), "LBPPC_%Y-%m-%d_%H-%M-%S", &tm); // lbppc: LBPPC_ (theirs LBP3_)
    return std::string(name) + (container == ContainerMkv ? ".mkv" : ".mp4");
}

} // namespace

Settings& Get() {
    return settings;
}

double Now() {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

namespace {
std::mutex marker_key_mutex;
std::string marker_key = "M";
} // namespace

std::string MarkerKey() {
    std::scoped_lock lock{marker_key_mutex};
    return marker_key;
}

void SetMarkerKey(const std::string& key) {
    std::scoped_lock lock{marker_key_mutex};
    marker_key = key;
}

std::string Folder() {
    return settings.folder.empty() ? DefaultFolder() : settings.folder;
}

bool SetKey(const std::string& key, const std::string& value) {
    const int i = std::atoi(value.c_str());
    if (key == "record_resolution") {
        int w = 0, h = 0;
        if (value == "game") settings.resolution = ResGame;
        else if (value == "1080p") settings.resolution = Res1080;
        else if (value == "1440p") settings.resolution = Res1440;
        else if (value == "2160p" || value == "4k") settings.resolution = Res2160;
        else if (std::sscanf(value.c_str(), "%dx%d", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 7680 && h <= 4320) {
            settings.resolution = ResCustom;
            settings.custom_width = w;
            settings.custom_height = h;
        }
    } else if (key == "record_fps") {
        settings.fps = i == 30 ? 30 : 60;
    } else if (key == "record_codec") {
        settings.codec = value == "h264" ? CodecH264 : value == "av1" ? CodecAv1 : CodecHevc;
    } else if (key == "record_rate") {
        settings.rate_mode = value == "quality" ? RateQuality : RateBitrate;
    } else if (key == "record_bitrate") {
        settings.bitrate_mbps = std::clamp(i, 2, 400);
    } else if (key == "record_quality") {
        settings.quality = std::clamp(i, 1, 51);
    } else if (key == "record_container") {
        settings.container = value == "mkv" ? ContainerMkv : ContainerMp4;
    } else if (key == "record_audio") {
        settings.audio = i != 0;
    } else if (key == "record_inputs") {
        settings.inputs = i != 0;
    } else if (key == "record_marker") {
        static const char* const names[] = {"touchpad", "r1", "l1", "r3", "l3", "key"};
        for (int m = 0; m < 6; ++m) {
            if (value == names[m]) settings.marker = m;
        }
    } else if (key == "record_marker_key") {
        SetMarkerKey(value);
    } else if (key == "record_marker_pass") {
        settings.marker_pass = i != 0;
    } else if (key == "record_motion") {
        settings.motion = i != 0;
    } else if (key == "record_audio_gain") {
        const float g = float(std::atof(value.c_str()));
        settings.audio_gain = g >= 0.25f && g <= 8.0f ? g : 1.0f;
    } else if (key == "record_folder") {
        settings.folder = value;
    } else {
        return false;
    }
    return true;
}

void SaveKeys(FILE* file) {
    static const char* const resolutions[] = {"game", "1080p", "1440p", "2160p"};
    const int r = settings.resolution;
    if (r == ResCustom) {
        std::fprintf(file, "record_resolution=%dx%d\n", settings.custom_width.load(), settings.custom_height.load());
    } else {
        std::fprintf(file, "record_resolution=%s\n", resolutions[std::clamp(r, 0, 3)]);
    }
    static const char* const codecs[] = {"h264", "hevc", "av1"};
    std::fprintf(file,
                 "record_fps=%d\nrecord_codec=%s\nrecord_rate=%s\nrecord_bitrate=%d\nrecord_quality=%d\n"
                 "record_container=%s\nrecord_audio=%d\nrecord_inputs=%d\nrecord_folder=%s\n",
                 settings.fps.load(), codecs[std::clamp(settings.codec.load(), 0, 2)],
                 settings.rate_mode == RateQuality ? "quality" : "bitrate", settings.bitrate_mbps.load(),
                 settings.quality.load(), settings.container == ContainerMkv ? "mkv" : "mp4",
                 int(settings.audio.load()), int(settings.inputs.load()), settings.folder.c_str());
    static const char* const marker_names[] = {"touchpad", "r1", "l1", "r3", "l3", "key"};
    std::fprintf(file, "record_marker=%s\nrecord_marker_key=%s\nrecord_marker_pass=%d\nrecord_motion=%d\n"
                       "record_audio_gain=%.2f\n",
                 marker_names[std::clamp(settings.marker.load(), 0, 5)], MarkerKey().c_str(),
                 int(settings.marker_pass.load()), int(settings.motion.load()), settings.audio_gain.load());
}

namespace {
// lbppc (merge M-R7): their lbp3.ini record_* keys, read and written with lbppc.ini (BbSettings).
[[maybe_unused]] const bool keys_registered =(BbSettings::RegisterKeys(&SetKey, &SaveKeys), true);
} // namespace

void Toggle() {
    int s = state;
    // lbppc (merge M-R7): video recording is off unless the menu's Recording page (lbppc.ini recording=1) turned it
    // on; stopping always works.
    if (s == StateIdle && !BbSettings::Get().recording) {
        std::printf("Recording: off (menu > Recording, lbppc.ini recording=1)\n");
        return;
    }
    if (s == StateIdle) {
        state.compare_exchange_strong(s, StateStarting);
    } else if (s == StateStarting) {
        state.compare_exchange_strong(s, StateIdle);
    } else if (s == StateRecording || s == StateOpening) {
        state.compare_exchange_strong(s, StateStopping);
    }
    queue_cv.notify_all();
}

bool Active() {
    return state != StateIdle;
}

void Shutdown(int ms) {
    int s = StateStarting;
    state.compare_exchange_strong(s, StateIdle);
    s = StateOpening;
    state.compare_exchange_strong(s, StateStopping);
    s = StateRecording;
    if (state.compare_exchange_strong(s, StateStopping)) {
        std::puts("Recording: finishing the file before exit");
    }
    queue_cv.notify_all();
    const auto deadline = Clock::now() + std::chrono::milliseconds(ms);
    while (state != StateIdle && Clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (state == StateIdle && worker.joinable()) {
        worker.join();
    }
}

Status GetStatus() {
    Status st;
    const int s = state;
    st.active = s != StateIdle;
    st.stopping = s == StateStopping;
    if (s == StateRecording || s == StateStopping || s == StateOpening) {
        st.seconds = clock_t0 >= 0.0 ? std::max(0.0, Now() - clock_t0) : 0.0;
        st.width = session.width;
        st.height = session.height;
        st.fps = session.fps;
    }
    st.frames = frames;
    st.dropped = dropped;
    st.late = late;
    st.encode_ms = encode_ms;
    std::scoped_lock lock{status_mutex};
    st.encoder = status_encoder;
    st.file = status_file;
    st.error = status_error;
    st.last_file = status_last_file;
    return st;
}

Slot& GetSlot(int index) {
    return slots[index];
}

void SetGpuWait(std::function<void(uint64_t, uint64_t)> wait) {
    gpu_wait = std::move(wait);
}

int Claim(double t, int source_width, int source_height, int& width, int& height, uint32_t& session_out) {
    int s = state;
    if (s == StateStarting) {
        if (worker.joinable()) {
            worker.join(); // the previous recording's thread has finished (state was idle)
        }
        Session next;
        SizeFor(settings.resolution, source_width, source_height, next.width, next.height);
        next.fps = settings.fps == 30 ? 30 : 60;
        next.codec = settings.codec;
        next.rate_mode = settings.rate_mode;
        next.bitrate_mbps = settings.bitrate_mbps;
        next.quality = settings.quality;
        next.container = settings.container;
        next.audio = settings.audio;
        next.inputs = settings.inputs;
        next.motion = settings.motion;
        next.audio_gain = settings.audio_gain;
        next.path = (std::filesystem::path(Folder()) / TimeName(next.container)).string();
        session = next;
        last_index = -1;
        last_pts = -1;
        clock_t0 = -1.0;
        claimed = 0;
        frames = dropped = late = 0;
        encode_ms = 0.0;
        SetStatus(&status_file, next.path);
        SetStatus(&status_encoder, "");
        SetStatus(&status_error, "");
        ++session_id;
        if (!state.compare_exchange_strong(s, StateOpening)) {
            return -1;
        }
        worker = std::thread(Worker);
        return -1;
    }
    if (s != StateRecording) {
        return -1;
    }
    // Frames on the output rate: the next slot once the frame is at least 3/4 of a frame
    // interval past the last one taken; a longer gap skips slots (the player holds the frame).
    if (last_index < 0) { // the first frame since the encoder opened: the clock starts here
        clock_t0 = t;
        Lbp3RecordInput::SetClock(t);
        if (session.audio) {
            AudioStart(t);
        }
    }
    const double expected = (t - clock_t0) * session.fps;
    int64_t index = 0;
    if (last_index >= 0) {
        if (expected < double(last_index) + 0.75) {
            return -1;
        }
        index = expected < double(last_index) + 1.75 ? last_index + 1 : int64_t(std::llround(expected));
    }
    last_index = index;
    for (int i = 0; i < SlotCount; ++i) {
        int free = 0;
        if (slots[i].state.compare_exchange_strong(free, 1)) {
            slots[i].pts = index;
            Lbp3RecordInput::Frame(claimed++, index, t - clock_t0);
            width = session.width;
            height = session.height;
            session_out = session_id;
            return i;
        }
    }
    ++dropped;
    return -1;
}

void Submit(int index, uint64_t semaphore, uint64_t tick) {
    Slot& slot = slots[index];
    slot.semaphore = semaphore;
    slot.tick = tick;
    {
        std::scoped_lock lock{queue_mutex};
        slot.state = 2;
        queue.push_back(index);
    }
    queue_cv.notify_all();
}

bool Idle() {
    return state == StateIdle &&
           std::all_of(std::begin(slots), std::end(slots), [](const Slot& slot) { return slot.state == 0; });
}

} // namespace Lbp3Record

extern "C" void lbp3_record_audio(int port, const void* data, int frames, int channels, int is_float) {
    using namespace Lbp3Record;
    if (!audio_on.load(std::memory_order_relaxed) || !data || frames <= 0 || channels <= 0) {
        return;
    }
    const double now = Now();
    std::scoped_lock lock{audio_mutex};
    if (!audio_on || ring.empty()) {
        return;
    }
    // The buffer just handed over ends now; each port continues where its last one ended
    // unless it drifted more than 100 ms from the clock (stall, reopened port).
    const int64_t wall = int64_t(std::llround((now - audio_t0) * AudioRate)) - frames;
    int64_t& next = port_next[port & 63];
    if (next < 0 || std::llabs(next - wall) > AudioRate / 10) {
        next = wall;
    }
    const int64_t start = next;
    next += frames;
    const auto sample = [&](int f, int c) -> float {
        const size_t i = size_t(f) * size_t(channels) + size_t(c);
        if (is_float) {
            float v;
            std::memcpy(&v, static_cast<const char*>(data) + i * 4, 4);
            return v;
        }
        int16_t v;
        std::memcpy(&v, static_cast<const char*>(data) + i * 2, 2);
        return float(v) / 32768.0f;
    };
    constexpr float k = 0.7071f;
    const float gain = session.audio_gain; // F1 > Recording > Audio gain
    for (int f = 0; f < frames; ++f) {
        const int64_t pos = start + f;
        if (pos < audio_consumed || pos >= audio_consumed + RingFrames) {
            continue;
        }
        float l, r;
        if (channels == 1) {
            l = r = sample(f, 0);
        } else if (channels == 8) { // SDL 7.1 order: FL FR FC LFE BL BR SL SR
            const float c = sample(f, 2) * k;
            l = sample(f, 0) + c + (sample(f, 4) + sample(f, 6)) * k;
            r = sample(f, 1) + c + (sample(f, 5) + sample(f, 7)) * k;
        } else {
            l = sample(f, 0);
            r = sample(f, 1);
        }
        float* out = &ring[size_t(pos % RingFrames) * 2];
        out[0] += l * gain;
        out[1] += r * gain;
    }
}
