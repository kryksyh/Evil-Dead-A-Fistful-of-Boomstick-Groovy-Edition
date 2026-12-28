#define SDL_MAIN_HANDLED
#include <SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <string>
#include <vector>
#include <strings.h>
#include "movie_input.h"
#include "frontend_settings.h"
#include "game_audio_options.h"
#include "game_focus.h"
#include "platform/host_time.h"
#define _stricmp strcasecmp
#include "disc_movies.h"
#undef _stricmp
extern "C" {
#include "video_player.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
}
const char *movieAudioOutput();

namespace {
// One guest movie request owns playback. The game thread reads the local
// XMV stream while SDL events and video presentation stay on the main thread.
struct Movie {
    DiscMovie disc{};
    AVFormatContext *file{};
    AVCodecContext *codec{};
    AVPacket *packet = av_packet_alloc();
    AVFrame *decoded = av_frame_alloc();
    std::deque<AVFrame *> video;
    int videoIndex{}, audioIndex{};
    SDL_AudioDeviceID sound{};
    SDL_Texture *texture{};
    int oldW{}, oldH{};
    bool visible{}, started{}, skipped{};
    unsigned held{};
    int64_t origin{};
    int64_t skipMs{};
    std::vector<uint8_t> scaled;

    ~Movie() {
        if (sound) SDL_CloseAudioDevice(sound);
        if (visible) xbox_HostWindowCall([](void *context) {
            auto &m = *static_cast<Movie *>(context);
            SDL_DestroyTexture(m.texture);
            SDL_RenderSetLogicalSize(xbox_FramebufferRenderer(),m.oldW,m.oldH);
            xbox_FramebufferMovieVisible(0);
        },this);
        for (auto *frame : video) av_frame_free(&frame);
        av_frame_free(&decoded);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
        avformat_close_input(&file);
    }

    bool open() {
        std::string path = std::string("game/XMV/") + disc.mode + "/" + disc.name + ".xmv";
        if (!packet || !decoded || avformat_open_input(&file,path.c_str(),av_find_input_format("xmv"),nullptr)<0 ||
            avformat_find_stream_info(file,nullptr)<0) return false;
        const AVCodec *decoder = nullptr;
        videoIndex = av_find_best_stream(file,AVMEDIA_TYPE_VIDEO,-1,-1,&decoder,0);
        if (videoIndex < 0 || !decoder) return false;
        codec = avcodec_alloc_context3(decoder);
        if (!codec || avcodec_parameters_to_context(codec,file->streams[videoIndex]->codecpar)<0 ||
            avcodec_open2(codec,decoder,nullptr)<0) return false;
        audioIndex = av_find_best_stream(file,AVMEDIA_TYPE_AUDIO,-1,-1,nullptr,0);
        if (audioIndex >= 0) {
            auto *params = file->streams[audioIndex]->codecpar;
            // The retail audio packets are already interleaved stereo PCM.
            if (params->codec_id == AV_CODEC_ID_PCM_S16LE && params->ch_layout.nb_channels == 2) {
                SDL_AudioSpec want{};
                want.channels = 2;
                want.freq = params->sample_rate;
                want.format = AUDIO_S16LSB;
                want.samples = 1024;
                sound = SDL_OpenAudioDevice(movieAudioOutput(),0,&want,nullptr,0);
                if (!sound && movieAudioOutput()) sound = SDL_OpenAudioDevice(nullptr,0,&want,nullptr,0);
                if (!sound) std::fprintf(stderr,"[Movie] Audio device: %s\n",SDL_GetError());
            }
        }
        skipMs = disc_movie_start_ms(&disc,file->duration/1000);
        held = skip_pressed(disc.frontend);
        return xbox_HostWindowCall([](void *context) {
            auto &m = *static_cast<Movie *>(context);
            auto *renderer = xbox_FramebufferRenderer();
            m.texture = SDL_CreateTexture(renderer,SDL_PIXELFORMAT_IYUV,SDL_TEXTUREACCESS_STREAMING,
                                          m.codec->width,m.codec->height);
            if (!m.texture) return;
            SDL_RenderGetLogicalSize(renderer,&m.oldW,&m.oldH);
            SDL_RenderSetLogicalSize(renderer,0,0);
            xbox_FramebufferMovieVisible(1);
            m.visible = true;
        },this) && visible;
    }

