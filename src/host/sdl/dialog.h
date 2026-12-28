#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include <SDL.h>

namespace host {
// Synchronous modal panels borrow the caller's title, buttons and artwork.
struct Dialog {
    const char *title;
    std::string text;
    std::array<SDL_MessageBoxButtonData, 4> buttons{};
    int count = 0;
    int choice = -1;
    int width{}, height{};
    bool animated{};
    std::function<void(uint32_t *, double)> draw;
    struct Label { float x, y; std::string title; };
    std::vector<Label> labels;
    std::string *input{};

    void add(int id, const char *caption) { buttons[count++] = {0, id, caption}; }
    int show();
};
#ifdef __APPLE__
void show_dialog(Dialog &dialog);
void button_atlas(uint32_t *bgra, bool playStation, bool paused);
bool pause_prompts();
#endif
}
