#define _GNU_SOURCE
#include <dlfcn.h>

// Hyprland only starts inside a compositor that offers xdg_shell 6. Sway's wlroots supports it, but sway asks for less.
void *wlr_xdg_shell_create(void *display, unsigned version) {
    void *(*create)(void *, unsigned) = dlsym(RTLD_NEXT, "wlr_xdg_shell_create");
    return create(display, version < 6 ? 6 : version);
}