    void present() {
        auto *renderer = xbox_FramebufferRenderer();
        auto *frame = video.front();
        int w, h;
        SDL_GetRendererOutputSize(renderer,&w,&h);
        if (w <= 0 || h <= 0) return;
        if (SDL_UpdateYUVTexture(texture,nullptr,frame->data[0],frame->linesize[0],frame->data[1],
                                 frame->linesize[1],frame->data[2],frame->linesize[2])) return;
        float aspect = disc.widescreen ? 16.f/9 : 4.f/3;
        int dh = int(std::lround(recomp_movie_fill() ? std::max(float(h),w/aspect) : std::min(float(h),w/aspect)));
        int dw = int(std::lround(dh*aspect));
        SDL_Rect target{(w-dw)/2,(h-dh)/2,dw,dh};
        SDL_SetRenderDrawColor(renderer,0,0,0,255);
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer,texture,nullptr,&target);
        SDL_RenderPresent(renderer);
    }

    int64_t millis(int index, int64_t pts) {
        if (pts == AV_NOPTS_VALUE) return 0;
        return av_rescale_q(pts,file->streams[index]->time_base,AVRational{1,1000}) - skipMs;
    }

    bool showNext() {
        if (!started) {
            started = true;
            origin = xbox_HostNowNs();
            if (sound) SDL_PauseAudioDevice(sound,0);
        }
        int64_t pts = millis(videoIndex,video.front()->best_effort_timestamp);
        for (;;) {
            if (game_focus_paused()) {
                if (sound) SDL_PauseAudioDevice(sound,1);
                auto before = xbox_HostNowNs();
                game_focus_wait();
                origin += xbox_HostNowNs() - before;
                if (sound) SDL_PauseAudioDevice(sound,0);
            }
            const unsigned down = skip_pressed(disc.frontend);
            if (down & ~held) {
                heldAfterMovie = down;
                skipped = true;
                return false;
            }
            held = down;
            int64_t delay = pts - (int64_t(xbox_HostNowNs())-origin)/1000000;
            if (delay <= 0) break;
            SDL_Delay(unsigned(std::min<int64_t>(delay,5)));
        }
        if (!xbox_HostWindowCall([](void *arg) { static_cast<Movie *>(arg)->present(); },this)) return false;
        av_frame_free(&video.front());
        video.pop_front();
        return true;
    }

    bool decode(AVPacket *input) {
        if (avcodec_send_packet(codec,input)<0) return false;
        while (avcodec_receive_frame(codec,decoded)>=0) {
            if (decoded->format!=AV_PIX_FMT_YUV420P || decoded->width!=codec->width ||
                decoded->height!=codec->height) return false;
            if (millis(videoIndex,decoded->best_effort_timestamp)<0) continue;
            auto *frame = av_frame_clone(decoded);
            if (!frame) return false;
            video.push_back(frame);
            // A short preroll queues sound before the first video deadline.
            if (video.size() >= 5 && !showNext()) return false;
        }
        return true;
    }

    bool play() {
        while (av_read_frame(file,packet)>=0) {
            if (packet->stream_index == videoIndex) {
                if (!decode(packet)) return false;
            } else if (sound && packet->stream_index == audioIndex && millis(audioIndex,packet->pts)>=0) {
                long volume = disc_movie_volume(&disc,game_audio_movie_volume());
                int gain = int(std::lround(SDL_MIX_MAXVOLUME*std::pow(10.,volume/2000.)));
                scaled.assign(packet->size,0);
                SDL_MixAudioFormat(scaled.data(),packet->data,AUDIO_S16LSB,packet->size,
                                   std::clamp(gain,0,SDL_MIX_MAXVOLUME));
                SDL_QueueAudio(sound,scaled.data(),packet->size);
            }
            av_packet_unref(packet);
        }
        if (!decode(nullptr)) return false;
        while (!video.empty()) if (!showNext()) return false;
        return started;
    }
};
}

extern "C" void recomp_play_story_intro(const char *path) {
    Movie movie;
    if (!find_disc_movie(path,&movie.disc)) return;
    auto off = [](const char *key) { auto *v = std::getenv(key); return v && *v == '0'; };
    if (off("RECOMP_SKIP_XMV") || off("RECOMP_MOVIES") ||
        (!strcmp(movie.disc.name,"intro") && off("RECOMP_STORY_INTRO"))) return;
    std::fprintf(stderr,"[Movie] %s %s, %s\n",movie.disc.name,movie.disc.mode,recomp_movie_fill()?"fill":"fit");
    if (!movie.open() || (!movie.play() && !movie.skipped))
        std::fprintf(stderr,"[Movie] Could not play %s\n",movie.disc.name);
}
