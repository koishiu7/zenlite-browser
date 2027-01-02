#include "browser_window.hpp"

#include <cstdlib>
#include <cstring>
#include <gtk/gtk.h>
#include <memory>
#include <string>
#include <vector>

namespace {

struct AppState {
    std::unique_ptr<zenlite::BrowserWindow> window;
    bool incognito = false;
};

void on_activate(GtkApplication* app, gpointer user_data) {
    auto* state = static_cast<AppState*>(user_data);
    if (!state->window) {
        state->window = std::make_unique<zenlite::BrowserWindow>(app, "", state->incognito);
    }
    state->window->present();
}

void on_open(GtkApplication* app, GFile** files, gint n_files, const gchar*, gpointer user_data) {
    auto* state = static_cast<AppState*>(user_data);
    if (!state->window) {
        std::string first_uri;
        if (n_files > 0) {
            char* u = g_file_get_uri(files[0]);
            if (u) {
                first_uri = u;
                g_free(u);
            }
        }
        state->window = std::make_unique<zenlite::BrowserWindow>(app, first_uri, state->incognito);
        for (gint i = 1; i < n_files; ++i) {
            char* u = g_file_get_uri(files[i]);
            if (u) {
                state->window->open_url_in_new_tab(u, false);
                g_free(u);
            }
        }
    } else {
        for (gint i = 0; i < n_files; ++i) {
            char* u = g_file_get_uri(files[i]);
            if (u) {
                state->window->open_url_in_new_tab(u, i == n_files - 1);
                g_free(u);
            }
        }
    }
    state->window->present();
}

} // namespace

int main(int argc, char* argv[]) {
    bool gpu_mode = false;
    bool new_instance = false;
    bool incognito = false;
    std::vector<char*> filtered_argv;
    filtered_argv.reserve(static_cast<size_t>(argc));
    for (int i = 0; i < argc; ++i) {
        if (i > 0 && std::strcmp(argv[i], "--gpu") == 0) {
            gpu_mode = true;
            continue;
        }
        if (i > 0 && std::strcmp(argv[i], "--new-instance") == 0) {
            new_instance = true;
            continue;
        }
        if (i > 0 && (std::strcmp(argv[i], "--incognito") == 0 || std::strcmp(argv[i], "--private") == 0)) {
            incognito = true;
            new_instance = true;
            continue;
        }
        filtered_argv.push_back(argv[i]);
    }
    int filtered_argc = static_cast<int>(filtered_argv.size());

    // === Extreme Memory Optimization Environment Defaults (overridable by user env / --gpu) ===
    // 1. Cap glibc malloc arenas to 2 to prevent multi-core RSS bloat across threads.
    setenv("MALLOC_ARENA_MAX", "2", 0);

    // 2. Skip accessibility bus bridge unless explicitly enabled.
    setenv("NO_AT_BRIDGE", "1", 0);

    if (!gpu_mode) {
        // 3. Avoid Vulkan/Mesa shader & DMABuf context duplication in UI + every WebProcess.
        //    Measured saving: ~90-150 MB PSS on startup, and ~40-60 MB per WebProcess!
        setenv("GSK_RENDERER", "cairo", 0);
        setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", 0);
    }

    // 4. Disable heavy FTL (4th-tier) JS compiler IR buffers while keeping fast Baseline/DFG JIT.
    setenv("JSC_useFTLJIT", "0", 0);

    int flags = G_APPLICATION_HANDLES_OPEN;
    if (new_instance) flags |= G_APPLICATION_NON_UNIQUE;

    GtkApplication* app = gtk_application_new(
        "org.zenlite.Browser",
        static_cast<GApplicationFlags>(flags));

    AppState state;
    state.incognito = incognito;
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), &state);
    g_signal_connect(app, "open", G_CALLBACK(on_open), &state);

    int status = g_application_run(G_APPLICATION(app), filtered_argc, filtered_argv.data());

    state.window.reset();
    g_object_unref(app);
    return status;
}
