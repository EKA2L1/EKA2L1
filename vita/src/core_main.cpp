
#include <cstdio>
#include <exception>
#include <thread>

#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/ctrl.h>

#include <config/config.h>
#include <config/app_settings.h>
#include <system/epoc.h>
#include <system/devices.h>
#include <common/log.h>
#include <common/path.h>

extern "C" {
    unsigned int _newlib_heap_size_user = 192 * 1024 * 1024;
}

static void trace(const char *message) {
    FILE *file = fopen("ux0:data/eka2l1/core.log", "a");
    if (file) {
        fprintf(file, "%s\n", message);
        fflush(file);
        fclose(file);
    }
}

int main() {
    sceIoMkdir("ux0:data/eka2l1", 0777);
    remove("ux0:data/eka2l1/core.log");

    trace("EKA2L1 PS Vita Core Preview");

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
        conf.enable_upnp = false;
        conf.cpu_load_save = false;
        conf.enable_hw_gles1 = false;

        trace("Creating app settings");
        eka2l1::config::app_settings settings(&conf);

        eka2l1::system_create_components comp;
        comp.graphics_ = nullptr;
        comp.audio_ = nullptr;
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
            trace("Selecting device 0");

            if (emulator.set_device(0)) {
                trace("Device selected OK");

                trace("Mounting device drives");
                emulator.mount_device_drives();
                trace("Device drives mounted");

            } else {
                trace("Device initialization failed");
            }
        } else {
            trace("No Symbian firmware installed");
        }
        trace("Waiting for START button");

        while (true) {
            SceCtrlData pad{};
            sceCtrlPeekBufferPositive(0, &pad, 1);

            if (pad.buttons & SCE_CTRL_START)
                break;

            sceKernelDelayThread(16000);
        }

    } catch (const std::exception &e) {
        trace(e.what());
    } catch (...) {
        trace("Unknown exception");
    }

    trace("Exiting");
    sceKernelExitProcess(0);
    return 0;
}
