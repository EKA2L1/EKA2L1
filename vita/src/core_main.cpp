extern "C" void vita_profile_mark_jit();

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/threadmgr/thread.h>
#include <pthread.h>
#include <drivers/audio/audio.h>
#include "font8x8_basic.h"
#include <chrono>
#include <atomic>
#include <cstring>
#include <cerrno>
#include <psp2/kernel/sysmem.h>

#include <utils/apacmd.h>
#include <services/applist/applist.h>
#include <package/manager.h>
#include <algorithm>
#include <mutex>
#include <kernel/kernel.h>
#include <drivers/itc.h>
#include <services/window/window.h>
#include <services/window/screen.h>

#include <vitaGL.h>
#include <drivers/graphics/context.h>
#include <drivers/graphics/graphics.h>

#include <cstdio>
#include <exception>
#include <thread>

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <drivers/input/common.h>

#include <config/config.h>
#include <config/app_settings.h>
#include <system/epoc.h>
#include <system/devices.h>
#include <vfs/vfs.h>
#include <common/log.h>
#include <common/path.h>

extern "C" {
    unsigned int _newlib_heap_size_user = 128 * 1024 * 1024;
}


static std::mutex debug_mutex;
static char debug_messages[64][160]{};
static unsigned debug_head = 0;
static unsigned debug_count = 0;

static std::atomic<bool> debug_visible{false};
static std::atomic<unsigned> debug_frames{0};
static std::atomic<unsigned> debug_loops{0};
static std::atomic<unsigned> debug_uid{0};
static std::atomic<unsigned> debug_apps{0};
static std::atomic<unsigned> guest_dimensions{
    (360u << 16) | 640u
};

static std::mutex debug_cpu_mutex;
static unsigned long long debug_instructions = 0;

extern "C" void vita_debug_add_instructions(
    unsigned long long count) {
    const std::lock_guard<std::mutex> guard(debug_cpu_mutex);
    debug_instructions += count;
}


static void debug_push(const char *message) {
    const std::lock_guard<std::mutex> guard(debug_mutex);

    snprintf(debug_messages[debug_head],
        sizeof(debug_messages[debug_head]),
        "%s", message);

    debug_head = (debug_head + 1) % 64;

    if (debug_count < 64)
        ++debug_count;
}

static void debug_poll_buttons(unsigned buttons) {
    static bool previous = false;
    const bool pressed = (buttons & SCE_CTRL_SELECT) != 0;

    if (pressed && !previous)
        debug_visible.store(!debug_visible.load());

    previous = pressed;
}

static void trace(const char *message) {
    debug_push(message);

    FILE *file = fopen("ux0:data/eka2l1/core.log", "a");
    if (file) {
        fprintf(file, "%s\n", message);
        fflush(file);
        fclose(file);
    }
}



static void debug_text(int x, int y, const char *str) {
    constexpr int scale = 2;

    for (; *str && x < 944; ++str, x += 16) {
        unsigned c = static_cast<unsigned char>(*str);
        if (c >= 128) c = '?';

        for (int row = 0; row < 8; ++row) {
            unsigned bits =
                static_cast<unsigned char>(font8x8_basic[c][row]);

            for (int col = 0; col < 8;) {
                if (!(bits & (1u << col))) {
                    ++col;
                    continue;
                }

                int start = col;

                while (col < 8 && (bits & (1u << col)))
                    ++col;

                glScissor(
                    x + start * scale,
                    544 - y - (row + 1) * scale,
                    (col - start) * scale,
                    scale
                );

                glClear(GL_COLOR_BUFFER_BIT);
            }
        }
    }
}

