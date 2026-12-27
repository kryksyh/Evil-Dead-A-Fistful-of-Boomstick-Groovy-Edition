#pragma once

/* Upstream hooks use the U.S. Xbox addresses. Apply these only to static
 * title constants. Pointers read from guest memory are already relocated.
 * The German menu is shorter and the following sections are realigned. */
#ifdef BOOMSTICK_GERMANY
#define TITLE_DATA(va) ((va) - 0x20)
#define TITLE_TEXT(va) ((va) < 0x4E6D8 ? (va) : (va) - 0x10)
#define TITLE_FUNCTION(us, de) de
#else
#define TITLE_DATA(va) (va)
#define TITLE_TEXT(va) (va)
#define TITLE_FUNCTION(us, de) us
#endif
