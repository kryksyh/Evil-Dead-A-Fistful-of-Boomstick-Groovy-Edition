#include "title_revision.h"
#include "frontend_settings.h"
#include "dialogue_layout.h"
#include "recomp/gen/recomp_funcs.h"

typedef struct {
    uint32_t return_address, text, color, shadow_color;
    float opacity, x, y;
    uint32_t segment, background, columns, alignment;
    float size;
} SubtitleDraw;

_Static_assert(sizeof(SubtitleDraw) == 12 * sizeof(uint32_t), "Native subtitle call frame must be 12 words");

enum { dialogue_font = TITLE_DATA(0x162952c) };

// Match the glyph widths and tracking used by the native font renderer at 0x469b0.
static int glyph_advance(unsigned char c)
{
    const unsigned glyph = MEM8(dialogue_font + 0x1000 + c);
    if (glyph == 255) return MEM16(dialogue_font + 0x1102);
    const uint32_t cell = dialogue_font + 16 * glyph;
    return MEM16(cell + 10) - MEM16(cell + 6) + SMEM16(dialogue_font + 0x1104);
}

void recomp_draw_dialogue_subtitle(void)
{
    const uint32_t original_sp = g_esp;
    const SubtitleDraw *retail = (const SubtitleDraw *)XBOX_PTR(original_sp);
    const unsigned percent = recomp_subtitle_percent();
    const unsigned em = MEM16(dialogue_font + 0x1100);
    const float bar = MEMF(TITLE_DATA(0x161cec));
    if (!(bar > .05f && bar < .5f) || !em || !retail->text) {
        sub_00040A70();
        return;
    }

    const unsigned char *text = (const unsigned char *)XBOX_PTR(retail->text);
    // A dialogue cue ends at the first segment marker. The longest retail
    // lines are only a few hundred bytes. Bound temporary guest stack use.
    size_t length = 0;
    while (length < 4096 && text[length] && text[length] != 0xac) ++length;
    if (!length || length == 4096) {
        sub_00040A70();
        return;
    }

    // Copy the retail call frame so its color and timing continue to come
    // from the active conversation. The wrapped text lives until this draw returns.
    const uint32_t bytes = (uint32_t)(sizeof(SubtitleDraw) + 16 + 2 * length + 1 + 3) & ~3u;
    g_esp -= bytes;
    SubtitleDraw *draw = (SubtitleDraw *)XBOX_PTR(g_esp);
    *draw = *retail;
    draw->text = g_esp + sizeof(SubtitleDraw) + 16;
    draw->columns = native_columns;
    const float requested = retail->size * ((float)percent / 100.f);
    draw->size = fit_dialogue(text, length, (char *)XBOX_PTR(draw->text), requested,
                              MEMF(dialogue_font + 0x1108) / em, bar, MEMF(TITLE_DATA(0x160148)), glyph_advance);
    draw->y = 1.f - .5f * bar;
    sub_00040A70();
    g_esp = original_sp + 4;
}