extern "C" void vita_debug_render() {
    using clock = std::chrono::steady_clock;

    static auto last = clock::now();
    static unsigned last_frames = 0;
    static unsigned long long last_instructions = 0;
    static double fps = 0;
    static double ips = 0;

    const auto now = clock::now();
    const double dt =
        std::chrono::duration<double>(now - last).count();

    unsigned long long instructions;

    {
        const std::lock_guard<std::mutex> lock(debug_cpu_mutex);
        instructions = debug_instructions;
    }

    const unsigned frames = debug_frames.load();

    if (dt >= 1.0) {
        fps = (frames - last_frames) / dt;
        ips = (instructions - last_instructions) / dt;

        last_frames = frames;
        last_instructions = instructions;
        last = now;
    }

    if (!debug_visible.load())
        return;

    GLint old_fbo = 0;
    GLint old_scissor[4]{};
    GLfloat old_color[4]{};
    GLboolean old_mask[4]{};

    const GLboolean old_enabled =
        glIsEnabled(GL_SCISSOR_TEST);

    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &old_fbo);
    glGetIntegerv(GL_SCISSOR_BOX, old_scissor);
    glGetFloatv(GL_COLOR_CLEAR_VALUE, old_color);
    glGetBooleanv(GL_COLOR_WRITEMASK, old_mask);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.035f, 0.055f, 0.075f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    glEnable(GL_SCISSOR_TEST);
    glClearColor(0.45f, 0.95f, 0.65f, 1.0f);

    debug_text(16, 12, "EKA2L1 VITA DEBUG 0.60");

    char line[160];

    glClearColor(0.9f, 0.93f, 0.96f, 1.0f);

    snprintf(line, sizeof(line),
        "UID: %08X   APPS: %u   FPS: %.1f",
        debug_uid.load(), debug_apps.load(), fps);

    debug_text(16, 40, line);

    snprintf(line, sizeof(line),
        "ARM: %.2f MIPS   LOOPS: %u",
        ips / 1000000.0, debug_loops.load());

    debug_text(16, 64, line);

    SceKernelFreeMemorySizeInfo mem{};
    mem.size = sizeof(mem);

    if (sceKernelGetFreeMemorySize(&mem) >= 0) {
        snprintf(line, sizeof(line),
            "FREE RAM:%d MB CDRAM:%d MB PHY:%d MB",
            mem.size_user / 1048576,
            mem.size_cdram / 1048576,
            mem.size_phycont / 1048576);

        debug_text(16, 88, line);
    }

    char messages[15][160]{};
    unsigned count;

    {
        const std::lock_guard<std::mutex> lock(debug_mutex);

        count = std::min(debug_count, 15u);

        for (unsigned i = 0; i < count; ++i) {
            unsigned index =
                (debug_head + 64 - count + i) % 64;

            memcpy(messages[i],
                debug_messages[index], 160);
        }
    }

    for (unsigned i = 0; i < count; ++i)
        debug_text(16, 124 + i * 24, messages[i]);

    glClearColor(0.45f, 0.95f, 0.65f, 1.0f);
    debug_text(16, 510, "SELECT: SWITCH   START: EXIT");

    glBindFramebuffer(GL_FRAMEBUFFER, old_fbo);

    glClearColor(
        old_color[0], old_color[1],
        old_color[2], old_color[3]);

    glColorMask(
        old_mask[0], old_mask[1],
        old_mask[2], old_mask[3]);

    glScissor(
        old_scissor[0], old_scissor[1],
        old_scissor[2], old_scissor[3]);

    if (old_enabled)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
}

extern "C" bool vita_debug_is_visible() {
    return debug_visible.load();
}

using namespace eka2l1;

static eka2l1::window_server *get_window_server(eka2l1::kernel_system *kern) {
        if (!kern) {
            return nullptr;
        }
        return reinterpret_cast<eka2l1::window_server *>(
            kern->get_by_name<eka2l1::service::server>(
                eka2l1::get_winserv_name_by_epocver(kern->get_epoc_version())));
    }

