/**
 * Manual function overrides and ICALL diagnostics
 *
 * This file provides:
 *   - recomp_lookup_manual()  : intercept specific Xbox VAs with hand-written code
 *   - recomp_icall_fail_log() : log when an indirect call target can't be resolved
 *   - ICALL trace ring buffer  : globals used by the RECOMP_ICALL macro
 *
 * The recomp pipeline generates an auto-dispatch table (recomp_lookup) that
 * resolves most function addresses. recomp_lookup_manual() is called FIRST,
 * giving you a chance to override any function with a custom implementation.
 *
 * Common reasons to add manual overrides:
 *   - Trace a function to understand call flow (wrap the generated version)
 *   - Fix a function the lifter translated incorrectly
 *   - Stub out a function that crashes (return early, set eax to a safe value)
 *   - Redirect a function to a native implementation (e.g., skip CRT init)
 *   - Intercept D3D/audio calls for custom rendering or sound
 */

#include <stdio.h>
#include <stdint.h>
#include <stddef.h>   /* ptrdiff_t */
#include <stdlib.h>
#include <string.h>
#include "xbox_memory_layout.h"
#include "input/xinput_xbox.h"
#include "debug_menu.h"
#include "host/host.h"
#include "controller_input.h"
#include "controller_rumble.h"
#include "game_focus.h"
#include "level_clock.h"
#include "platform/host_time.h"

/* The game's movement and animation use units of one thirtieth of a
 * second. Retail adds 0.5 on each NTSC field or 0.6 on each PAL field.
 * Render and simulation can have different cadences on the host. */
static uint64_t last_level_update;
static double level_ticks, level_fields;
static uint64_t previous_field, current_field;

double recomp_level_ticks(void)
{
    return level_ticks;
}

/* Check for a boundary crossed in (previous, current]. A slow update can
 * skip the exact field and a fast display can show a field more than once.
 * Coalesce missed emissions into one, without consuming another actor's turn. */
int recomp_level_due(uint32_t period, uint32_t offset)
{
    return period && (current_field + offset) / period != (previous_field + offset) / period;
}

void recomp_reset_level_clock(void)
{
    last_level_update = 0;
    level_ticks = level_fields = 0;
    previous_field = current_field = 0;
    recomp_debug_level_begin();
}

float recomp_level_step(float retail_field_step)
{
    static int trace = -1;
    static uint64_t report_start;
    static double simulated, fields;
    static unsigned updates;
    uint64_t now = xbox_HostNowNs();
    if (game_focus_wait()) {
        now = xbox_HostNowNs();
        last_level_update = 0;
    }
    uint64_t elapsed = last_level_update ? now - last_level_update : 0;
    /* A load or a trip through the menus must not advance active gameplay. */
    int interrupted = !last_level_update || elapsed > 250000000ull;
    float step = interrupted ? 1.0f : (float)(elapsed * (30.0 / 1000000000.0));
    last_level_update = now;
    step = recomp_debug_level_step(step);

    /* Accumulate the same active time as movement, including the existing
     * pause/load policy. Only periodic effects quantize to Xbox fields. */
    level_ticks += step;
    level_fields += (double)step / retail_field_step;
    previous_field = current_field;
    current_field = (uint64_t)(level_fields + 0.5);

    if (trace < 0) trace = getenv("RECOMP_TRACE_LEVEL_CLOCK") != NULL;
    if (trace) {
        if (!report_start || interrupted) {
            report_start = now;
            simulated = fields = 0;
            updates = 0;
        } else {
            simulated += step / 30.0;
            fields += retail_field_step / 30.0;
            ++updates;
            if (now - report_start >= 1000000000ull) {
                fprintf(stderr, "[LEVEL-CLOCK] t=%llu wall=%.6f game=%.6f original=%.6f updates=%u\n",
                        (unsigned long long)now, (now-report_start)/1.e9, simulated, fields, updates);
                report_start = now;
                simulated = fields = 0;
                updates = 0;
            }
        }
    }
    return step;
}

/* ── ICALL trace ring buffer ───────────────────────────────── */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ── Register state (defined in xbox_memory_layout.c) ──────── */

extern RECOMP_TLS uint32_t g_eax;
extern RECOMP_TLS uint32_t g_esp;
extern ptrdiff_t g_xbox_mem_offset;

typedef char XboxInputState_must_be_24_bytes[
    sizeof(XBOX_INPUT_STATE) == 24 ? 1 : -1];

static int input_trace_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0) {
        const char *value = getenv("RECOMP_INPUT_TRACE");
        enabled = value && *value && strcmp(value, "0") != 0;
    }
    return enabled;
}

/* Port zero has a synthetic handle (1) when driven by the desktop
 * adapter. Feedback uses the same host slot as the input poll. A keyboard
 * has no motors, but still completes the game's feedback packet. */
