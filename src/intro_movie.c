#define COBJMACROS
#include "input/xinput_xbox.h"
#include <dshow.h>
#include "debug_menu.h"
#include "game_audio_options.h"
#include "host/windows/audio.h"
#include "game_focus.h"
#include "game_window.h"
#include "movie_layout.h"
#include "disc_movies.h"
#include "lake_result.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
extern void xbox_FramebufferMovieVisible(int visible);
extern HRESULT movie_connect_framebuffer(IGraphBuilder *graph, const WCHAR *filename, int widescreen,
                                         long *width, long *height, const LakeResult *result);

enum { movieStart = 1, movieBack = 2, movieAccept = 4 };
static unsigned heldAfterMovie;

static unsigned movie_buttons(const XBOX_INPUT_STATE *state)
{
    return (state->Gamepad.wButtons & XBOX_GAMEPAD_START ? movieStart : 0) |
           (state->Gamepad.bAnalogButtons[XBOX_BUTTON_B] ? movieBack : 0) |
           (state->Gamepad.bAnalogButtons[XBOX_BUTTON_A] ? movieAccept : 0);
}

static unsigned skip_pressed(int frontend)
{
    extern DWORD recomp_player_one_state(XBOX_INPUT_STATE * state);
    XBOX_INPUT_STATE pad;
    if (recomp_player_one_state(&pad)) return 0;
    return movie_buttons(&pad) & (movieStart | movieBack | (frontend ? movieAccept : 0));
}

void recomp_filter_movie_skip(XBOX_INPUT_STATE *state)
{
    heldAfterMovie &= movie_buttons(state);
    if (heldAfterMovie & movieStart) state->Gamepad.wButtons &= ~XBOX_GAMEPAD_START;
    if (heldAfterMovie & movieBack) state->Gamepad.bAnalogButtons[XBOX_BUTTON_B] = 0;
    if (heldAfterMovie & movieAccept) state->Gamepad.bAnalogButtons[XBOX_BUTTON_A] = 0;
}

/* Seek the graph as a unit before Run, so sound and picture share the
 * same start point. Non-seekable graphs keep normal playback from zero. */
static int seek_gameplay_reel(IGraphBuilder *graph, const DiscMovie *disc)
{
    if (!disc || !disc->attract) return 0;
    IMediaSeeking *seek = NULL;
    if (FAILED(IGraphBuilder_QueryInterface(graph, &IID_IMediaSeeking, (void **)&seek))) return 0;
    LONGLONG duration = 0;
    int moved = 0;
    if (IMediaSeeking_IsUsingTimeFormat(seek, &TIME_FORMAT_MEDIA_TIME) == S_OK &&
        IMediaSeeking_GetDuration(seek, &duration) == S_OK) {
        /* DirectShow media time is in 100 ns units. */
        LONGLONG start = 10000LL * disc_movie_start_ms(disc, duration / 10000);
        if (start > 0)
            moved = IMediaSeeking_SetPositions(seek, &start, AM_SEEKING_AbsolutePositioning,
                                               NULL, AM_SEEKING_NoPositioning) == S_OK;
    }
    IMediaSeeking_Release(seek);
    return moved;
}