static void vita_present_screen(
    eka2l1::drivers::graphics_driver *driver,
    eka2l1::epoc::screen *scr
) {
    if (!driver || !scr || !scr->screen_texture)
        return;

    static std::mutex present_mutex;
    const std::lock_guard<std::mutex> guard(present_mutex);

    const auto &mode = scr->current_mode();

    if (mode.size.x <= 0 || mode.size.y <= 0)
        return;

    guest_dimensions.store(
        (static_cast<unsigned>(mode.size.x) << 16) |
        static_cast<unsigned>(mode.size.y));

    static unsigned frames = 0;
    ++frames;

    if (frames <= 5 || frames % 300 == 0) {
        char msg[128];
        snprintf(msg, sizeof(msg),
            "[WS] Frame #%u size=%dx%d",
            frames, mode.size.x, mode.size.y);
        trace(msg);
    }

    eka2l1::drivers::graphics_command_builder builder;

    const eka2l1::vec2 surface(960, 544);

    builder.set_swapchain_size(surface);
    builder.backup_state();
    builder.bind_bitmap(0);

    using namespace eka2l1::drivers;

    builder.set_feature(graphics_feature::cull, false);
    builder.set_feature(graphics_feature::depth_test, false);
    builder.set_feature(graphics_feature::blend, false);
    builder.set_feature(graphics_feature::clipping, false);
    builder.set_feature(graphics_feature::stencil_test, false);

    eka2l1::rect viewport{};
    viewport.size = surface;
    builder.set_viewport(viewport);

    builder.clear(
        {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f},
        draw_buffer_bit_color_buffer
    );

    const float scale = std::min(
        960.0f / mode.size.x,
        544.0f / mode.size.y
    );

    eka2l1::rect src{};
    src.size = mode.size;
    src.size *= scr->display_scale_factor;

    eka2l1::rect dest{};
    dest.size.x = static_cast<int>(mode.size.x * scale);
    dest.size.y = static_cast<int>(mode.size.y * scale);

    dest.top.x = (960 - dest.size.x) / 2;
    dest.top.y = (544 - dest.size.y) / 2;

    builder.set_texture_filter(
        scr->screen_texture, true, filter_option::linear
    );

    builder.set_texture_filter(
        scr->screen_texture, false, filter_option::linear
    );

    builder.draw_bitmap(
        scr->screen_texture,
        0,
        dest,
        src,
        eka2l1::vec2(0, 0),
        0.0f,
        0
    );

    builder.load_backup_state();

    static int status = 0;
    driver->wait_for(&status);
    status = -100;

    builder.present(&status);

    auto commands = builder.retrieve_command_list();
    driver->submit_command_list(commands);
    driver->wait_for(&status);
}



static void vita_poll_touch(eka2l1::window_server *ws) {
    using namespace eka2l1::drivers;

    static bool initialized = false;
    static bool held = false;
    static int last_x = 0;
    static int last_y = 0;
    static int finger_id = -1;
    static SceTouchPanelInfo panel{};

    if (!ws)
        return;

    if (!initialized) {
        if (sceTouchGetPanelInfo(SCE_TOUCH_PORT_FRONT, &panel) < 0)
            return;

        if (sceTouchSetSamplingState(
                SCE_TOUCH_PORT_FRONT,
                SCE_TOUCH_SAMPLING_STATE_START) < 0)
            return;

        initialized = true;
        trace("[TOUCH] Front touchscreen initialized");
    }

    auto send = [&](mouse_action action, int x, int y) {
        input_event evt{};
        evt.type_ = input_event_type::touch;
        evt.mouse_.pos_x_ = x;
        evt.mouse_.pos_y_ = y;
        evt.mouse_.pos_z_ =
            action == mouse_action_release ? 0 : 1;
        evt.mouse_.mouse_id = 0;
        evt.mouse_.button_ = mouse_button_left;
        evt.mouse_.action_ = action;
        evt.mouse_.raw_screen_pos_ = true;

        ws->queue_input_from_driver(evt);

        if (action != mouse_action_repeat) {
            if (FILE *f = fopen(
                    "ux0:data/eka2l1/core.log", "a")) {
                fprintf(f, "[TOUCH] action=%d x=%d y=%d\n",
                    static_cast<int>(action), x, y);
                fclose(f);
            }
        }
    };

    SceTouchData data{};
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &data, 1) <= 0)
        return;

    int selected = -1;

    for (unsigned i = 0; i < data.reportNum; ++i) {
        if (!held || data.report[i].id == finger_id) {
            selected = static_cast<int>(i);
            break;
        }
    }

    if (selected < 0) {
        if (held) {
            send(mouse_action_release, last_x, last_y);
            held = false;
            finger_id = -1;
        }
        return;
    }

    const auto &r = data.report[selected];

    const int range_x = panel.maxAaX - panel.minAaX + 1;
    const int range_y = panel.maxAaY - panel.minAaY + 1;

    if (range_x <= 0 || range_y <= 0)
        return;

    const int px = (r.x - panel.minAaX) * 960 / range_x;
    const int py = (r.y - panel.minAaY) * 544 / range_y;

    const unsigned dimensions = guest_dimensions.load();
    const int guest_w = dimensions >> 16;
    const int guest_h = dimensions & 0xFFFF;

    if (guest_w <= 0 || guest_h <= 0)
        return;

    const float scale = std::min(
        960.0f / guest_w,
        544.0f / guest_h);

    const int width = static_cast<int>(guest_w * scale);
    const int height = static_cast<int>(guest_h * scale);

    if (width <= 0 || height <= 0)
        return;

    const int left = (960 - width) / 2;
    const int top = (544 - height) / 2;

    if (!held && (px < left || px >= left + width ||
                  py < top || py >= top + height))
        return;

    int x = (px - left) * guest_w / width;
    int y = (py - top) * guest_h / height;

    x = std::clamp(x, 0, guest_w - 1);
    y = std::clamp(y, 0, guest_h - 1);

    if (!held) {
        held = true;
        finger_id = r.id;
        send(mouse_action_press, x, y);
    } else if (x != last_x || y != last_y) {
        send(mouse_action_repeat, x, y);
    }

    last_x = x;
    last_y = y;
}