void recomp_player_one_feedback(uint16_t left, uint16_t right)
{
    static unsigned traced_feedback;
    const char *setting = getenv("RECOMP_RUMBLE");
    int port = ed_rumble_slot();
    if (input_trace_enabled() && traced_feedback < 4) {
        ++traced_feedback;
        fprintf(stderr, "[INPUT-BRIDGE] feedback port=%d motors=%u,%u\n",
                port, (unsigned)left, (unsigned)right);
    }
    if (port < 0 || (setting && *setting == '0') || game_focus_paused())
        left = right = 0;
    ed_rumble_set(left, right);
}

DWORD recomp_player_one_state(XBOX_INPUT_STATE *state)
{
    DWORD result = xbox_InputGetState(0, state);
    if (!result && game_focus_paused())
        memset(&state->Gamepad, 0, sizeof state->Gamepad);
    return result;
}

/* The title's XPP implementation polls its emulated USB stack directly, so
 * the runtime's host XInput/keyboard adapter never sees the request. The
 * generated Xbox XInputGetState entry calls this bridge before its USB path.
 * Its guest ABI is (device handle, output state), with a 24-byte state. */
int recomp_guest_xinput_state_at(uint32_t output_va)
{
    static uint16_t last_buttons;
    static uint8_t last_a;
    static int have_last;
    XBOX_INPUT_STATE state;
    DWORD result;
    static unsigned traced_polls;
    int trace = input_trace_enabled();
    unsigned poll = trace && traced_polls < 8 ? traced_polls++ : 8;

    if (poll < 8) {
        fprintf(stderr, "[INPUT-BRIDGE] poll=%u esp=0x%08X out=0x%08X keyboard=%d\n",
                poll, g_esp, output_va,
                getenv("RECOMP_KEYBOARD") != NULL);
        fflush(stderr);
    }
    if (output_va == 0 || output_va > 0xFCFFFFE8u)
        return 0;

    result = recomp_player_one_state(&state);
    if (result != 0) {
        if (poll < 8) {
            fprintf(stderr, "[INPUT-BRIDGE] poll=%u host state failed rc=%lu\n",
                    poll, (unsigned long)result);
            fflush(stderr);
        }
        return 0;
    }

    extern void recomp_filter_movie_skip(XBOX_INPUT_STATE *state);
    recomp_filter_movie_skip(&state);
    recomp_debug_input(&state);
    memcpy((void *)(uintptr_t)((uintptr_t)output_va + g_xbox_mem_offset),
           &state, sizeof state);

    if (poll < 8) {
        fprintf(stderr, "[INPUT-BRIDGE] poll=%u host state ok buttons=0x%04X A=%u\n",
                poll, (unsigned)state.Gamepad.wButtons,
                (unsigned)state.Gamepad.bAnalogButtons[XBOX_BUTTON_A]);
        fflush(stderr);
    }

    if (trace && (!have_last || state.Gamepad.wButtons != last_buttons
        || state.Gamepad.bAnalogButtons[XBOX_BUTTON_A] != last_a)) {
        fprintf(stderr, "[INPUT-BRIDGE] guest pad buttons=0x%04X A=%u\n",
                (unsigned)state.Gamepad.wButtons,
                (unsigned)state.Gamepad.bAnalogButtons[XBOX_BUTTON_A]);
        last_buttons = state.Gamepad.wButtons;
        last_a = state.Gamepad.bAnalogButtons[XBOX_BUTTON_A];
        have_last = 1;
    }
    return 1;
}

int recomp_guest_xinput_state(void)
{
    uint32_t *guest_stack =
        (uint32_t *)(uintptr_t)((uintptr_t)g_esp + g_xbox_mem_offset);
    return recomp_guest_xinput_state_at(guest_stack[2]);
}

uint32_t recomp_guest_input_device_mask(uint32_t mask)
{
    static int keyboard_enabled = -1;
    if (keyboard_enabled < 0) {
        const char *keyboard = getenv("RECOMP_KEYBOARD");
        keyboard_enabled = keyboard && *keyboard && *keyboard != '0';
    }
    if (keyboard_enabled || host_pad_connected())
        mask |= 1u;
    return mask;
}

void recomp_guest_input_trace(uint32_t pc)
{
    if (!input_trace_enabled()) return;
    static uint32_t pcs[8];
    static unsigned counts[8];
    unsigned i;
    for (i = 0; i < sizeof pcs / sizeof pcs[0]; i++) {
        if (pcs[i] == pc || pcs[i] == 0) {
            if (pcs[i] == 0)
                pcs[i] = pc;
            if (counts[i] < 4 || counts[i] % 120 == 119) {
                fprintf(stderr, "[INPUT-TRACE] guest 0x%08X call %u\n",
                        pc, counts[i]);
                fflush(stderr);
            }
            counts[i]++;
            return;
        }
    }
}

/* ── Manual function overrides ─────────────────────────────── */