static HRESULT play_movie(HWND parent, const WCHAR *filename, const DiscMovie *disc, const LakeResult *result)
{
    /* The custom Lake movies are widescreen and use the story skip controls. */
    const int widescreen = disc ? disc->widescreen : 1;
    const int frontend = disc && disc->frontend;
    IGraphBuilder *graph = NULL;
    IMediaControl *control = NULL;
    IBasicAudio *audio = NULL;
    long applied_volume = 1;
    int focus_paused = 0;
    IMediaEvent *events = NULL;
    IVideoWindow *video = NULL;
    IBasicVideo *format = NULL;
    long width = 0, height = 0;
    RECT previous = {0};
    HRESULT hr = CoCreateInstance(&CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER, &IID_IGraphBuilder, (void **)&graph);
    if (FAILED(hr))
        goto done;
    game_audio_prepare_movie(graph);
    hr = movie_connect_framebuffer(graph, filename, widescreen, &width, &height, result);
    int shared_presenter = SUCCEEDED(hr);
    if (!shared_presenter) {
        /* Keep the original player available for codecs or Windows editions
         * that cannot deliver RGB frames. Start with a clean graph. */
        fprintf(stderr, "[MOVIE] Frame delivery unavailable (%08lX), using video window\n", (unsigned long)hr);
        IGraphBuilder_Release(graph);
        graph = NULL;
        hr = CoCreateInstance(&CLSID_FilterGraph, NULL, CLSCTX_INPROC_SERVER, &IID_IGraphBuilder, (void **)&graph);
        if (FAILED(hr)) goto done;
        game_audio_prepare_movie(graph);
        hr = IGraphBuilder_RenderFile(graph, filename, NULL);
        if (FAILED(hr)) goto done;
    }
    int fade_in = seek_gameplay_reel(graph, disc);
    /* A partial graph can still play the picture. Check for an actual audio
     * renderer because DirectShow exposes IBasicAudio even without one. */
    long volume;
    HRESULT audio_hr = IGraphBuilder_QueryInterface(graph, &IID_IBasicAudio, (void **)&audio);
    if (SUCCEEDED(audio_hr))
    {
        audio_hr = IBasicAudio_get_Volume(audio, &volume);
        if (SUCCEEDED(audio_hr)) {
            applied_volume = fade_in ? -10000 : disc_movie_volume(disc, game_audio_movie_volume());
            IBasicAudio_put_Volume(audio, applied_volume);
        } else {
            IBasicAudio_Release(audio);
            audio = NULL;
        }
    }
    if (SUCCEEDED(audio_hr))
        fprintf(stderr, "[MOVIE] Stereo audio renderer connected\n");
    else
        fprintf(stderr, "[MOVIE] Audio renderer unavailable: %08lX\n", (unsigned long)audio_hr);
#define GET_INTERFACE(i, p)                                                                                            \
    do                                                                                                                 \
    {                                                                                                                  \
        hr = IGraphBuilder_QueryInterface(graph, &IID_##i, (void **)&p);                                               \
        if (FAILED(hr))                                                                                                \
            goto done;                                                                                                 \
    } while (0)
    GET_INTERFACE(IMediaControl, control);
    GET_INTERFACE(IMediaEvent, events);
    if (!shared_presenter) {
        GET_INTERFACE(IVideoWindow, video);
        GET_INTERFACE(IBasicVideo, format);
        hr = IBasicVideo_GetVideoSize(format, &width, &height);
        if (FAILED(hr) || width <= 0 || height <= 0) {
            hr = VFW_E_INVALIDMEDIATYPE;
            goto done;
        }
        hr = IVideoWindow_put_Owner(video, (OAHWND)parent);
        if (FAILED(hr)) goto done;
        IVideoWindow_put_WindowStyle(video, WS_CHILD | WS_CLIPSIBLINGS);
        IVideoWindow_put_MessageDrain(video, (OAHWND)parent);
        IVideoWindow_put_AutoShow(video, OAFALSE);
    }
#undef GET_INTERFACE
    MovieLayout framing = movie_layout(width,height,widescreen,recomp_movie_fill(),movie_output());
    hr = IMediaControl_Run(control);
    if (FAILED(hr))
        goto done;
    fprintf(stderr, "[MOVIE] Playing %ls (%ldx%ld), picture %ldx%ld in %ldx%ld, output %ux%u\n",
            filename,width,height,framing.width,framing.height,framing.canvas_w,framing.canvas_h,
            framing.output.width,framing.output.height);
    DWORD fade_start = GetTickCount();
    unsigned previous_skip = skip_pressed(frontend);
    while (IsWindow(parent))
    {
        RECT client;
        long event;
        LONG_PTR a, b;
        long desired_volume = disc_movie_volume(disc, game_audio_movie_volume());
        /* Audio is already playing under the black leader. Bring it in
         * smoothly at the edit, respecting the player's volume and mute. */
        if (audio && fade_in) {
            const DWORD elapsed = GetTickCount() - fade_start;
            if (elapsed >= 350) {
                fade_in = 0;
            } else {
                desired_volume += elapsed ? (long)(2000.0 * log10(elapsed / 350.0)) : -10000;
                if (desired_volume < -10000) desired_volume = -10000;
            }
        }
        if (audio && desired_volume != applied_volume && SUCCEEDED(IBasicAudio_put_Volume(audio, desired_volume)))
            applied_volume = desired_volume;
        int pause = game_focus_paused();
        if (pause != focus_paused) {
            HRESULT changed = pause ? IMediaControl_Pause(control) : IMediaControl_Run(control);
            if (SUCCEEDED(changed)) focus_paused = pause;
        }
        const RecompDisplaySize output = movie_output();
        if (video && GetClientRect(parent, &client) &&
            (!EqualRect(&client,&previous) || framing.output.width != output.width || framing.output.height != output.height))
        {
            int w = client.right, h = client.bottom;
            framing = movie_layout(width,height,widescreen,recomp_movie_fill(),output);
            if (FAILED(IBasicVideo_SetSourcePosition(format,framing.source_x,framing.source_y,framing.width,framing.height))) {
                IBasicVideo_SetDefaultSourcePosition(format);
                framing = movie_layout(width,height,widescreen,0,framing.output);
            }
            int aspect_w = (int)framing.output.width, aspect_h = (int)framing.output.height;
            if ((int64_t)w * aspect_h > (int64_t)h * aspect_w)
                w = h * aspect_w / aspect_h;
            else
                h = w * aspect_h / aspect_w;
            w = MulDiv(w,framing.width,framing.canvas_w);
            h = MulDiv(h,framing.height,framing.canvas_h);
            IVideoWindow_SetWindowPosition(video, (client.right - w) / 2, (client.bottom - h) / 2, w, h);
            IBasicVideo_SetDestinationPosition(format, 0, 0, w, h);
            IVideoWindow_put_Visible(video, OATRUE);
            previous = client;
        }
        while (IMediaEvent_GetEvent(events, &event, &a, &b, 0) == S_OK)
        {
            IMediaEvent_FreeEventParams(events, event, a, b);
            if (event == EC_COMPLETE || event == EC_USERABORT || event == EC_ERRORABORT)
            {
                hr = event == EC_ERRORABORT ? (HRESULT)a : S_OK;
                fprintf(stderr, "[MOVIE] End event %ld hr=%08lX\n", event, (unsigned long)hr);
                goto done;
            }
        }
        unsigned skip = skip_pressed(frontend);
        if (!focus_paused && (skip & ~previous_skip))
        {
            fprintf(stderr, "[MOVIE] Skipped by player\n");
            heldAfterMovie = skip;
            break;
        }
        previous_skip = skip;
        Sleep(16);
    }
done:
    if (control)
        IMediaControl_Stop(control);
    if (video)
    {
        IVideoWindow_put_Visible(video, OAFALSE);
        IVideoWindow_put_Owner(video, 0);
        IVideoWindow_Release(video);
    }
    if (format)
        IBasicVideo_Release(format);
    if (audio) IBasicAudio_Release(audio);
    if (events)
        IMediaEvent_Release(events);
    if (control)
        IMediaControl_Release(control);
    if (graph)
        IGraphBuilder_Release(graph);
    return hr;
}

/* These shots share the story movie presenter, volume, focus and skip controls.
 * Movie playback blocks the game thread until the encounter can take input. */
static int play_lake_movie(const WCHAR *path, const LakeResult *result)
{
    HWND parent = recomp_game_window();
    if (!parent || GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return 0;
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return 0;
    xbox_FramebufferMovieVisible(1);
    HRESULT hr = play_movie(parent, path, NULL, result);
    xbox_FramebufferMovieVisible(0);
    if (FAILED(hr))
        fprintf(stderr, "[LAKE] Could not play %ls: %08lX\n", path, (unsigned long)hr);
    if (SUCCEEDED(init)) CoUninitialize();
    return SUCCEEDED(hr);
}

void recomp_play_lake_opening(void)
{
    /* Read the equipped outfit on each visit, including retries. Each movie
       has the same staging and timing as the original (build_crystal_lake_opening.py). */
    static const WCHAR *const variants[ASH_COSTUME_COUNT] = {
        [ASH_MEDIEVAL]     = L"media\\crystal-lake\\opening-medieval.wmv",
        [ASH_DEADITE]      = L"media\\crystal-lake\\opening-deadite.wmv",
        [ASH_ASHLEY_K]     = L"media\\crystal-lake\\opening-ashley.wmv",
        [ASH_CRYSTAL_LAKE] = L"media\\crystal-lake\\opening-crystal.wmv",
        [ASH_ELM_STREET]   = L"media\\crystal-lake\\opening-elm.wmv",
        [ASH_S_MART]       = L"media\\crystal-lake\\opening-smart.wmv",
        [ASH_THE_KING]     = L"media\\crystal-lake\\opening-king.wmv",
        [ASH_PRESIDENTIAL] = L"media\\crystal-lake\\opening-presidential.wmv",
        [ASH_DOOM]         = L"media\\crystal-lake\\opening-latverian.wmv",
        [ASH_ROYAL]        = L"media\\crystal-lake\\opening-royal.wmv",
    };
    AshCostume outfit = recomp_debug_ash_costume();
    const WCHAR *opening = (unsigned)outfit < ASH_COSTUME_COUNT ? variants[outfit] : NULL;
    if (ashley_costume(outfit) && !recomp_use_ashley_voice(outfit))
        opening = L"media\\crystal-lake\\opening-ashley-ash.wmv";
    if (opening && play_lake_movie(opening, NULL))
        return;
    play_lake_movie(L"media\\CrystalLakeOpening.wmv", NULL);
}

int recomp_play_lake_revival(const LakeResult *result)
{
    AshCostume outfit = recomp_debug_ash_costume();
    fprintf(stderr, "[LAKE] Apparent victory at %u:%02u, %u hits\n",
            result->seconds / 60, result->seconds % 60, result->hits);
    if (recomp_use_ashley_voice(outfit) && play_lake_movie(L"media\\crystal-lake\\revival-ashley.wmv", result))
        return 1;
    if (outfit == ASH_DEADITE && play_lake_movie(L"media\\crystal-lake\\revival-deadite.wmv", result))
        return 1;
    return play_lake_movie(L"media\\CrystalLakeRevival.wmv", result);
}

/* Entry point shared by all retail movies in the translated game. */
void recomp_play_story_intro(const char *guest_path)
{
    DiscMovie movie;
    const char *skip_guest = getenv("RECOMP_SKIP_XMV");
    if (!skip_guest || !*skip_guest || *skip_guest == '0' || !find_disc_movie(guest_path, &movie))
        return;
    const char *play_intro = getenv("RECOMP_STORY_INTRO");
    if (!strcmp(movie.name, "intro") && play_intro && !strcmp(play_intro, "0"))
        return;
    HWND parent = recomp_game_window();
    if (!parent) return;
    WCHAR path[MAX_PATH];
    swprintf_s(path, MAX_PATH, L"media\\%hs\\%hs.wmv", movie.mode, movie.name);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, "[MOVIE] Missing %ls. Reimport the game to restore the movie.\n", path);
        swprintf_s(path, MAX_PATH, L"game\\XMV\\%hs\\%hs.xmv", movie.mode, movie.name);
    }
    HRESULT init = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return;
    xbox_FramebufferMovieVisible(1);
    HRESULT hr = play_movie(parent, path, &movie, NULL);
    xbox_FramebufferMovieVisible(0);
    if (FAILED(hr))
        fprintf(stderr, "[MOVIE] Could not play %ls: %08lX\n", path, (unsigned long)hr);
    if (SUCCEEDED(init)) CoUninitialize();
}
