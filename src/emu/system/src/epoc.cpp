#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif
#include <cstdio>
#ifdef __vita__
extern "C" void vita_debug_add_instructions(
    unsigned long long count);
#endif


#if defined(__vita__)
#include <cstdio>

static void vita_rom_trace(const char *msg) {
    FILE *f = std::fopen("ux0:data/eka2l1/core.log", "a");
    if (f) {
        std::fprintf(f, "[ROM] %s\n", msg);
        std::fflush(f);
        std::fclose(f);
    }
}
#else
static void vita_rom_trace(const char *) {}
#endif

/*
 * Copyright (c) 2018 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project 
 * (see bentokun.github.com/EKA2L1).
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <common/path_types.h>
#include <common/configure.h>

#include <common/algorithm.h>
#include <common/archive.h>
#include <common/chunkyseri.h>
#include <common/container.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>
#include <common/platform.h>
#include <common/random.h>

#include <disasm/disasm.h>

#include <system/consts.h>
#include <system/epoc.h>
#include <system/hal.h>

#include <utils/panic.h>

#ifdef ENABLE_SCRIPTING
#include <scripting/manager.h>
#endif

#include <services/applist/applist.h>

#include <array>
#include <atomic>
#include <deque>
#include <fstream>
#include <string>

#include <disasm/disasm.h>
#include <drivers/audio/audio.h>
#include <drivers/itc.h>
#include <gdbstub/gdbstub.h>

#include <kernel/kernel.h>
#include <mem/mem.h>
#include <mem/ptr.h>

#include <dispatch/libraries/egl/snapshot.h>
#include <dispatch/libraries/register.h>
#include <dispatch/dispatcher.h>
#include <j2me/applist.h>
#include <kernel/libmanager.h>
#include <kernel/timing.h>
#include <ldd/collection.h>
#include <loader/e32img.h>
#include <loader/rom.h>
#include <package/manager.h>
#include <services/init.h>
#include <vfs/vfs.h>

#include <cpu/arm_factory.h>
#include <cpu/arm_utils.h>

#include <config/app_settings.h>
#include <config/config.h>

#include <services/window/screen.h>
#include <services/window/window.h>
#include <system/devices.h>
#include <system/software.h>

namespace eka2l1 {
    // https://www.techiedelight.com/check-if-a-string-ends-with-another-string-in-cpp/
    // This should be in C++ 20. So put a temporary for now here.
    static bool std_string_ends_with(std::string const &str, std::string const &suffix) {
        if (str.length() < suffix.length()) {
            return false;
        }
        return str.compare(str.length() - suffix.length(), suffix.length(), suffix) == 0;
    }

#define HAL_ENTRY(generic_name, display_name, num, num_old) hal_entry_##generic_name = num,

    enum hal_entry {
#include <kernel/hal.def>
    };
    
    static const char *PATCH_FOLDER_PATH = ".//patch//";

    system_create_components::system_create_components()
        : graphics_(nullptr)
        , audio_(nullptr)
        , conf_(nullptr)
        , settings_(nullptr) {
    }

    // A game card can hold two builds of one title, `<code>` and `<code>_1`, sharing an app UID.
    struct ngage_game_card_layout {
        host_path app_folder_to_run;

        // Empty when the card holds a single folder.
        host_path app_folder_to_unregister;

        host_path app_folder_for_libs;
    };

    class system_impl {
        std::mutex mut;

        arm::core_instance cpu;
        arm::exclusive_monitor_instance exmonitor;

        arm_emulator_type cpu_type;

        drivers::graphics_driver *gdriver;
        drivers::audio_driver *adriver;
        drivers::sensor_driver *ssdriver;

        std::unique_ptr<memory_system> mem_;
        std::unique_ptr<kernel_system> kern_;
        std::unique_ptr<device_manager> dvcmngr_;
        std::unique_ptr<ntimer> timing_;
        std::unique_ptr<io_system> io_;
        std::unique_ptr<disasm> disassembler_;
        std::unique_ptr<gdbstub> stub_;
        std::unique_ptr<dispatch::dispatcher> dispatcher_;
        std::unique_ptr<manager::packages> packages_;
        std::unique_ptr<j2me::app_list> j2me_applist_;

        // What mount_device_drive() put under C, D and E. The real path tells them apart
        // from drives the frontend has mounted over them since.
        struct device_drive_mount {
            host_path folder;
            host_path real_path;
        };

        std::array<device_drive_mount, 3> device_drive_mounts_;

#if ENABLE_SCRIPTING
        std::unique_ptr<manager::scripts> scripting_;
#endif

        debugger_base *debugger_;
        loader::rom romf_;
        window_server *winserv_;

        config::state *conf_;
        config::app_settings *app_settings_;
        host_path cache_root_;

        std::atomic<bool> exit = false;
        std::atomic<bool> paused = false;

        // The frontend's request, which device access and resets must preserve
        std::atomic<bool> pause_requested = false;
        std::atomic<std::uint32_t> pause_count = 0;

        struct session_state {
            std::shared_ptr<kernel::snapshot> kernel_;
            dispatch::host_state host_;

            // None without a graphics driver
            std::shared_ptr<dispatch::egl_snapshot> graphics_;
        };

        struct saved_state {
            session_state state_;
            system::state_info info_;
        };

        // Changed only while frozen. The lock is for readers on other threads.
        std::deque<saved_state> states_;
        mutable std::mutex states_mut_;

        std::atomic<std::size_t> state_capacity_ = system::DEFAULT_STATE_CAPACITY;
        std::uint64_t next_state_id_ = 1;

        void capture_thumbnail(system::state_info &info);
        kernel::snapshot_error capture_state(session_state &state);
        kernel::snapshot_error load_snapshot(const session_state target);
        bool apply_state(const session_state &state);
        void drop_states(const bool driver_alive);

        template <typename F>
        kernel::snapshot_error while_frozen(F &&func);

        std::unordered_map<uint32_t, hal_instance> hals_;

        bool startup_inited = false;

        std::optional<filesystem_id> rom_fs_id_;
        std::optional<filesystem_id> physical_fs_id_;

        system *parent_;

        std::size_t gdb_stub_breakpoint_callback_handle_;
        std::size_t ldd_request_load_callback_handle_;

        common::identity_container<system_reset_callback_type> reset_callbacks_;

    public:
        explicit system_impl(system *parent, system_create_components &param);

        ~system_impl() {
            // Join the timer thread before anything else goes away: its event
            // callbacks (kernel timers, animation scheduler redraws) run
            // concurrently and reach into the kernel, window server and font state
            // that the teardown below frees.
            if (timing_) {
                timing_->stop();
            }

#if ENABLE_SCRIPTING
            scripting_.reset();
#endif

            // Frontends may destroy the driver first
            drop_states(false);

            // Reset dispatchers...
            if (dispatcher_)
                dispatcher_->shutdown(gdriver);

            dispatcher_.reset();

            // We need to clear kernel content second, since some object do references to it,
            // and if we let it go in destructor it would be messy! :D
            if (kern_)
                kern_->wipeout();

            kern_.reset();
            mem_.reset();
            timing_.reset();
        };

        void set_graphics_driver(drivers::graphics_driver *graphics_driver);
        void set_audio_driver(drivers::audio_driver *audio_driver);
        void set_sensor_driver(drivers::sensor_driver *sensor_driver);

        void set_debugger(debugger_base *new_debugger) {
            debugger_ = new_debugger;
        }

        void setup_outsider() {
            vita_rom_trace("Before init_services");
            service::init_services(parent_);
            vita_rom_trace("init_services OK");

            // Try to set system language
            vita_rom_trace("Before set_system_language");
            set_system_language(static_cast<language>(conf_->language));
            vita_rom_trace("set_system_language OK");
            vita_rom_trace("Before init_hal");
            epoc::init_hal(parent_);
            vita_rom_trace("init_hal OK");

            // Initialize HLE finally
            vita_rom_trace("Creating HLE dispatcher");
            dispatcher_ = std::make_unique<dispatch::dispatcher>(kern_.get(), timing_.get());
            vita_rom_trace("HLE dispatcher OK");
            if (gdriver) {
                dispatcher_->set_graphics_driver(gdriver);
            }

            winserv_ = reinterpret_cast<window_server *>(kern_->get_by_name<service::server>(eka2l1::get_winserv_name_by_epocver(
                kern_->get_epoc_version())));
            packages_->var_resolver = [&](const int int_val) -> int {
                switch (int_val) {
                // HAL Display X
                case hal_entry_display_screen_x_pixels:
                    return winserv_->get_screen(0)->size().x;

                case hal_entry_display_screen_y_pixels:
                    return winserv_->get_screen(0)->size().y;

                case hal_entry_machine_uid: {
                    device *dvc = get_device_manager()->get_current();
                    return dvc ? dvc->machine_uid : 0;
                }

                case hal_entry_manufacturer:
                    return preset::MANUFACTURER_NOKIA_UID;

                default:
                    break;
                }

                return 0;
            };

            packages_->choose_lang = [&](const int *langs, const int count) {
                device *dvc = get_device_manager()->get_current();
                if (!dvc) {
                    LOG_WARN(SYSTEM, "No device is currently available, language choosen for package is: {}", num_to_lang(langs[0]));
                    return langs[0];
                }

                const int current_lang = get_config()->language;

                // First up, pick the device's current language
                auto lang_ite = std::find(langs, langs + count, current_lang);
                if (lang_ite != langs + count) {
                    LOG_INFO(SYSTEM, "Picked language for package: {}", num_to_lang(current_lang));
                    return current_lang;
                }

                // Pick the device's default language code
                lang_ite = std::find(langs, langs + count, dvc->default_language_code);
                if (lang_ite != langs + count) {
                    LOG_INFO(SYSTEM, "Picked language for package: {}", num_to_lang(dvc->default_language_code));
                    return dvc->default_language_code;
                }

                LOG_INFO(SYSTEM, "Picked language for package: {}", num_to_lang(langs[0]));
                return langs[0];
            };

            if (!stub_->is_server_enabled() && conf_->enable_gdbstub) {
                stub_->init(kern_.get(), io_.get());
                stub_->toggle_server(true);
            }

            if (stub_->is_server_enabled()) {
                gdb_stub_breakpoint_callback_handle_ = kern_->register_breakpoint_hit_callback([this](arm::core *cpu_core, kernel::thread *target,
                                                                                                   const std::uint32_t addr) {
                    if (stub_->is_connected()) {
                        cpu_core->stop();
                        cpu_core->set_pc(addr);

                        cpu_core->save_context(target->get_thread_context());

                        stub_->break_exec();
                        stub_->send_trap_gdb(target, 5);
                    }
                });
            }

            ldd_request_load_callback_handle_ = kern_->register_ldd_factory_request_callback(
                &ldd::get_factory_func);

            j2me_applist_ = std::make_unique<j2me::app_list>(*conf_);
        }

        std::uint32_t get_preset_emulate_cpu_hz(const epocver ever) {
            switch (ever) {
            case epocver::epoc6:
            case epocver::epocu6:
                return preset::SYSTEM_CPU_HZ_S60V1;

            case epocver::epoc70:
            case epocver::epoc7:
            case epocver::epoc80:
            case epocver::epoc81a:
            case epocver::epoc81b:
                return preset::SYSTEM_CPU_HZ_S60V2;

            case epocver::epoc91:
            case epocver::epoc93fp1:
            case epocver::epoc93fp2:
                return preset::SYSTEM_CPU_HZ_S60V3;

            case epocver::epoc94:
                return preset::SYSTEM_CPU_HZ_S60V5;

            case epocver::epoc95:
                return preset::SYSTEM_CPU_HZ_S3;

            case epocver::epoc10:
                return preset::SYSTEM_CPU_HZ_BELLE;

            default:
                break;
            }

            return preset::SYSTEM_CPU_HZ_S60V5;
        }
        
        bool is_s80_device_active() {
            device *crr = dvcmngr_->get_current();
            if (crr && crr->is_s80()) {
                return true;
            }

            return false;
        }

        void set_symbian_version_use(const epocver ever) {
            io_->set_epoc_ver(ever);

            // Use flexible model on 9.5 and onwards.
            mem_ = std::make_unique<memory_system>(exmonitor.get(), conf_, (ever >= epocver::epoc95) ? mem::mem_model_type::flexible : mem::mem_model_type::multiple, is_epocver_eka1(ever) ? true : false);

            io_->install_memory(mem_.get());

            // Install memory to the kernel, then set epoc version
            kern_->install_memory(mem_.get());
            kern_->set_epoc_version(ever);
            kern_->set_capped_cpu_hz(get_preset_emulate_cpu_hz(ever));
        }

        void start_access() {
            paused = true;

            if (kern_) {
                kern_->stop_cores_idling();
            }

            mut.lock();
        }

        void end_access() {
            paused = pause_requested.load();
            mut.unlock();
        }

        bool set_device(const std::uint8_t idx) {
            start_access();

            if (!reset(false, static_cast<std::int32_t>(idx))) {
                end_access();
                return false;
            }

            end_access();
            return true;
        }

        bool rescan_devices(const drive_number romdrv) {
            bool actually_found = false;

            {
                start_access();

                dvcmngr_->clear();

                // The installers create the drive folder in lower case ("drives/z/"),
                // and on a case-sensitive filesystem an upper-case probe finds nothing
                // and then persists the cleared device list below.
                std::string rom_drive_name = common::lowercase_string(
                    std::string(1, static_cast<char>(drive_to_char16(romdrv))));

                host_path storage_path;
                common::get_current_directory(storage_path);
                storage_path = eka2l1::absolute_path(conf_->storage, storage_path);

                host_path root_z_path(add_path(storage_path, "drives/" + rom_drive_name + "/"));
                auto ite = common::make_directory_iterator(root_z_path, "");
                if (!ite) {
                    return false;
                }

                ite->detail = true;

                common::dir_entry firm_entry;

                while (ite->next_entry(firm_entry) == 0) {
                    if ((firm_entry.type == common::file_type::FILE_DIRECTORY) && (firm_entry.name != ".")
                        && (firm_entry.name != "..")) {
                        const host_path full_entry_path = eka2l1::add_path(root_z_path,
                            firm_entry.name);

                        const epocver ver = loader::determine_rpkg_symbian_version(full_entry_path);

                        std::string manu, firm_name, model;
                        loader::determine_rpkg_product_info(full_entry_path, manu, firm_name, model);

                        // install_rom/install_rpkg save the ROM under roms/<lowercase
                        // firmcode>/, so match that or a case-sensitive filesystem sees
                        // no SYM.ROM and deletes an otherwise valid dump below.
                        const host_path rom_directory(eka2l1::add_path(storage_path, eka2l1::add_path("roms", common::lowercase_string(firm_name) + "\\")));
                        const host_path rom_file(eka2l1::add_path(rom_directory, "SYM.ROM"));
                        if (!common::exists(rom_file)) {
                            LOG_ERROR(SYSTEM, "Removing broken device: {} ({})", model, firm_name);
                            eka2l1::common::delete_folder(rom_directory);
                            eka2l1::common::delete_folder(full_entry_path);
                            continue;
                        }

                        LOG_INFO(SYSTEM, "Found a device: {} ({})", model, firm_name);

                        // devices.yml is rebuilt from scratch, so the folder is the only record left.
                        const bool isolated_drives = common::is_dir(eka2l1::host_path{eka2l1::add_path(storage_path,
                            device_isolated_drives_folder(firm_name))});

                        if (dvcmngr_->add_new_device(firm_name, model, manu, ver, 0, isolated_drives) != add_device_none) {
                            LOG_ERROR(SYSTEM, "Unable to add this device, silently ignore!");
                        } else {
                            actually_found = true;
                        }
                    }
                }

                dvcmngr_->save_devices();
                end_access();
            }

            if (actually_found) {
                conf_->device = 0;
                conf_->serialize(false);

                set_device(0);
            }

            return true;
        }

        void validate_current_device() {
            io_->validate_for_host();
        }

        std::size_t add_system_reset_callback(system_reset_callback_type type) {
            return reset_callbacks_.add(type);
        }

        bool remove_system_reset_callback(const std::size_t h) {
            return reset_callbacks_.remove(h);
        }

        void invoke_system_reset_callbacks() {
            for (auto cb : reset_callbacks_) {
                cb(parent_);
            }
        }

        void set_cpu_executor_type(const arm_emulator_type type) {
            cpu_type = type;
        }

        const arm_emulator_type get_cpu_executor_type() const {
            return cpu_type;
        }

        config::state *get_config() {
            return conf_;
        }

        device_manager *get_device_manager() {
            return dvcmngr_.get();
        }

        manager::packages *get_packages() {
            return packages_.get();
        }

        manager::scripts *get_scripts() {
#if ENABLE_SCRIPTING
            return scripting_.get();
#else
            return nullptr;
#endif
        }

        void set_config(config::state *confs) {
            conf_ = confs;
        }

        loader::rom *get_rom_info() {
            return &romf_;
        }

        epocver get_symbian_version_use() const {
            return kern_->get_epoc_version();
        }

        void prepare_reschedule() {
            cpu->stop();
        }

        const language get_system_language() const {
            return kern_->get_current_language();
        }

        void set_system_language(const language new_lang) {
            kern_->set_current_language(new_lang);
        }

        void startup();
        bool load(const guest_path &path, const std::u16string &cmd_arg);
        int loop();

        bool pause();
        bool unpause();

        kernel::snapshot_error save_state();
        kernel::snapshot_error load_state(const std::uint64_t id);
        std::vector<system::state_info> list_states() const;

        void set_state_capacity(const std::size_t capacity) {
            state_capacity_ = std::max<std::size_t>(capacity, 1);
        }

        memory_system *get_memory_system() {
            return mem_.get();
        }

        kernel_system *get_kernel_system() {
            return kern_.get();
        }

        hle::lib_manager *get_lib_manager() {
            return kern_->get_lib_manager();
        }

        io_system *get_io_system() {
            return io_.get();
        }

        ntimer *get_ntimer() {
            return timing_.get();
        }

        disasm *get_disasm() {
            return disassembler_.get();
        }

        gdbstub *get_gdb_stub() {
            return stub_.get();
        }

        drivers::graphics_driver *get_graphic_driver() {
            return gdriver;
        }

        drivers::audio_driver *get_audio_driver() {
            return adriver;
        }

        drivers::sensor_driver *get_sensor_driver() {
            return ssdriver;
        }

        arm::core *get_cpu() {
            return cpu.get();
        }

        dispatch::dispatcher *get_dispatcher() {
            return dispatcher_.get();
        }

        j2me::app_list *get_j2me_applist() {
            return j2me_applist_.get();
        }

        void mount(drive_number drv, const drive_media media, host_path path, const std::uint32_t attrib = io_attrib_none);
        void mount_device_drives();
        bool mount_device_drive(const drive_number drv);
        host_path get_device_drive_path(const drive_number drv);
        bool remount_device_drives();
        zip_mount_error mount_game_zip(drive_number drv, const drive_media media, const host_path &zip_path, const std::uint32_t attrib = io_attrib_none, progress_changed_callback progress_cb = nullptr, cancel_requested_callback cancel_cb = nullptr);
        ngage_game_card_install_error install_ngage_game_card(const host_path &card_path, std::function<void(std::string)> game_name_found_cb, progress_changed_callback progress_cb = nullptr);
        ngage_game_card_install_error install_ngage_game_card_archive(const host_path &archive_path, std::function<void(std::string)> game_name_found_cb, progress_changed_callback progress_cb);
        ngage_game_card_install_error find_singular_ngage_game(const host_path &system_apps_folder_path, apa_app_registry &result, ngage_game_card_layout *layout_out = nullptr);
        bool get_ngage_game_info_mounted(apa_app_registry &result);

        bool reset(const bool lock_sys, const std::int32_t new_index = -1);
        void do_state(common::chunkyseri &seri);

        package::installation_result install_package(host_path path, drive_number drv);
        bool load_rom(const host_path &path);

        void request_exit();
        bool should_exit() const {
            return exit;
        }

        void add_new_hal(uint32_t hal_category, hal_instance &hal_com);
        epoc::hal *get_hal(uint32_t category);

        void initialize_user_parties();
    };

    void system_impl::do_state(common::chunkyseri &seri) {
    }

    static constexpr std::uint32_t DEFAULT_CPU_HZ = 484000000;

    void system_impl::startup() {
        exit = false;

        // Initialize all the system that doesn't depend on others first
        timing_ = std::make_unique<ntimer>(DEFAULT_CPU_HZ);
        timing_->set_realtime_level(get_realtime_level_from_string(conf_->rtos_level.c_str()));

        file_system_inst physical_fs = create_physical_filesystem(epocver::epoc94, "");
        physical_fs_id_ = io_->add_filesystem(physical_fs);

        exmonitor = arm::create_exclusive_monitor(cpu_type, 1);
        cpu = arm::create_core(exmonitor.get(), cpu_type);

        kern_ = std::make_unique<kernel_system>(parent_, timing_.get(), io_.get(), conf_, app_settings_, &romf_, cpu.get(),
            disassembler_.get());

        epoc::init_panic_descriptions();
    }

    system_impl::system_impl(system *parent, system_create_components &param)
        : parent_(parent)
        , debugger_(nullptr)
        , gdriver(param.graphics_)
        , adriver(param.audio_)
        , conf_(param.conf_)
        , app_settings_(param.settings_)
        , cache_root_(param.cache_root_)
        , exit(false) {
#if defined(__vita__)
        cpu_type = arm_emulator_type::dyncom;

        if (auto *f = std::fopen(
                "ux0:data/eka2l1/jit.txt", "r")) {
            std::fclose(f);
            cpu_type = arm_emulator_type::r12l1;
        }

        if (auto *f = std::fopen(
                "ux0:data/eka2l1/core.log", "a")) {
            std::fprintf(f, "[CPU] Backend: %s\n",
                cpu_type == arm_emulator_type::r12l1
                    ? "R12L1 JIT" : "Dyncom");
            std::fclose(f);
        }
#elif EKA2L1_ARCH(ARM)
        cpu_type = arm_emulator_type::r12l1;
#elif EKA2L1_PLATFORM(IOS)
        // Legacy iOS configurations may still carry the desktop "dynarmic" default.
        const auto backend = common::lowercase_string(conf_->cpu_backend);
        cpu_type = arm_emulator_type::ekalynx;
        if (backend == "dyncom")
            cpu_type = arm_emulator_type::dyncom;
#if EKA2L1_IOS_DYNARMIC
        if (conf_->ios_use_jit && arm::host_can_jit()) {
            cpu_type = arm_emulator_type::dynarmic;
        }
#endif
        LOG_INFO(SYSTEM, "iOS CPU backend: {} (JIT opt-in: {}, JIT permission: {})",
            common::lowercase_string(arm::arm_emulator_type_to_string(cpu_type)),
            conf_->ios_use_jit, arm::host_can_jit());
#else
        cpu_type = arm::string_to_arm_emulator_type(conf_->cpu_backend);
#endif
        dvcmngr_ = std::make_unique<device_manager>(conf_);

        disassembler_ = std::make_unique<disasm>();
        io_ = std::make_unique<io_system>();
        stub_ = std::make_unique<gdbstub>();
        packages_ = std::make_unique<manager::packages>(io_.get(), conf_);
    }

    void system_impl::set_graphics_driver(drivers::graphics_driver *graphics_driver) {
        start_access();

        if (gdriver != graphics_driver) {
            drop_states(false);
        }

        gdriver = graphics_driver;

        if (dispatcher_) {
            dispatcher_->set_graphics_driver(gdriver);
        }

        end_access();
    }

    void system_impl::set_audio_driver(drivers::audio_driver *aud_driver) {
        adriver = aud_driver;
    }

    void system_impl::set_sensor_driver(drivers::sensor_driver *sensor_driver) {
        ssdriver = sensor_driver;
    }

    bool system_impl::load(const guest_path &path, const std::u16string &cmd_arg) {
        process_ptr pr = kern_->spawn_new_process(path, cmd_arg);

        if (!pr) {
            return false;
        }

        pr->run();
        return true;
    }

    bool system_impl::pause() {
        paused = true;

        if (kern_)
            kern_->stop_cores_idling();

        const std::lock_guard<std::mutex> guard(mut);

        // Device access may have cleared it while this waited for the lock
        paused = true;
        pause_requested = true;
        pause_count++;

        if (timing_)
            timing_->set_paused(true);

        if (adriver)
            adriver->suspend(drivers::audio_suspend_reason_emulation);

        return true;
    }

    bool system_impl::unpause() {
        const std::lock_guard<std::mutex> guard(mut);
        paused = false;
        pause_requested = false;

        if (timing_ && kern_) {
            // The guest wall clock follows the host across a pause; the lock keeps
            // callbacks from reading it before it has caught up.
            const std::lock_guard<kernel_system> kern_guard(*kern_);
            kern_->advance_base_time(timing_->set_paused(false));
        }

        if (adriver)
            adriver->resume(drivers::audio_suspend_reason_emulation);

        return true;
    }

    template <typename F>
    kernel::snapshot_error system_impl::while_frozen(F &&func) {
        const std::uint32_t pauses_before = pause_count;
        const bool was_paused = pause_requested;

        if (!was_paused) {
            pause();
        }

        kernel::snapshot_error result = kernel::snapshot_error::busy;

        {
            const std::lock_guard<std::mutex> guard(mut);

            if (kern_ && timing_) {
                const std::lock_guard<kernel_system> kern_guard(*kern_);
                result = func();
            }
        }

        // Someone else pausing meanwhile still expects to be the one to resume
        if (!was_paused && (pause_count == pauses_before + 1)) {
            unpause();
        }

        return result;
    }

    kernel::snapshot_error system_impl::capture_state(session_state &state) {
        kernel::snapshot_error err = kernel::snapshot_error::none;
        dispatch::host_state host;

        if (dispatcher_) {
            host = dispatcher_->save_host_state();
        }

        auto snap = kern_->capture_snapshot(err);

        if (!snap) {
            return err;
        }

        std::shared_ptr<dispatch::egl_snapshot> graphics;

        if (dispatcher_ && gdriver) {
            graphics = dispatcher_->save_graphics();

            if (!graphics) {
                return kernel::snapshot_error::unsupported;
            }
        }

        state = { std::move(snap), std::move(host), std::move(graphics) };
        return err;
    }

    bool system_impl::apply_state(const session_state &state) {
        if (!dispatcher_) {
            return true;
        }

        dispatcher_->restore_host_state(state.host_, adriver);
        return !state.graphics_ || dispatcher_->get_egl_controller().restore_snapshot(*state.graphics_);
    }

    void system_impl::drop_states(const bool driver_alive) {
        std::deque<saved_state> dropped;

        {
            const std::lock_guard<std::mutex> guard(states_mut_);
            dropped.swap(states_);
        }

        if (!driver_alive) {
            for (saved_state &state : dropped) {
                if (state.state_.graphics_) {
                    state.state_.graphics_->forget_driver();
                }
            }
        }
    }

    void system_impl::capture_thumbnail(system::state_info &info) {
        static constexpr int THUMBNAIL_MAX_EDGE = 320;

        if (!kern_ || !gdriver) {
            return;
        }

        epoc::screen *scr = nullptr;

        {
            const std::lock_guard<kernel_system> guard(*kern_);
            window_server *winserv = reinterpret_cast<window_server *>(kern_->get_by_name<service::server>(
                get_winserv_name_by_epocver(kern_->get_epoc_version())));

            scr = winserv ? winserv->get_current_focus_screen() : nullptr;
        }

        if (!scr || !scr->screen_texture) {
            return;
        }

        const eka2l1::vec2 size = scr->current_mode().size * scr->display_scale_factor;

        if ((size.x <= 0) || (size.y <= 0)) {
            return;
        }

        std::vector<std::uint8_t> pixels(static_cast<std::size_t>(size.x) * size.y * 4);

        if (!drivers::read_bitmap(gdriver, scr->screen_texture, eka2l1::point(0, 0), size, 32, pixels.data())) {
            return;
        }

        const int factor = (std::max(size.x, size.y) + THUMBNAIL_MAX_EDGE - 1) / THUMBNAIL_MAX_EDGE;
        const int width = size.x / factor;
        const int height = size.y / factor;

        if ((width <= 0) || (height <= 0)) {
            return;
        }

        auto thumbnail = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(width) * height * 4);

        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                std::uint32_t sums[3] = {};

                for (int sy = 0; sy < factor; sy++) {
                    const std::uint8_t *src = pixels.data() + ((static_cast<std::size_t>(y) * factor + sy) * size.x + x * factor) * 4;

                    for (int sx = 0; sx < factor; sx++, src += 4) {
                        sums[0] += src[0];
                        sums[1] += src[1];
                        sums[2] += src[2];
                    }
                }

                std::uint8_t *dest = thumbnail->data() + (static_cast<std::size_t>(y) * width + x) * 4;
                for (int c = 0; c < 3; c++) {
                    dest[c] = static_cast<std::uint8_t>(sums[c] / (factor * factor));
                }

                // The screen texture's alpha is not meaningful
                dest[3] = 0xFF;
            }
        }

        info.thumbnail = std::move(thumbnail);
        info.thumbnail_width = width;
        info.thumbnail_height = height;
    }

    kernel::snapshot_error system_impl::save_state() {
        system::state_info info{};

        // Before freezing, since the readback waits for the graphics thread
        capture_thumbnail(info);

        std::deque<saved_state> dropped;

        const kernel::snapshot_error result = while_frozen([&]() {
            session_state state;
            const kernel::snapshot_error err = capture_state(state);

            if (err != kernel::snapshot_error::none) {
                return err;
            }

            LOG_INFO(SYSTEM, "State saved, {} KB", state.kernel_->memory_size() / 1024);

            info.id = next_state_id_++;
            info.save_time = static_cast<std::int64_t>(std::time(nullptr));

            const std::lock_guard<std::mutex> guard(states_mut_);
            states_.push_back({ std::move(state), std::move(info) });

            while (states_.size() > state_capacity_) {
                dropped.push_back(std::move(states_.front()));
                states_.pop_front();
            }

            return err;
        });

        // Freed outside the lock, as releasing graphics objects waits for the graphics thread
        dropped.clear();
        return result;
    }

    kernel::snapshot_error system_impl::load_snapshot(const session_state target) {
        if (!target.kernel_) {
            return kernel::snapshot_error::stale;
        }

        if (dispatcher_ && target.graphics_ && !dispatcher_->get_egl_controller().can_restore(*target.graphics_)) {
            return kernel::snapshot_error::objects_changed;
        }

        // Only to go back to if the graphics state can't follow
        session_state undo;
        kernel::snapshot_error err = capture_state(undo);

        if (err != kernel::snapshot_error::none) {
            return err;
        }

        err = kern_->restore_snapshot(*target.kernel_);

        if (err == kernel::snapshot_error::none) {
            if (!apply_state(target)) {
                LOG_ERROR(SYSTEM, "The graphics state can't be restored, going back");

                if ((kern_->restore_snapshot(*undo.kernel_) != kernel::snapshot_error::none) || !apply_state(undo)) {
                    LOG_ERROR(SYSTEM, "The state before the load can't be restored either");
                }

                return kernel::snapshot_error::unsupported;
            }
        }

        return err;
    }

    kernel::snapshot_error system_impl::load_state(const std::uint64_t id) {
        std::deque<saved_state> dropped;

        const kernel::snapshot_error result = while_frozen([&]() {
            const auto find = [this, id]() {
                return std::find_if(states_.begin(), states_.end(), [id](const saved_state &state) {
                    return state.info_.id == id;
                });
            };

            auto target = find();

            if (target == states_.end()) {
                return kernel::snapshot_error::stale;
            }

            const kernel::snapshot_error err = load_snapshot(target->state_);

            if (err == kernel::snapshot_error::none) {
                const std::lock_guard<std::mutex> guard(states_mut_);
                target = find();

                std::move(std::next(target), states_.end(), std::back_inserter(dropped));
                states_.erase(std::next(target), states_.end());
            }

            return err;
        });

        dropped.clear();
        return result;
    }

    std::vector<system::state_info> system_impl::list_states() const {
        const std::lock_guard<std::mutex> guard(states_mut_);
        std::vector<system::state_info> infos;

        for (const saved_state &state : states_) {
            infos.push_back(state.info_);
        }

        return infos;
    }

    int system_impl::loop() {
        const std::lock_guard<std::mutex> guard(mut);

        if (paused) {
            return 1;
        }

        if (dispatcher_) {
            // Objects orphaned by a dead process are destroyed here, where no kernel lock is
            // held: an audio teardown waits out the render callback, which needs that lock.
            dispatcher_->flush_pending_teardown();
        }

        bool should_step = false;
        bool script_hits_the_feels = false;

        kernel::thread *to_run = kern_->crr_thread();

#ifdef __vita__
        static unsigned long vita_loops = 0;
        static unsigned long vita_active = 0;
        static unsigned long vita_idle = 0;
        static unsigned long long vita_instructions = 0;

        ++vita_loops;

        if (to_run)
            ++vita_active;
        else
            ++vita_idle;

        if (vita_loops <= 10 || vita_loops % 10000 == 0) {
            if (FILE *f = fopen("ux0:data/eka2l1/core.log", "a")) {
                fprintf(f,
                    "[SCHED] loops=%lu active=%lu idle=%lu instructions=%llu thread=%p\\n",
                    vita_loops, vita_active, vita_idle,
                    vita_instructions, static_cast<void *>(to_run));
                fclose(f);
            }
        }
#endif

#ifdef ENABLE_SCRIPTING
        manager::scripts *scripter = get_scripts();
#endif

        if (stub_->is_server_enabled()) {
            stub_->handle_packet();

            if (stub_->get_cpu_halt_flag()) {
                if (stub_->get_cpu_step_flag()) {
                    should_step = true;
                } else {
                    return 1;
                }
            }
        } else {
#ifdef ENABLE_SCRIPTING
            if (scripter->last_breakpoint_hit(to_run)) {
                // About to run this thread, so reset the hit
                script_hits_the_feels = true;
                should_step = true;
            }
#endif

            if (conf_->stepping && !should_step) {
                should_step = true;
            }
        }

        if (to_run != nullptr) {
            if (!should_step) {
                cpu->run(to_run->get_execution_budget());
            } else {
                cpu->step();

#ifdef ENABLE_SCRIPTING
                if (script_hits_the_feels)
                    scripter->reset_breakpoint_hit(cpu.get(), to_run);
#endif
            }

            const auto executed = cpu->get_num_instruction_executed();

#ifdef __vita__
            vita_instructions += executed;
            vita_debug_add_instructions(executed);
#endif
            to_run->add_ticks(executed);
        }

        if (!kern_->should_terminate()) {
            kern_->reschedule();

#ifdef __vita__
            if (!to_run && !kern_->crr_thread()) {
                sceKernelDelayThread(1000);
            }
#endif
        } else {
            exit = true;
            return 0;
        }

        return 1;
    }

    package::installation_result system_impl::install_package(host_path path, drive_number drv) {
        return packages_->install_package(eka2l1::host_path{path}, drv);
    }

    bool system_impl::load_rom(const host_path &path) {
        symfile f = eka2l1::physical_file_proxy(path, READ_MODE | BIN_MODE);

        if (!f || !f->valid()) {
            LOG_ERROR(SYSTEM, "ROM file not present: {}", path);
            return false;
        }

        eka2l1::ro_file_stream rom_fstream(f.get());
        std::optional<loader::rom> romf_res = loader::load_rom(reinterpret_cast<common::ro_stream *>(
            &rom_fstream));

        if (!romf_res) {
            return false;
        }

        rom_fstream.seek(0, common::seek_where::beg);

        romf_ = std::move(*romf_res);

        if (!rom_fs_id_.has_value()) {
            auto current_device = dvcmngr_->get_current();

            if (!current_device) {
                return false;
            }

            file_system_inst rom_fs = create_rom_filesystem(&romf_, mem_.get(),
                get_symbian_version_use(), current_device->firmware_code);

            rom_fs_id_ = io_->add_filesystem(rom_fs);
        }

        vita_rom_trace("Calling kernel map_rom");
        bool res1 = kern_->map_rom(romf_.header.rom_base, path);
        vita_rom_trace("Kernel map_rom returned");

        if (!res1) {
            return false;
        }

        return true;
    }

    void system_impl::mount(drive_number drv, const drive_media media, host_path path,
        const std::uint32_t attrib) {
        io_->mount_physical_path(drv, media, attrib, eka2l1::host_path{path});
    }

    static constexpr drive_number DEVICE_DRIVES[] = { drive_c, drive_d, drive_e };

    static std::size_t device_drive_slot(const drive_number drv) {
        return static_cast<std::size_t>(drv - drive_c);
    }

    host_path system_impl::get_device_drive_path(const drive_number drv) {
        device *dvc = dvcmngr_->get_current();
        if (!dvc || (drv < drive_c) || (drv > drive_e)) {
            return {};
        }

        return add_path(conf_->storage, device_drive_folder(dvc->firmware_code, dvc->isolated_drives, drv));
    }

    bool system_impl::mount_device_drive(const drive_number drv) {
        const host_path path(get_device_drive_path(drv));
        if (path.empty()) {
            return false;
        }

        common::create_directories(eka2l1::host_path{path});

        device_drive_mount &mounted = device_drive_mounts_[device_drive_slot(drv)];
        mounted = {};

        io_->unmount(drv);

        const std::uint32_t attrib = (drv == drive_e) ? io_attrib_removeable : io_attrib_internal;
        if (!io_->mount_physical_path(drv, drive_media::physical, attrib, eka2l1::host_path{path})) {
            return false;
        }

        if (std::optional<drive> entry = io_->get_drive_entry(drv)) {
            mounted.folder = path;
            mounted.real_path = entry->real_path;
        }

        return true;
    }

    void system_impl::mount_device_drives() {
        for (const drive_number drv : DEVICE_DRIVES) {
            mount_device_drive(drv);
        }
    }

    bool system_impl::remount_device_drives() {
        vita_rom_trace("Remounting device drives");
        bool remounted = false;

        for (const drive_number drv : DEVICE_DRIVES) {
            device_drive_mount &mounted = device_drive_mounts_[device_drive_slot(drv)];
            if (mounted.real_path.empty()) {
                continue;
            }

            std::optional<drive> entry = io_->get_drive_entry(drv);
            if (!entry || (entry->real_path != mounted.real_path)) {
                // Replaced by something the frontend mounted itself; that stays.
                mounted = {};
                continue;
            }

            const host_path wanted_path(get_device_drive_path(drv));
            if (wanted_path.empty() || (wanted_path == mounted.folder)) {
                continue;
            }

            remounted |= mount_device_drive(drv);
        }

        vita_rom_trace("Device drive remount finished");
        return remounted;
    }

    // Match complete path components, stripping any wrapper above the card's root marker.
    static bool find_archive_root_by_marker(const std::vector<common::archive_entry_info> &entries,
        const std::string &marker, std::string &prefix_out) {
        bool found = false;

        for (const common::archive_entry_info &entry : entries) {
            const std::string lowered = common::lowercase_string(entry.path);

            for (std::size_t pos = lowered.find(marker); pos != std::string::npos;
                pos = lowered.find(marker, pos + 1)) {
                if ((pos != 0) && (lowered[pos - 1] != '/')) {
                    continue;
                }

                if (!found || (pos < prefix_out.size())) {
                    prefix_out = entry.path.substr(0, pos);
                    found = true;
                }
                break;
            }
        }

        return found;
    }

    zip_mount_error system_impl::mount_game_zip(drive_number drv, const drive_media media, const host_path &zip_path, const std::uint32_t base_attrib, progress_changed_callback progress_cb, cancel_requested_callback cancel_cb) {
        std::vector<common::archive_entry_info> entries;

        if (!common::list_archive(zip_path, entries)) {
            return zip_mount_error_not_zip;
        }

        std::string card_prefix;

        if (!find_archive_root_by_marker(entries, "system/", card_prefix)) {
            return zip_mount_error_no_system_folder;
        }

        host_path current_dir;
        common::get_current_directory(current_dir);

        const host_path cache_root = cache_root_.empty()
            ? current_dir.join("cache/")
            : cache_root_;
        const host_path temp_folder(eka2l1::add_path(cache_root, "temp/"));

        common::delete_folder(temp_folder);
        common::create_directories(temp_folder);

        const bool unpacked = common::extract_archive(zip_path,
            [&](const common::archive_entry_info &entry) -> host_path {
                if (entry.path.compare(0, card_prefix.size(), card_prefix) != 0) {
                    return {};
                }
                const std::string relative = entry.path.substr(card_prefix.size());
                return relative.empty() ? host_path() : eka2l1::add_path(temp_folder, relative);
            },
            progress_cb, cancel_cb);

        if (!unpacked) {
            common::delete_folder(temp_folder);
            return zip_mount_error_corrupt;
        }

        mount(drv, media, temp_folder, base_attrib | io_attrib_removeable);

        return zip_mount_error_none;
    }

    // Some card dumps carry a stub in the `_1` folder rather than a build, so which one runs is decided
    // on whether its image parses at all.
    static bool ngage_app_image_loadable(const host_path &system_apps_folder_path,
        const host_path &app_folder_name) {
        const host_path app_folder = eka2l1::add_path(system_apps_folder_path,
            app_folder_name + eka2l1::get_separator());

        host_path app_file = eka2l1::add_path(app_folder, app_folder_name + ".app");

        if (!common::exists(app_file)) {
            const host_path real_name = common::find_case_sensitive_file_name(app_folder,
                guest_path::from_utf8((app_folder_name + ".app").utf8()), common::FILE_REGULAR);

            if (real_name.empty()) {
                return false;
            }

            app_file = eka2l1::add_path(app_folder, real_name);
        }

        common::ro_std_file_stream app_stream(app_file, true);

        if (!app_stream.valid()) {
            return false;
        }

        return loader::parse_e32img(reinterpret_cast<common::ro_stream *>(&app_stream)).has_value();
    }

    ngage_game_card_install_error system_impl::find_singular_ngage_game(const host_path &system_apps_folder_path, apa_app_registry &result, ngage_game_card_layout *layout_out) {
        std::unique_ptr<common::dir_iterator> apps_folder_ite = common::make_directory_iterator(system_apps_folder_path, "");
        apps_folder_ite->detail = true;

        host_path specific_app;
        host_path specific_app_2;

        if (apps_folder_ite->is_valid()) {
            common::dir_entry app_folder_entry;
            while (apps_folder_ite->next_entry(app_folder_entry) == 0) {
                if (app_folder_entry.type == common::FILE_DIRECTORY) {
                    if ((app_folder_entry.name == ".") || (app_folder_entry.name == "..") ||
                        // Blacklist
                        (common::compare_ignore_case(app_folder_entry.name.c_str(), "Browser") == 0)) {
                        continue;
                    }
                    if (!specific_app.empty()) {
                        if (specific_app_2.empty()) {
                            specific_app_2 = host_path(app_folder_entry.name);
                        } else {
                            return ngage_game_card_more_than_one_data_folder;
                        }
                    } else {
                        specific_app = host_path(app_folder_entry.name);
                    }
                }
            }

            if (specific_app.empty()) {
                return ngage_game_card_no_game_data_folder;
            }
        } else {
            return ngage_game_card_no_game_data_folder;
        }

        // Two folders are only ever the `<code>` and `<code>_1` builds of one title.
        host_path base_app = specific_app;

        if (!specific_app_2.empty()) {
            const bool app1_ends_with1 = std_string_ends_with(specific_app.utf8(), "_1");
            const bool app2_ends_with1 = std_string_ends_with(specific_app_2.utf8(), "_1");

            if (app1_ends_with1 == app2_ends_with1) {
                return ngage_game_card_more_than_one_data_folder;
            }

            const host_path alternate_app = app1_ends_with1 ? specific_app : specific_app_2;
            base_app = app1_ends_with1 ? specific_app_2 : specific_app;

            if (ngage_app_image_loadable(system_apps_folder_path, alternate_app)) {
                specific_app = alternate_app;
                specific_app_2 = base_app;
            } else {
                LOG_WARN(SYSTEM, "{} is not a loadable image, running the {} build instead", alternate_app,
                    base_app);

                specific_app = base_app;
                specific_app_2 = alternate_app;
            }
        }

        const host_path app_folder(eka2l1::add_path(system_apps_folder_path, specific_app + eka2l1::get_separator()));
        host_path aif_file = eka2l1::add_path(app_folder, specific_app + ".aif");
        if (!common::exists(aif_file)) {
            // Game-card dumps vary the registration file's extension casing (Call of
            // Duty ships "6R48.AIF"), so on case-sensitive storage resolve the real
            // name before declaring the registration missing.
            const host_path real_aif_name = common::find_case_sensitive_file_name(
                app_folder, guest_path::from_utf8((specific_app + ".aif").utf8()), common::FILE_REGULAR);
            if (real_aif_name.empty()) {
                return ngage_game_card_no_game_registeration_info;
            }
            aif_file = eka2l1::add_path(app_folder, real_aif_name);
        }

        common::ro_std_file_stream aif_file_stream(aif_file, true);

        if (!eka2l1::read_registeration_info_aif(reinterpret_cast<common::ro_stream*>(&aif_file_stream), result,
                                            drive_e, get_system_language())) {
            return ngage_game_card_registeration_corrupted;
        }

        if (layout_out) {
            layout_out->app_folder_to_run = specific_app;
            layout_out->app_folder_to_unregister = specific_app_2;
            layout_out->app_folder_for_libs = base_app;
        }

        return ngage_game_card_install_success;
    }

    bool system_impl::get_ngage_game_info_mounted(apa_app_registry &result) {
        std::optional<host_path> path_apps = io_->get_raw_path(eka2l1::guest_path{u"E:\\system\\apps\\"});
        if (!path_apps.has_value()) {
            return false;
        }

        ngage_game_card_layout layout;
        if (find_singular_ngage_game(path_apps.value(), result, &layout)
            != ngage_game_card_install_success) {
            return false;
        }

        const host_path &run_folder = layout.app_folder_to_run;

        result.mandatory_info.app_path = eka2l1::add_path(u"E:\\system\\apps\\", common::utf8_to_ucs2(eka2l1::add_path(run_folder, run_folder + ".app", true)), true);
        return true;
    }

    // Unpacking is measured in bytes and installing in files, so progress needs a scale of its own.
    static constexpr std::size_t NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL = 1000;

    ngage_game_card_install_error system_impl::install_ngage_game_card_archive(const host_path &archive_path,
        std::function<void(std::string)> game_name_found_cb, progress_changed_callback progress_cb) {
        std::vector<common::archive_entry_info> entries;

        if (!common::list_archive(archive_path, entries)) {
            LOG_ERROR(SYSTEM, "Unable to read the N-Gage game card archive {}", archive_path);
            return ngage_game_card_general_error;
        }

        std::string card_prefix;

        if (!find_archive_root_by_marker(entries, "system/apps/", card_prefix)) {
            return ngage_game_card_no_game_data_folder;
        }

        host_path current_dir;
        common::get_current_directory(current_dir);

        const host_path cache_root = cache_root_.empty()
            ? current_dir.join("cache/")
            : cache_root_;
        const host_path staging(eka2l1::add_path(cache_root, "ngagecard/"));

        common::delete_folder(staging);

        std::vector<host_path> destinations(entries.size());

        for (std::size_t i = 0; i < entries.size(); i++) {
            if (entries[i].path.compare(0, card_prefix.size(), card_prefix) != 0) {
                continue;
            }

            const std::string relative = entries[i].path.substr(card_prefix.size());

            if (!relative.empty()) {
                destinations[i] = eka2l1::add_path(staging, relative);
            }
        }

        progress_changed_callback extract_progress_cb = nullptr;
        progress_changed_callback install_progress_cb = nullptr;

        if (progress_cb) {
            extract_progress_cb = [progress_cb](const std::size_t done, const std::size_t total) {
                if (total) {
                    progress_cb(done * NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL / 2 / total,
                        NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL);
                }
            };

            install_progress_cb = [progress_cb](const std::size_t done, const std::size_t total) {
                if (total) {
                    progress_cb(NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL / 2
                            + done * NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL / 2 / total,
                        NGAGE_CARD_ARCHIVE_PROGRESS_TOTAL);
                }
            };
        }

        // extract_archive walks the container once, in the order list_archive reported it.
        std::size_t next_index = 0;

        const bool extracted = common::extract_archive(archive_path,
            [&](const common::archive_entry_info &) -> host_path {
                const std::size_t index = next_index++;
                return (index < destinations.size()) ? destinations[index] : host_path();
            },
            extract_progress_cb, nullptr);

        if (!extracted) {
            LOG_ERROR(SYSTEM, "Unable to unpack the N-Gage game card archive {}", archive_path);
            common::delete_folder(staging);

            return ngage_game_card_general_error;
        }

        const ngage_game_card_install_error result = install_ngage_game_card(staging, game_name_found_cb,
            install_progress_cb);

        common::delete_folder(staging);

        return result;
    }

    ngage_game_card_install_error system_impl::install_ngage_game_card(const host_path &card_path, std::function<void(std::string)> game_name_found_cb, progress_changed_callback progress_cb) {
        // An archive is unpacked first, so everything below only ever sees a real directory tree.
        if (!common::is_dir(card_path)) {
            return install_ngage_game_card_archive(card_path, game_name_found_cb, progress_cb);
        }

        host_path system_folder_path(eka2l1::add_path(card_path, "\\system\\"));
        if (!common::exists(system_folder_path)) {
            if (common::is_platform_case_sensitive()) {
                host_path system_real_name = common::find_case_sensitive_file_name(eka2l1::host_path{card_path + "\\"}, guest_path(u"system"), common::FILE_DIRECTORY);
                if (system_real_name.empty()) {
                    return ngage_game_card_no_game_data_folder;
                }
                system_folder_path = eka2l1::add_path(card_path, system_real_name + "\\");
            } else {
                return ngage_game_card_no_game_data_folder;
            }
        }
        host_path system_apps_folder_path(eka2l1::add_path(system_folder_path, "\\apps\\"));
        if (!common::exists(system_apps_folder_path)) {
            if (common::is_platform_case_sensitive()) {
                host_path apps_real_name = common::find_case_sensitive_file_name(eka2l1::host_path{system_folder_path + "\\"}, guest_path(u"apps"), common::FILE_DIRECTORY);
                if (apps_real_name.empty()) {
                    return ngage_game_card_no_game_data_folder;
                }
                system_apps_folder_path = eka2l1::add_path(system_folder_path, apps_real_name + "\\");
            } else {
                return ngage_game_card_no_game_data_folder;
            }
        }

        ngage_game_card_layout layout;

        apa_app_registry app_reg_temp;
        ngage_game_card_install_error err_find = find_singular_ngage_game(system_apps_folder_path, app_reg_temp, &layout);
        if (err_find != ngage_game_card_install_success) {
            return err_find;
        }

        if (game_name_found_cb) {
            game_name_found_cb(common::ucs2_to_utf8(app_reg_temp.mandatory_info.long_caption.to_std_string(nullptr)));
        }

        host_path drive_e_path;
        if (auto drive_entry = io_->get_drive_entry(drive_e)) {
            drive_e_path = drive_entry->real_path;
        } else {
            return ngage_game_card_general_error;
        }

        host_path current_dir;
        common::get_current_directory(current_dir);

        host_path drive_e_path_root(eka2l1::absolute_path(drive_e_path, current_dir));
        drive_e_path = drive_e_path_root.resolve_guest(eka2l1::guest_path::from_utf8("system"))
            + eka2l1::get_separator();

        if (!common::exists(drive_e_path)) {
            common::create_directories(drive_e_path);
        }

        // Copy system folder (override lib folder copy). We don't copy other file or folder
        auto apps_folder_ite = common::make_directory_iterator(system_folder_path, "");
        apps_folder_ite->detail = true;

        common::dir_entry system_subitem_entry;

        host_path explicit_lib_copy;
        host_path explicit_program_copy;

        std::uint32_t total_percentage = 100;

        while (apps_folder_ite->next_entry(system_subitem_entry) == 0) {
            if ((system_subitem_entry.name == ".") || (system_subitem_entry.name == "..")) {
                continue;
            }
            if (system_subitem_entry.type == common::FILE_DIRECTORY) {
                if (common::compare_ignore_case(system_subitem_entry.name.c_str(), "libs") == 0) {
                    explicit_lib_copy = system_subitem_entry.name;
                    total_percentage = 200;
                } else if (common::compare_ignore_case(system_subitem_entry.name.c_str(), "programs") == 0) {
                    explicit_program_copy = system_subitem_entry.name;
                    total_percentage = 200;
                }
            }

            if (!explicit_lib_copy.empty() && !explicit_program_copy.empty()) {
                break;
            }
        }

        std::uint32_t copied_count = 0;

        const bool copied = common::copy_guest_tree(
            card_path, drive_e_path_root,
            0,
            [&](const std::size_t copied, const std::size_t total) {
                if (progress_cb)
                    progress_cb(copied * 100 / total, total_percentage);
            });
        if (!copied) {
            LOG_ERROR(SYSTEM, "Failed to copy N-Gage card content from {} to {}", card_path, drive_e_path_root);
            return ngage_game_card_general_error;
        }

        // Both builds carry the same app UID, so only one of them may stay registered.
        if (!layout.app_folder_to_unregister.empty()) {
            const host_path &drop = layout.app_folder_to_unregister;
            const host_path real_aif_remove = drive_e_path.resolve_guest(eka2l1::guest_path::from_utf8(host_path("\\apps\\").join(drop.join(drop + ".aif")).utf8()));
            common::remove(real_aif_remove);
        }

        if (progress_cb)
            progress_cb(100, total_percentage);

        if (!explicit_lib_copy.empty() || !explicit_program_copy.empty()) {
            std::uint32_t percentage_per_explicit_copy = (!explicit_lib_copy.empty() && !explicit_program_copy.empty()) ? 50 : 100;
            std::uint32_t current_perct = 100;

            const host_path app_folder_dest = drive_e_path.resolve_guest(eka2l1::guest_path::from_utf8(host_path("apps\\").join(layout.app_folder_for_libs).utf8())) + eka2l1::get_separator();

            if (!explicit_lib_copy.empty()) {
                common::copy_guest_tree(eka2l1::host_path{eka2l1::add_path(system_folder_path, explicit_lib_copy + "\\")}, app_folder_dest,
                                    0, [&](const std::size_t copied, const std::size_t total) {
                    if (progress_cb)
                        progress_cb(current_perct + (copied * percentage_per_explicit_copy / total), total_percentage);
                });

                current_perct += percentage_per_explicit_copy;
            }

            if (!explicit_program_copy.empty()) {
                common::copy_guest_tree(eka2l1::host_path{eka2l1::add_path(system_folder_path, explicit_program_copy + "\\")}, app_folder_dest,
                                    0, [&](const std::size_t copied, const std::size_t total) {
                    if (progress_cb)
                        progress_cb(current_perct + (copied * percentage_per_explicit_copy / total), total_percentage);
                });

                current_perct += percentage_per_explicit_copy;
            }
        }

        if (progress_cb)
            progress_cb(total_percentage, total_percentage);

        return ngage_game_card_install_success;
    }

    void system_impl::initialize_user_parties() {
        // The dispatcher is created by setup_outsider(), which set_device() only
        // reaches once the ROM has loaded. Without a device -- a fresh install,
        // or a configured device whose ROM is missing -- there is nothing to
        // initialise, and register_functions() would call through a null
        // dispatcher. Every frontend calls this unconditionally.
        if (!dispatcher_) {
            LOG_ERROR(SYSTEM, "No device has been set up, skipping user-side initialisation");
            return;
        }

        vita_rom_trace("[BOOT] Before adapt_svcs_to_rom");
        get_lib_manager()->adapt_svcs_to_rom();
        vita_rom_trace("[BOOT] Returned adapt_svcs_to_rom");
        vita_rom_trace("[BOOT] Before load_patch_libraries");
        get_lib_manager()->load_patch_libraries(eka2l1::host_path{runtime_resource_path(eka2l1::host_path{PATCH_FOLDER_PATH})});
        vita_rom_trace("[BOOT] Returned load_patch_libraries");
        vita_rom_trace("[BOOT] Before register_functions");
        dispatch::libraries::register_functions(kern_.get(), dispatcher_.get());
        vita_rom_trace("[BOOT] Returned register_functions");

        vita_rom_trace("[BOOT] Before init_services_post_bootup");
        service::init_services_post_bootup(parent_);
        vita_rom_trace("[BOOT] Returned init_services_post_bootup");

#ifdef ENABLE_SCRIPTING
        scripting_->import_all_modules();
#endif

        // Start the bootload
        vita_rom_trace("[BOOT] Before start_bootload");
        kern_->start_bootload();
        vita_rom_trace("[BOOT] Returned start_bootload");
    }

    void system_impl::request_exit() {
        cpu->stop();
        exit = true;
    }

    bool system_impl::reset(const bool lock_sys, const std::int32_t index) {
        if (lock_sys) {
            start_access();
        }

        const bool no_device = (index >= 0) ? (static_cast<std::size_t>(index) >= dvcmngr_->total()) : !dvcmngr_->get_current();
        if (no_device) {
            if (lock_sys) {
                end_access();
            }

            return false;
        }

        exit = false;

#ifdef ENABLE_SCRIPTING
        if (scripting_) {
            scripting_.reset();
        }
#endif

        // Unregister HLE stuffs
        kern_->unregister_ldd_factory_request_callback(ldd_request_load_callback_handle_);
        kern_->unregister_breakpoint_hit_callback(gdb_stub_breakpoint_callback_handle_);

        drop_states(true);

        if (dispatcher_) {
            dispatcher_->shutdown(gdriver);
        }

        if (cpu) {
            cpu->clear_instruction_cache();
        }

        if (kern_) {
            kern_->reset();
        }

        if (timing_) {
            timing_->reset();

            if (pause_requested) {
                timing_->set_paused(true);
            }
        }

        hals_.clear();

        if (index >= 0) {
            if (!dvcmngr_->set_current(static_cast<std::uint8_t>(index))) {
                if (lock_sys)
                    end_access();

                return false;
            }
        }

        device *dvc = dvcmngr_->get_current();

        const bool lang_not_found_in_device = (std::find(dvc->languages.begin(), dvc->languages.end(), conf_->language) == dvc->languages.end());
        const bool lang_undetermined = (conf_->language == -1);

        if (lang_undetermined || lang_not_found_in_device) {
            conf_->language = dvc->default_language_code;
            conf_->serialize(false);
        }

        io_->set_product_code(dvc->firmware_code);
        set_symbian_version_use(dvc->ver);

        cpu->clear_instruction_cache();

        // Load ROM
        const host_path rom_path(add_path(conf_->storage, add_path(preset::ROM_FOLDER_PATH, add_path(common::lowercase_string(dvc->firmware_code), preset::ROM_FILENAME))));

        if (!load_rom(rom_path)) {
            if (lock_sys) {
                end_access();
            }

            return false;
        }

#ifdef ENABLE_SCRIPTING
        scripting_ = std::make_unique<manager::scripts>(parent_);
#endif

        if (gdriver) {
            gdriver->set_upscale_shader("");
        }

        const bool drives_remounted = remount_device_drives();

        // Setup outsiders
        vita_rom_trace("Before setup_outsider");
        setup_outsider();
        vita_rom_trace("setup_outsider OK");

        // The package registry lives on drive C, so a device with drives of its own
        // brings a different set of installed packages along.
        if (drives_remounted) {
            packages_->load_registries();
        }

        invoke_system_reset_callbacks();

        if (lock_sys) {
            end_access();
        }

        return true;
    }

    void system_impl::add_new_hal(uint32_t hal_category, hal_instance &hal_com) {
        hals_.emplace(hal_category, std::move(hal_com));
    }

    epoc::hal *system_impl::get_hal(uint32_t category) {
        return hals_[category].get();
    }

    system::system(system_create_components &comp)
        : impl(new system_impl(this, comp)) {
    }

    system::~system() {
        delete impl;
    }

    config::state *system::get_config() {
        return impl->get_config();
    }

    device_manager *system::get_device_manager() {
        return impl->get_device_manager();
    }

    manager::packages *system::get_packages() {
        return impl->get_packages();
    }

    manager::scripts *system::get_scripts() {
        return impl->get_scripts();
    }

    void system::set_config(config::state *conf) {
        impl->set_config(conf);
    }

    void system::set_graphics_driver(drivers::graphics_driver *graphics_driver) {
        return impl->set_graphics_driver(graphics_driver);
    }

    void system::set_audio_driver(drivers::audio_driver *adriver) {
        return impl->set_audio_driver(adriver);
    }

    void system::set_sensor_driver(drivers::sensor_driver *ssdriver) {
        return impl->set_sensor_driver(ssdriver);
    }

    void system::set_debugger(debugger_base *new_debugger) {
        return impl->set_debugger(new_debugger);
    }

    bool system::set_device(const std::uint8_t idx) {
        return impl->set_device(idx);
    }

    void system::set_symbian_version_use(const epocver ever) {
        return impl->set_symbian_version_use(ever);
    }

    void system::set_cpu_executor_type(const arm_emulator_type type) {
        return impl->set_cpu_executor_type(type);
    }

    const arm_emulator_type system::get_cpu_executor_type() const {
        return impl->get_cpu_executor_type();
    }

    loader::rom *system::get_rom_info() {
        return impl->get_rom_info();
    }

    epocver system::get_symbian_version_use() const {
        return impl->get_symbian_version_use();
    }

    void system::prepare_reschedule() {
        return impl->prepare_reschedule();
    }

    void system::startup() {
        return impl->startup();
    }

    bool system::load(const guest_path &path, const std::u16string &cmd_arg) {
        return impl->load(path, cmd_arg);
    }

    int system::loop() {
        return impl->loop();
    }

    bool system::pause() {
        return impl->pause();
    }

    bool system::unpause() {
        return impl->unpause();
    }

    kernel::snapshot_error system::save_state() {
        return impl->save_state();
    }

    kernel::snapshot_error system::load_state(const std::uint64_t id) {
        return impl->load_state(id);
    }

    std::vector<system::state_info> system::list_states() const {
        return impl->list_states();
    }

    void system::set_state_capacity(const std::size_t capacity) {
        impl->set_state_capacity(capacity);
    }

    memory_system *system::get_memory_system() {
        return impl->get_memory_system();
    }

    kernel_system *system::get_kernel_system() {
        return impl->get_kernel_system();
    }

    hle::lib_manager *system::get_lib_manager() {
        return impl->get_lib_manager();
    }

    io_system *system::get_io_system() {
        return impl->get_io_system();
    }

    ntimer *system::get_ntimer() {
        return impl->get_ntimer();
    }

    disasm *system::get_disasm() {
        return impl->get_disasm();
    }

    gdbstub *system::get_gdb_stub() {
        return impl->get_gdb_stub();
    }

    drivers::graphics_driver *system::get_graphics_driver() {
        return impl->get_graphic_driver();
    }

    drivers::audio_driver *system::get_audio_driver() {
        return impl->get_audio_driver();
    }

    drivers::sensor_driver *system::get_sensor_driver() {
        return impl->get_sensor_driver();
    }

    arm::core *system::get_cpu() {
        return impl->get_cpu();
    }

    dispatch::dispatcher *system::get_dispatcher() {
        return impl->get_dispatcher();
    }

    j2me::app_list *system::get_j2me_applist() {
        return impl->get_j2me_applist();
    }

    void system::mount(drive_number drv, const drive_media media, host_path path,
        const std::uint32_t attrib) {
        return impl->mount(drv, media, path, attrib);
    }

    void system::mount_device_drives() {
        impl->mount_device_drives();
    }

    bool system::mount_device_drive(const drive_number drv) {
        return impl->mount_device_drive(drv);
    }

    host_path system::get_device_drive_path(const drive_number drv) {
        return impl->get_device_drive_path(drv);
    }

    zip_mount_error system::mount_game_zip(drive_number drv, const drive_media media, const host_path &zip_path, const std::uint32_t base_attrib, progress_changed_callback progress_cb, cancel_requested_callback cancel_cb) {
        return impl->mount_game_zip(drv, media, zip_path, base_attrib, progress_cb, cancel_cb);
    }

    ngage_game_card_install_error system::install_ngage_game_card(const host_path &card_path, std::function<void(std::string)> game_name_found_cb, progress_changed_callback progress_cb) {
        return impl->install_ngage_game_card(card_path, game_name_found_cb, progress_cb);
    }

    bool system::reset() {
        return impl->reset(true);
    }

    int system::install_package(host_path path, drive_number drv) {
        return static_cast<int>(impl->install_package(eka2l1::host_path{path}, drv));
    }

    void system::request_exit() {
        return impl->request_exit();
    }

    bool system::should_exit() const {
        return impl->should_exit();
    }

    void system::add_new_hal(uint32_t hal_category, hal_instance &hal_com) {
        return impl->add_new_hal(hal_category, hal_com);
    }

    epoc::hal *system::get_hal(uint32_t category) {
        return impl->get_hal(category);
    }

    void system::do_state(common::chunkyseri &seri) {
        return impl->do_state(seri);
    }

    const language system::get_system_language() const {
        return impl->get_system_language();
    }

    void system::set_system_language(const language new_lang) {
        impl->set_system_language(new_lang);
    }

    void system::validate_current_device() {
        impl->validate_current_device();
    }

    std::size_t system::add_system_reset_callback(system_reset_callback_type cb) {
        return impl->add_system_reset_callback(cb);
    }

    bool system::remove_system_reset_callback(const std::size_t h) {
        return impl->remove_system_reset_callback(h);
    }

    bool system::rescan_devices(const drive_number romdrv) {
        return impl->rescan_devices(romdrv);
    }

    void system::initialize_user_parties() {
        impl->initialize_user_parties();
    }

    bool system::get_ngage_game_info_mounted(apa_app_registry &result) {
        return impl->get_ngage_game_info_mounted(result);
    }

    bool system::is_s80_device_active() {
        return impl->is_s80_device_active();
    }

    bool system::is_uiq_2_device_active() {
        return (impl->get_symbian_version_use() == epocver::epoc70)
            && impl->get_io_system()->exist(eka2l1::guest_path{u"Z:\\System\\Libs\\qikctl.dll"});
    }

    bool system::is_uiq_3_device_active() {
        return (impl->get_symbian_version_use() == epocver::epoc91)
            && impl->get_io_system()->exist(eka2l1::guest_path{u"Z:\\sys\\bin\\qikctl.dll"});
    }

    drive_number system::get_default_install_drive() {
        // Series 80 and UIQ 3 phones mount their memory card as D:.
        return (is_s80_device_active() || is_uiq_3_device_active()) ? drive_d : drive_e;
    }
}