/*
 * Return a function pointer to override the given Xbox VA, or NULL
 * to fall through to the auto-generated dispatch table.
 *
 * This is called on every indirect call (RECOMP_ICALL) and every
 * direct call through the dispatch table, so keep it fast. A chain
 * of if-statements on uint32_t compiles to a simple comparison
 * sequence; for large override tables, consider a sorted array
 * with binary search.
 *
 * Examples of common override patterns:
 *
 *   // Trace wrapper: log entry/exit around the generated function
 *   extern void sub_00012345(void);
 *   static void traced_sub_00012345(void) {
 *       fprintf(stderr, "[TRACE] sub_00012345 entered, eax=0x%08X\n", g_eax);
 *       sub_00012345();
 *       fprintf(stderr, "[TRACE] sub_00012345 returned, eax=0x%08X\n", g_eax);
 *   }
 *
 *   // Stub: skip a function entirely (return 0 in eax)
 *   static void stub_00067890(void) {
 *       g_eax = 0;
 *   }
 *
 *   // Fix: replace a broken lifted function with correct C
 *   static void fixed_sub_000ABCDE(void) {
 *       // Read arguments from stack/registers per calling convention
 *       uint32_t arg1 = g_ecx;
 *       uint32_t arg2 = MEM32(g_esp + 4);
 *       // ... correct implementation ...
 *       g_eax = result;
 *   }
 */
recomp_func_t recomp_lookup_manual(uint32_t xbox_va)
{
    /*
     * TODO: Add your overrides here. Examples:
     *
     * if (xbox_va == 0x00012345) return traced_sub_00012345;
     * if (xbox_va == 0x00067890) return stub_00067890;
     * if (xbox_va == 0x000ABCDE) return fixed_sub_000ABCDE;
     */

    (void)xbox_va;
    return (recomp_func_t)0;
}

/* ── ICALL failure logging ─────────────────────────────────── */

/*
 * Called when RECOMP_ICALL cannot resolve a target address.
 * This usually means one of:
 *   - A vtable dispatch to an address not in the dispatch table
 *   - A function pointer loaded from uninitialized or corrupt memory
 *   - A kernel thunk address that the bridge doesn't handle
 *
 * During early bring-up you will see many of these. Most are harmless
 * (the ICALL macro pops the dummy return address and continues).
 * Focus on the ones that cause crashes or incorrect behavior.
 */
void recomp_icall_fail_log(uint32_t va)
{
    fprintf(stderr, "[ICALL] Failed to resolve VA 0x%08X (total calls: %llu)\n",
            va, (unsigned long long)g_icall_count);

    /* Dump last 16 call targets from the ring buffer */
    fprintf(stderr, "  Recent ICALL targets:\n");
    for (int i = 0; i < 16; i++) {
        int idx = (g_icall_trace_idx - 16 + i) & 15;
        if (g_icall_trace[idx])
            fprintf(stderr, "    [%2d] 0x%08X\n", i, g_icall_trace[idx]);
    }
    fflush(stderr);
}

/* An indirect call whose target is not code: a null or wild function pointer.
 *
 * Skipping these is right -- calling a data address is worse -- but skipping
 * them *silently* is not. They almost always arrive inside a loop, so the
 * symptom is a hang with no output rather than a diagnosable null vtable call.
 *
 * Rate-limited per address: a spin can produce millions of these, and the
 * useful information is which addresses occur, not how often.
 */
void recomp_icall_not_code_log(uint32_t va)
{
    enum { SLOTS = 16 };
    static uint32_t seen[SLOTS];
    static uint64_t hits[SLOTS];
    static int count;
    int i;

    for (i = 0; i < count; i++)
        if (seen[i] == va)
            break;
    if (i == count) {
        if (count == SLOTS)
            return;
        seen[count] = va;
        hits[count] = 0;
        count++;
    }
    hits[i]++;
    /* Report at 1, 10, 100, 1000 ... rather than once. A single line says a
     * wild pointer was skipped; the progression says it is being skipped in a
     * loop, which is the difference between a curiosity and the reason the
     * title is hung. */
    {
        uint64_t n = hits[i];
        while (n >= 10 && n % 10 == 0)
            n /= 10;
        if (n != 1)
            return;
    }
    fprintf(stderr, "[ICALL] target 0x%08X is not code -- skipped %llu time(s) "
                    "(null or wild function pointer, at call #%llu)\n",
            va, (unsigned long long)hits[i],
            (unsigned long long)g_icall_count);
    fflush(stderr);
}

/* ── Untranslated instructions ───────────────────────────────────────────
 *
 * The lifter emits RECOMP_UNIMPL(text, va) at every instruction it has no
 * translation for, in place of the bare comment it used to leave. The
 * instruction is still a no-op; this only stops the omission being silent.
 * RECOMP_UNIMPL_TRAP=1 aborts at the first hit, at the guest address of the
 * cause rather than wherever the damage surfaces. */
#include <stdlib.h>

void recomp_unimpl(const char *text, uint32_t va)
{
    static int printed;
    const char *trap = getenv("RECOMP_UNIMPL_TRAP");
    int stop = trap && *trap && *trap != '0';

    if (printed < 50 || stop) {
        printed++;
        fprintf(stderr,
                "[UNIMPL] untranslated instruction REACHED: `%s` at 0x%08X"
                " (a no-op; set RECOMP_UNIMPL_TRAP=1 to stop here)\n",
                text, va);
        fflush(stderr);
    }
    if (stop) abort();
}