static void vita_jit_test() {
    trace("[JIT] Test v3 started");

    char msg[128];

    SceUID uid = sceKernelAllocMemBlockForVM(
        "EKA_JIT", 1024 * 1024);

    snprintf(msg, sizeof(msg),
        "[JIT] ALLOC: 0x%08X", (unsigned)uid);
    trace(msg);

    if (uid < 0)
        return;

    void *base = nullptr;
    int rc = sceKernelGetMemBlockBase(uid, &base);

    snprintf(msg, sizeof(msg),
        "[JIT] BASE: %p rc=%d", base, rc);
    trace(msg);

    if (rc < 0 || !base) {
        sceKernelFreeMemBlock(uid);
        return;
    }

    trace("[JIT] Opening VM domain");

    rc = sceKernelOpenVMDomain();

    snprintf(msg, sizeof(msg),
        "[JIT] OPEN: %d", rc);
    trace(msg);

    if (rc < 0) {
        sceKernelFreeMemBlock(uid);
        return;
    }

    auto *code =
        static_cast<volatile unsigned *>(base);

    trace("[JIT] Writing instruction 1");
    code[0] = 0xE3A0002A;
    trace("[JIT] WRITE1 OK");

    trace("[JIT] Writing instruction 2");
    code[1] = 0xE12FFF1E;
    trace("[JIT] WRITE2 OK");

    trace("[JIT] Synchronizing cache");

    rc = sceKernelSyncVMDomain(uid, base, 8);

    snprintf(msg, sizeof(msg),
        "[JIT] SYNC: %d", rc);
    trace(msg);

    if (rc < 0) {
        sceKernelCloseVMDomain();
        sceKernelFreeMemBlock(uid);
        return;
    }

    trace("[JIT] Executing ARM code");

    using jit_fn = int (*)();
    auto fn = reinterpret_cast<jit_fn>(base);

    int result = fn();

    snprintf(msg, sizeof(msg),
        "[JIT] RESULT: %d expected=42", result);
    trace(msg);

    
    trace("[JIT] Rewriting ARM code");

    code[0] = 0xE3A00063;

    trace("[JIT] REWRITE OK");

    rc = sceKernelSyncVMDomain(uid, base, 8);

    snprintf(msg, sizeof(msg),
        "[JIT] SYNC2: %d", rc);
    trace(msg);

    int second = -1;

    if (rc >= 0) {
        trace("[JIT] Executing modified code");

        second = fn();

        snprintf(msg, sizeof(msg),
            "[JIT] RESULT2: %d expected=99", second);
        trace(msg);
    }

    rc = sceKernelCloseVMDomain();

    snprintf(msg, sizeof(msg),
        "[JIT] CLOSE: %d", rc);
    trace(msg);

    sceKernelFreeMemBlock(uid);

    trace(result == 42 && second == 99 && rc >= 0
        ? "[JIT] PASS"
        : "[JIT] FAIL");
}

