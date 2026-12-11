// Loads ThrottleFeel.asi the way VISE does, with a stand-in host table, and
// checks: init succeeds, WriteFile is hooked, ordinary writes pass through
// unchanged, a tick without natives is harmless, shutdown restores WriteFile.
#include <vise.h>
#include <windows.h>
#include <cstdio>
#include <cstring>

extern "C" void* __imp_WriteFile;

static vise_tick_fn g_tick = nullptr;
static int failures = 0;
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

static void VISE_CALL h_log(void*, vise_log_level_t lvl, vise_str_view_t m)
{
    std::printf("[log %d] %.*s\n", (int)lvl, (int)m.len, m.data);
}
static vise_status_t VISE_CALL h_reg_tick(void*, vise_tick_fn fn, void*, vise_handle_t* out)
{
    g_tick = fn; out->id = 1; out->generation = 1; return VISE_OK;
}
static vise_status_t VISE_CALL h_unreg_tick(void*, vise_handle_t) { g_tick = nullptr; return VISE_OK; }
static vise_status_t VISE_CALL h_cap(void*, vise_str_view_t name, int32_t* present)
{
    *present = (name.len == 11 && std::memcmp(name.data, "script_tick", 11) == 0) ? 1 : 0;
    return VISE_OK;
}
static vise_status_t VISE_CALL h_reg_ui(void*, vise_str_view_t, vise_ui_fn, void*, vise_handle_t*) { return VISE_ERR_NOT_SUPPORTED; }
static vise_status_t VISE_CALL h_unreg_ui(void*, vise_handle_t) { return VISE_ERR_NOT_SUPPORTED; }
static vise_status_t VISE_CALL h_native(void*, uint64_t, vise_native_ctx_v1*) { return VISE_ERR_UNAVAILABLE; }
static vise_status_t VISE_CALL h_iface(void*, uint32_t, uint32_t, vise_native_ctx_v1*) { return VISE_ERR_UNAVAILABLE; }
static vise_status_t VISE_CALL h_resolve(void*, vise_str_view_t, uint64_t*) { return VISE_ERR_UNAVAILABLE; }

int main(int argc, char** argv)
{
    HMODULE m = LoadLibraryA(argc > 1 ? argv[1] : "ThrottleFeel.asi");
    CHECK(m != nullptr);
    if (!m) return 1;
    auto init = (vise_status_t(*)(const vise_host_api_v1*, vise_plugin_info_v1*))GetProcAddress(m, "vise_plugin_init");
    auto shut = (void (*)(const vise_host_api_v1*))GetProcAddress(m, "vise_plugin_shutdown");
    CHECK(init && shut);

    vise_host_api_v1 host{};
    host.size = sizeof host; host.abi_major = VISE_ABI_MAJOR; host.abi_minor = VISE_ABI_MINOR;
    host.log = h_log; host.register_tick = h_reg_tick; host.unregister_tick = h_unreg_tick;
    host.query_capability = h_cap; host.register_ui = h_reg_ui; host.unregister_ui = h_unreg_ui;
    host.invoke_native = h_native; host.invoke_interface = h_iface; host.resolve_native_name = h_resolve;

    void* before = __imp_WriteFile;
    vise_plugin_info_v1 info{};
    info.size = sizeof info;
    vise_status_t st = init(&host, &info);
    CHECK(st == VISE_OK);
    std::printf("plugin: %.*s %.*s\n", (int)info.name.len, info.name.data, (int)info.version.len, info.version.data);
    CHECK(__imp_WriteFile != before);
    CHECK(g_tick != nullptr);

    // A file write that looks like a DualSense report goes through unchanged.
    char path[MAX_PATH];
    GetTempPathA(MAX_PATH, path);
    std::strcat(path, "tf_fake_host.bin");
    HANDLE f = CreateFileA(path, GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    unsigned char buf[48] = {0x02, 0x07};
    unsigned char copy[48];
    std::memcpy(copy, buf, 48);
    DWORD put = 0;
    CHECK(WriteFile(f, buf, 48, &put, nullptr) && put == 48);
    CHECK(std::memcmp(buf, copy, 48) == 0);
    CloseHandle(f);
    DeleteFileA(path);

    for (int i = 0; i < 5 && g_tick; ++i) g_tick(nullptr, 1.0 / 60);

    shut(&host);
    CHECK(__imp_WriteFile == before);
    CHECK(g_tick == nullptr);
    std::printf(failures ? "%d failure(s)\n" : "fake host: all checks passed\n", failures);
    return failures ? 1 : 0;
}