int main() {
    sceIoMkdir("ux0:data/eka2l1", 0777);
    remove("ux0:data/eka2l1/core.log");

    trace("EKA2L1 PS Vita Core Preview");

    if (FILE *f = fopen(
            "ux0:data/eka2l1/jit_test.txt", "r")) {
        fclose(f);

        std::thread jit_worker([]() {
            trace("[JIT] Worker started");
            vita_jit_test();
        });
        jit_worker.join();

        trace("[JIT] Test finished");
        sceKernelDelayThread(3000000);
        return 0;
    }


    try {
        trace("Initializing EKA2L1 logging");
        eka2l1::log::setup_log(nullptr);
        trace("Logging initialized");

        trace("Setting runtime resource root");
        eka2l1::set_runtime_resource_root(
            eka2l1::host_path("ux0:data/eka2l1")
        );
        trace("Runtime resource root OK");

        trace("Testing std::thread");

        try {
            std::thread worker([]() {
                trace("Worker thread running");
            });

            worker.join();
            trace("std::thread test PASSED");
        } catch (const std::exception &e) {
            trace("std::thread test FAILED");
            trace(e.what());
        }

        trace("Creating configuration");

        eka2l1::config::state conf;
        conf.storage = eka2l1::host_path("ux0:data/eka2l1");
        conf.cpu_backend = "dyncom";
        conf.enable_gdbstub = false;
        conf.log_ipc = false;

        if (FILE *f = fopen(
                "ux0:data/eka2l1/verbose.txt", "r")) {
            conf.log_ipc = true;
            fclose(f);
        }
        conf.enable_upnp = false;
        conf.cpu_load_save = false;
        conf.enable_hw_gles1 = false;

        trace("Creating app settings");
        eka2l1::config::app_settings settings(&conf);

        eka2l1::system_create_components comp;
        comp.graphics_ = nullptr;
        auto vita_audio =
            eka2l1::drivers::make_audio_driver(
                eka2l1::drivers::audio_driver_backend::cubeb);

        comp.audio_ = vita_audio.get();

        trace("[AUDIO] Vita audio driver attached");
        comp.conf_ = &conf;
        comp.settings_ = &settings;
        comp.cache_root_ = eka2l1::host_path("ux0:data/eka2l1/cache");

        trace("Creating EKA2L1 system");
        eka2l1::system emulator(comp);

        trace("System constructor OK");
        trace("Starting Symbian kernel");

        emulator.startup();

        trace("System startup returned");

        auto *devices = emulator.get_device_manager();

        char device_info[128];
        snprintf(device_info, sizeof(device_info),
            "Installed devices: %u",
            static_cast<unsigned>(devices->total()));
        trace(device_info);

        if (devices->total() > 0) {
            const auto &installed = devices->get_devices();
            std::size_t selected = 0;
            for (std::size_t i = 0; i < installed.size(); ++i) {
                const auto &code = installed[i].firmware_code;
                if (code.size() == 6 && (code[0] == 'R' || code[0] == 'r')
                    && (code[1] == 'M' || code[1] == 'm') && code.compare(2, 4, "-356") == 0) {
                    selected = i;
                    break;
                }
            }
            snprintf(device_info, sizeof(device_info), "[DEVICE] index=%u firmware=%s",
                static_cast<unsigned>(selected), installed[selected].firmware_code.c_str());
            trace(device_info);

            if (emulator.set_device(static_cast<int>(selected))) {
                trace("Device selected OK");

                trace("Mounting device drives");
                emulator.mount_device_drives();
                trace("Device drives mounted");

            } else {
                trace("Device initialization failed");
                return 1;
            }
        } else {
            trace("No Symbian firmware installed");
            return 1;
        }
        

        trace("[GPU] Creating EKA2L1 graphics driver");

        eka2l1::drivers::window_system_info window_info{};

        auto graphics_driver =
            eka2l1::drivers::create_graphics_driver(
                eka2l1::drivers::graphic_api::opengl,
                window_info
            );

        if (!graphics_driver) {
            trace("[GPU] Graphics driver creation FAILED");
            sceKernelExitProcess(1);
            return 1;
        }

        trace("[GPU] Graphics driver created");

        graphics_driver->update_surface_size(
            eka2l1::vec2(960, 544)
        );

        trace("[GPU] Surface size configured");

        glViewport(0, 0, 960, 544);
        glClearColor(0.05f, 0.45f, 0.20f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_FALSE);

        trace("[GPU] Driver test frame presented");


        graphics_driver->set_display_hook([]() {
            static unsigned frames = 0;
            ++frames;
            debug_frames.store(frames);

            if (frames <= 5 || frames % 300 == 0) {
                char msg[80];
                snprintf(msg, sizeof(msg),
                    "[GPU] Guest present #%u", frames);
                trace(msg);
            }

            // Swap is already performed by context_->swap_buffers().
        });

        trace("[GPU] Display hook installed");

        if (FILE *f = fopen(
                "ux0:data/eka2l1/jit.txt", "r")) {
            fclose(f);

            int rc = sceKernelCloseVMDomain();

            char msg[128];
            snprintf(msg, sizeof(msg),
                "[JIT] Main CloseVMDomain rc=0x%08X",
                (unsigned)rc);
            trace(msg);

            if (rc < 0)
                throw std::runtime_error(
                    "Main VM domain close failed");
        }

        auto symbian_task = [&]() {
            bool attached = false;
            bool worker_vm_open = false;
            eka2l1::epoc::screen *guest_screen = nullptr;
            std::size_t redraw_handle = 0;
            bool callback_registered = false;

            try {
                vita_profile_mark_jit();
                trace("[OS] Worker started");
    {
        const auto tid = sceKernelGetThreadId();
        const int before =
            sceKernelGetThreadCpuAffinityMask(tid);
        const int rc =
            sceKernelChangeThreadCpuAffinityMask(
                tid, SCE_KERNEL_CPU_MASK_USER_0);
        const int after =
            sceKernelGetThreadCpuAffinityMask(tid);

        if (FILE *f = fopen(
                "ux0:data/eka2l1/affinity.log", "a")) {
            fprintf(f,
                "[AFFINITY] JIT before=0x%08X rc=0x%08X after=0x%08X\n",
                (unsigned)before,
                (unsigned)rc,
                (unsigned)after);
            fclose(f);
        }
    }


                if (FILE *f = fopen(
                        "ux0:data/eka2l1/jit.txt", "r")) {
                    fclose(f);

                    int rc = sceKernelOpenVMDomain();

                    char msg[128];
                    snprintf(msg, sizeof(msg),
                        "[JIT] Worker OpenVMDomain rc=0x%08X",
                        (unsigned)rc);
                    trace(msg);

                    if (rc < 0)
                        throw std::runtime_error(
                            "Worker VM domain failed");

                    worker_vm_open = true;
                }

                trace("[QUEUE] Submitting finish command");
                graphics_driver->wait_for_draws();
                trace("[QUEUE] Finish command completed");

                trace("[OS] Attaching graphics driver");
                emulator.set_graphics_driver(
                    graphics_driver.get()
                );
                attached = true;

                trace("[OS] Graphics driver attached");

                graphics_driver->wait_for_draws();
                trace("[QUEUE] Second synchronization OK");

                trace("[BOOT] Mounting drive Z");

                emulator.mount(
                    drive_z,
                    drive_media::rom,
                    eka2l1::host_path("ux0:data/eka2l1/drives/z/"),
                    io_attrib_internal |
                    io_attrib_write_protected
                );

                trace("[BOOT] Z mount returned");
                {
                    auto *io = emulator.get_io_system();
                    for (const char *name : {"euser.dll", "libstdcpp.dll"}) {
                        const std::string path = std::string("Z:\\sys\\bin\\") + name;
                        const auto guest = eka2l1::guest_path::from_utf8(path);
                        char info[160];
                        auto file = io->open_file(guest, READ_MODE | BIN_MODE);
                        if (file) {
                            snprintf(info, sizeof(info), "[Z-CHECK] %s open bytes=%llu", path.c_str(),
                                static_cast<unsigned long long>(file->size()));
                        } else {
                            snprintf(info, sizeof(info), "[Z-CHECK] %s %s", path.c_str(),
                                io->exist(guest) ? "open failed" : "missing");
                        }
                        trace(info);
                    }
                }

                trace("[BOOT] Initializing user parties");
                emulator.initialize_user_parties();
                trace("[BOOT] User parties initialized");

                trace("[BOOT] Loading package registries");
                emulator.get_packages()->load_registries();
                trace("[BOOT] Package registries loaded");

                trace("[BOOT] Migrating legacy registries");
                emulator.get_packages()->migrate_legacy_registries();
                trace("[BOOT] Legacy registries migrated");


                graphics_driver->wait_for_draws();
                trace("[BOOT] Graphics synchronization OK");

                trace("[BOOT] Stage two completed");

                trace("[WS] Finding window server");

                auto *kern = emulator.get_kernel_system();
                auto *ws = get_window_server(kern);

                if (ws) {
                    trace("[WS] Window server found");

                    const std::lock_guard<eka2l1::kernel_system>
                        kernel_guard(*kern);

                    guest_screen = ws->get_screens();

                    if (guest_screen) {
                        trace("[WS] Guest screen found");

                        const std::lock_guard<std::mutex>
                            screen_guard(guest_screen->screen_mutex);

                        if (!guest_screen->screen_texture) {
                            trace("[WS] Creating screen texture");

                            guest_screen->set_screen_mode(
                                ws,
                                graphics_driver.get(),
                                guest_screen->crr_mode
                            );

                            trace("[WS] Screen mode configured");
                        }

                        redraw_handle =
                            guest_screen->add_screen_redraw_callback(
                                graphics_driver.get(),
                                [](void *data,
                                   eka2l1::epoc::screen *scr,
                                   bool) {
                                    vita_present_screen(
                                        static_cast<
                                            eka2l1::drivers::graphics_driver *
                                        >(data),
                                        scr
                                    );
                                }
                            );

                        callback_registered = true;
                        trace("[WS] Redraw callback installed");

                        trace("[WS] Requesting initial redraw");
                        guest_screen->redraw(graphics_driver.get());
                        trace("[WS] Initial redraw returned");
                    } else {
                        trace("[WS] Guest screen NOT found");
                    }
                } else {
                    trace("[WS] Window server NOT found");
                }


                
trace("[APP] Finding AppList server");


bool app_loaded = false;

auto *alserv = reinterpret_cast<eka2l1::applist_server *>(
    kern->get_by_name<eka2l1::service::server>(
        eka2l1::get_app_list_server_name_by_epocver(
            kern->get_epoc_version()
        )
    )
);

if (alserv) {
    trace("[APP] AppList server found");

    const char *sis_path =
        "ux0:data/eka2l1/install.sis";

    FILE *sis = fopen(sis_path, "rb");

    if (!sis) {
        const int error = errno;
        char msg[160];

        snprintf(msg, sizeof(msg),
            "[SIS] Open failed: errno=%d (%s)",
            error, strerror(error));

        trace(msg);
    } else {
        trace("[SIS] Installer detected");
    }

    if (sis) {
        fclose(sis);

        trace("[SIS] Installation started");

        auto result = emulator.get_packages()->install_package(
            eka2l1::host_path(sis_path),
            drive_c,
            nullptr, nullptr, true
        );

        char msg[128];
        snprintf(msg, sizeof(msg),
            "[SIS] Installation result: %d",
            static_cast<int>(result));
        trace(msg);

        if (result == eka2l1::package::installation_result_success) {
            trace("[SIS] Installation successful");

            if (rename(sis_path,
                "ux0:data/eka2l1/installed.sis") != 0) {
                trace("[SIS] Package rename failed");
            }

            alserv->rescan_registries(
                emulator.get_io_system()
            );

            trace("[APP] Registry rescan completed");
        }
    }

    auto &regs = alserv->get_registerations();
    debug_apps.store(static_cast<unsigned>(regs.size()));

    FILE *list = fopen(
        "ux0:data/eka2l1/apps.txt", "w");

    if (list) {
        for (auto &entry : regs) {
            fprintf(list, "0x%08X %s\n",
                static_cast<unsigned>(
                    entry.mandatory_info.uid),
                entry.is_system_app()
                    ? "SYSTEM" : "USER");
        }

        fclose(list);
        trace("[APP] Application list exported");
    }

    unsigned int uid = 0x10005902;

    FILE *launch = fopen(
        "ux0:data/eka2l1/launch.txt", "r");

    if (launch) {
        unsigned int requested = 0;

        if (fscanf(launch, "%x", &requested) == 1)
            uid = requested;

        fclose(launch);
    }

    char info[128];

    snprintf(info, sizeof(info),
        "[APP] Launch UID: 0x%08X", uid);
    trace(info);

    debug_uid.store(uid);
    auto *reg = alserv->get_registration(uid);

    if (reg) {
        eka2l1::epoc::apa::command_line cmdline{};

        {
            const std::lock_guard<eka2l1::kernel_system>
                guard(*kern);

            app_loaded = alserv->launch_app(
                *reg, cmdline, nullptr,
                [](eka2l1::kernel::process *) {
                    trace("[APP] Application exit callback");
                }
            );
        }

        trace("[APP] Native launch returned");
    } else {
        trace("[APP] Requested UID NOT found");
    }
} else {
    trace("[APP] AppList server NOT found");
}

if (app_loaded) {
                    trace("[APP] Process loaded successfully");
                } else {
                    trace("[APP] Process loading FAILED");
                }

                if (app_loaded) {
                    trace("[CPU] Entering Symbian execution loop");

                    unsigned long iterations = 0;
                    auto next_input =
                        std::chrono::steady_clock::now();

                    while (!emulator.should_exit()) {
                        const auto now =
                            std::chrono::steady_clock::now();

                        if (now >= next_input) {
                            next_input = now +
                                std::chrono::microseconds(8333);

                            SceCtrlData pad{};
                            sceCtrlPeekBufferPositive(0, &pad, 1);
                            debug_poll_buttons(pad.buttons);

                            if (pad.buttons & SCE_CTRL_START) {
                                trace("[CPU] START pressed");
                                break;
                            }

                            vita_poll_touch(ws);
                        }

                        if (iterations == 0)
                            trace("[CPU] Before first loop");

                        int result = emulator.loop();

                        ++iterations;
                        debug_loops.store(
                            static_cast<unsigned>(iterations));

                        if (iterations == 1)
                            trace("[CPU] First loop completed");

                        if (iterations == 100)
                            trace("[CPU] 100 loops completed");

                        if (iterations == 1000)
                            trace("[CPU] 1000 loops completed");

                        if (iterations == 10000)
                            trace("[CPU] 10000 loops completed");

                        if (result == 0) {
                            trace("[CPU] loop returned zero");
                            break;
                        }
                    }

                    char cpu_info[128];
                    snprintf(cpu_info, sizeof(cpu_info),
                        "[CPU] Finished: iterations=%lu should_exit=%d",
                        iterations, static_cast<int>(emulator.should_exit()));
                    trace(cpu_info);
                }





                trace("Waiting for START button");

                while (true) {
                    SceCtrlData pad{};
                    sceCtrlPeekBufferPositive(0, &pad, 1);
                        debug_poll_buttons(pad.buttons);

                    if (pad.buttons & SCE_CTRL_START)
                        break;

                    sceKernelDelayThread(16000);
                }

            } catch (const std::exception &e) {
                trace("[OS] Worker exception");
                trace(e.what());
            } catch (...) {
                trace("[OS] Unknown worker exception");
            }

            if (callback_registered && guest_screen) {
                trace("[WS] Removing redraw callback");
                guest_screen->remove_screen_redraw_callback(
                    redraw_handle
                );
                graphics_driver->wait_for_draws();
                trace("[WS] Redraw callback removed");
            }

            if (attached) {
                try {
                    trace("[OS] Detaching graphics driver");
                    emulator.set_graphics_driver(nullptr);
                    trace("[OS] Graphics driver detached");
                } catch (...) {
                    trace("[OS] Graphics detach FAILED");
                }
            }

            if (worker_vm_open) {
                int rc = sceKernelCloseVMDomain();

                char msg[128];
                snprintf(msg, sizeof(msg),
                    "[JIT] Worker CloseVMDomain rc=0x%08X",
                    (unsigned)rc);
                trace(msg);
            }

            trace("[GPU] Requesting queue shutdown");
            graphics_driver->abort();
            trace("[OS] Worker finished");
        };

        pthread_attr_t worker_attr;
        int rc = pthread_attr_init(&worker_attr);

        if (rc != 0)
            throw std::runtime_error(
                "pthread_attr_init failed");

        rc = pthread_attr_setstacksize(
            &worker_attr, 1024 * 1024);

        if (rc != 0) {
            pthread_attr_destroy(&worker_attr);
            throw std::runtime_error(
                "pthread_attr_setstacksize failed");
        }

        pthread_t symbian_worker;

        trace("[OS] Creating worker with 1 MiB stack");

        rc = pthread_create(
            &symbian_worker,
            &worker_attr,
            [](void *arg) -> void * {
                auto *task = static_cast<
                    decltype(symbian_task) *>(arg);
                (*task)();
                return nullptr;
            },
            &symbian_task);

        pthread_attr_destroy(&worker_attr);

        if (rc != 0)
            throw std::runtime_error(
                "pthread_create failed");



        
    {
        const auto tid = sceKernelGetThreadId();
        const int before =
            sceKernelGetThreadCpuAffinityMask(tid);
        const int rc =
            sceKernelChangeThreadCpuAffinityMask(
                tid, SCE_KERNEL_CPU_MASK_USER_1);
        const int after =
            sceKernelGetThreadCpuAffinityMask(tid);

        if (FILE *f = fopen(
                "ux0:data/eka2l1/affinity.log", "a")) {
            fprintf(f,
                "[AFFINITY] GRAPHICS before=0x%08X rc=0x%08X after=0x%08X\n",
                (unsigned)before,
                (unsigned)rc,
                (unsigned)after);
            fclose(f);
        }
    }
trace("[GPU] Entering graphics run loop");
        graphics_driver->run();
        trace("[GPU] Graphics run loop returned");

        pthread_join(symbian_worker, nullptr);
        trace("[OS] Worker joined");

        graphics_driver.reset();
        trace("[GPU] Graphics driver destroyed");

    } catch (const std::exception &e) {
        trace(e.what());
    } catch (...) {
        trace("Unknown exception");
    }

    trace("Exiting");
    sceKernelExitProcess(0);
    return 0;
}
