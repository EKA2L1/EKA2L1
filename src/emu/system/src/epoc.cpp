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
#include <chrono>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <disasm/disasm.h>
#include <drivers/itc.h>
#include <gdbstub/gdbstub.h>

#include <kernel/kernel.h>
#include <kernel/process.h>
#include <kernel/property.h>
#include <kernel/server.h>
#include <kernel/thread.h>
#include <mem/mem.h>
#include <mem/ptr.h>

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
#include <utils/dll.h>
#include <utils/err.h>
#include <utils/reqsts.h>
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

        // Exploration-only state (config::state::boot_startup_sequence). Set back to false on
        // every device reset so a switch to another device explores again.
        bool boot_sequence_attempted_ = false;
        std::uint64_t boot_sequence_last_heartbeat_ = 0;

        // Native S60 phone-shell boot. The ROM components are staged instead of
        // starting the broken startup adaptation chain all at once.
        bool phone_boot_active_ = false;
        std::size_t phone_boot_component_index_ = 0;
        std::chrono::steady_clock::time_point phone_boot_next_component_;
        std::chrono::steady_clock::time_point phone_boot_plan_ready_;
        bool phone_boot_plan_ready_set_ = false;
        bool phone_visible_regions_forced_ = false;
        bool phone_starter_handshake_released_ = false;
        bool phone_startup_handoff_done_ = false;
        bool phone_splash_dismissed_ = false;
        bool phone_icons_prewarmed_ = false;
        std::chrono::steady_clock::time_point phone_startup_handoff_next_;
        std::chrono::steady_clock::time_point phone_native_ipc_next_;
        std::chrono::steady_clock::time_point phone_oom_park_next_;
        kernel::process *phone_boot_parent_ = nullptr;
        std::set<std::uint32_t> phone_native_ipc_deferred_;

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
            service::init_services(parent_);

            // Try to set system language
            set_system_language(static_cast<language>(conf_->language));
            epoc::init_hal(parent_);

            // Initialize HLE finally
            dispatcher_ = std::make_unique<dispatch::dispatcher>(kern_.get(), timing_.get());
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
            paused = false;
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
        void bootstrap_guest_databases();
        void maybe_start_boot_sequence();
        void start_phone_boot();
        void service_phone_boot();
        void advance_phone_boot_plan();
        void release_stuck_phone_starter_handshake();
        void bridge_phone_native_ipc();
        int finish_phone_startup();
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
#if EKA2L1_ARCH(ARM)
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

        if (timing_)
            timing_->set_paused(true);

        return true;
    }

    bool system_impl::unpause() {
        paused = false;

        const std::lock_guard<std::mutex> guard(mut);

        if (timing_)
            timing_->set_paused(false);

        return true;
    }

    int system_impl::loop() {
        const std::lock_guard<std::mutex> guard(mut);

        if (paused) {
            return 1;
        }

        // The exploration entry is started from the first loop iteration: by then every frontend
        // has mounted Z: (the ROM) and the device drives, so the boot executable can be resolved.
        if (!boot_sequence_attempted_) {
            boot_sequence_attempted_ = true;
            maybe_start_boot_sequence();
        }

        service_phone_boot();

        // Exploration-only heartbeat: says whether the OS thread is still running the guest or
        // stuck inside a host call. Silence from this line means the loop itself stopped, which is
        // a different blocker from "the guest spins without issuing any service call".
        if (conf_->boot_startup_sequence && !conf_->native_phone_boot) {
            const std::uint64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();

            if (now_ms - boot_sequence_last_heartbeat_ >= 5000) {
                boot_sequence_last_heartbeat_ = now_ms;

                kernel::thread *crr = kern_->crr_thread();
                kernel::process *crr_pr = crr ? crr->owning_process() : nullptr;

                LOG_ERROR(SYSTEM, "[BOOTEXP] heartbeat current_thread={} current_process={}",
                    crr ? crr->name() : "none", crr_pr ? crr_pr->name() : "none");
            }
        }

        if (dispatcher_) {
            // Objects orphaned by a dead process are destroyed here, where no kernel lock is
            // held: an audio teardown waits out the render callback, which needs that lock.
            dispatcher_->flush_pending_teardown();
        }

        bool should_step = false;
        bool script_hits_the_feels = false;

        kernel::thread *to_run = kern_->crr_thread();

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

            to_run->add_ticks(cpu->get_num_instruction_executed());
        }

        if (!kern_->should_terminate()) {
            kern_->reschedule();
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

        bool res1 = kern_->map_rom(romf_.header.rom_base, path);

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

    // The private stores that a factory device ships on C:. They are staged with the other
    // runtime resources ("resources/..."), which every frontend exposes to the working
    // directory: desktop copies them at build time, Android unpacks its assets there, and iOS
    // points runtime_resource_path() into the app bundle.
    static constexpr const char *BOOTSTRAP_DATABASE_FOLDER = "resources/bootstrap/";

    void system_impl::bootstrap_guest_databases() {
        static const struct {
            const char *template_name;
            const char16_t *guest_path;
        } databases[] = {
            { "contacts.cdb", u"C:\\private\\10003a73\\contacts.cdb" },
            { "Calendar", u"C:\\private\\10003a5b\\Calendar" }
        };

        for (const auto &db : databases) {
            // Never touch a store that is already there: it holds the user's own data.
            if (io_->exist(guest_path{db.guest_path})) {
                continue;
            }

            const host_path template_path = eka2l1::runtime_resource_path(host_path(std::string(BOOTSTRAP_DATABASE_FOLDER) + db.template_name));
            std::ifstream template_file(template_path.utf8(), std::ios::binary);

            if (!template_file) {
                LOG_WARN(SYSTEM, "Guest database template is missing, cannot preinstall {} (looked in {})",
                    common::ucs2_to_utf8(db.guest_path), template_path);
                continue;
            }

            const std::vector<char> content((std::istreambuf_iterator<char>(template_file)),
                std::istreambuf_iterator<char>());

            if (content.empty()) {
                LOG_WARN(SYSTEM, "Guest database template {} is empty", template_path);
                continue;
            }

            io_->create_directories(eka2l1::file_directory(guest_path{db.guest_path}));

            symfile destination = io_->open_file(guest_path{db.guest_path}, WRITE_MODE | BIN_MODE);
            if (!destination) {
                LOG_ERROR(SYSTEM, "Unable to preinstall guest database {}", common::ucs2_to_utf8(db.guest_path));
                continue;
            }

            destination->write_file(content.data(), static_cast<std::uint32_t>(content.size()), 1);
            destination->close();

            LOG_INFO(SYSTEM, "Preinstalled guest database {} from {} ({} bytes)",
                common::ucs2_to_utf8(db.guest_path), template_path, content.size());
        }
    }

    namespace {
        static bool start_phone_boot_component(eka2l1::kernel_system *kern, const std::u16string &path,
            eka2l1::kernel::process *parent) {
            if (eka2l1::filename(path, true) == u"telephonyaudioroutingserver.dll") {
                // This ROM service is a DLL-hosted thread, normally started by
                // the handset audio adaptation. Export 1 is its native thread
                // function; it installs its scheduler, creates the server and
                // rendezvouses. Its constructor uses RThread().Name() as the
                // server name.
                if (kern->get_by_name<eka2l1::service::server>("telephonyaudioroutingserver")) return true;
                if (!parent) return false;
                auto *segment = kern->get_lib_manager()->load(guest_path{path});
                if (!segment) return false;
                segment->attach(parent);
                segment->attached_report(parent);
                segment->unmark();
                const auto exports = segment->get_export_table(parent);
                if (exports.empty() || !exports[0]) return false;
                auto *thread = kern->create<eka2l1::kernel::thread>(kern->get_memory_system(), kern->get_ntimer(),
                    parent, eka2l1::kernel::access_type::local_access, "telephonyaudioroutingserver",
                    exports[0], 0x8000, 0x1000, 0x100000, false);
                if (!thread) return false;
                thread->set_priority(eka2l1::kernel::thread_priority::priority_absolute_foreground_normal);
                thread->resume();
                return true;
            }
            for (const auto &process_obj : kern->get_process_list()) {
                const auto *process = reinterpret_cast<const eka2l1::kernel::process *>(process_obj.get());
                if ((process->get_exit_type() == eka2l1::kernel::entity_exit_type::pending)
                    && (eka2l1::common::compare_ignore_case(process->get_exe_path().utf16(), path) == 0)) {
                    return true;
                }
            }

            eka2l1::kernel::process *process = kern->spawn_new_process(guest_path{path}, u"");
            if (!process) {
                return false;
            }
            if (parent) {
                parent->add_child_process(process);
            }
            return process->run();
        }

        // Keep the plan in one place so native ROM startup remains deterministic.
        static constexpr std::array<std::u16string_view, 18> PHONE_BOOT_PLAN = {
            u"z:\\sys\\bin\\ecomserver.exe",
            u"z:\\sys\\bin\\apsexe.exe", u"z:\\sys\\bin\\ailaunch.exe",
            u"z:\\sys\\bin\\telephonyaudioroutingserver.dll",
            // S60v3 uses phone.exe; S60v5 (5800) names the equivalent shell
            // phoneui.exe. Keeping both candidates lets the ROM decide by presence.
            u"z:\\sys\\bin\\phoneserver.exe",
            u"z:\\sys\\bin\\phone.exe", u"z:\\sys\\bin\\phoneui.exe",
            u"z:\\sys\\bin\\akniconsrv.exe",
            u"z:\\sys\\bin\\akncapserver.exe",
            u"z:\\sys\\bin\\mediatorserver.exe", u"z:\\sys\\bin\\randsvr.exe",
            u"z:\\sys\\bin\\splashscreen.exe", u"z:\\sys\\bin\\sysagt2svr.exe",
            u"z:\\sys\\bin\\eshell.exe", u"z:\\sys\\bin\\startup.exe",
            u"z:\\sys\\bin\\sysap.exe",
            // 5320 carries menu2.exe while 5800 carries menu3.exe.
            u"z:\\sys\\bin\\menu2.exe", u"z:\\sys\\bin\\menu3.exe"
        };

        static bool phone_boot_plan_complete(const std::size_t index) {
            return index >= PHONE_BOOT_PLAN.size();
        }
    }

    void system_impl::start_phone_boot() {
        phone_native_ipc_deferred_.clear();

        if (!kern_) {
            return;
        }

        // AknCapServer owns the active-idle plug-in. Record an actual exit while
        // bringing up the ROM shell, since an early exit otherwise resembles a
        // benign wait in the browser log.
        kern_->register_process_exit_callback([](eka2l1::kernel::process *process) {
            if (!process) {
                return;
            }
            const std::string raw_name = eka2l1::common::lowercase_string(process->raw_name());
            if ((raw_name.find("akncap") == std::string::npos) && (raw_name.find("sysap") == std::string::npos)
                && (raw_name.find("startup") == std::string::npos) && (raw_name.find("menu") == std::string::npos)
                && (raw_name.find("phone") == std::string::npos)
                && (raw_name.find("standby") == std::string::npos)
                && (raw_name.find("home screen") == std::string::npos)
                && (raw_name.find("ailaunch") == std::string::npos)) {
                return;
            }
            if (auto primary = process->get_primary_thread()) {
                const auto &regs = primary->get_thread_context().cpu_registers;
                LOG_WARN(SYSTEM, "[phone] shell exit context pc=0x{:08X} lr=0x{:08X}", regs[15], regs[14]);
            }
            LOG_WARN(SYSTEM, "[phone] ROM shell process exited: name={} type={} reason={} category={}",
                process->name(), static_cast<int>(process->get_exit_type()), process->get_exit_reason(),
                eka2l1::common::ucs2_to_utf8(process->get_exit_category()));
        });

        if (phone_boot_active_) {
            LOG_INFO(SYSTEM, "[phone] ROM startup process is already running");
            return;
        }

        // Start the ROM's EStart process before the compatibility boot plan.
        static const std::u16string estart_path = u"z:\\sys\\bin\\estart.exe";
        if (!io_->exist(guest_path{estart_path})) {
            LOG_ERROR(SYSTEM, "[phone] ROM does not contain {}", eka2l1::common::ucs2_to_utf8(estart_path));
            return;
        }

        for (const auto &process_obj : kern_->get_process_list()) {
            const eka2l1::kernel::process *process =
                reinterpret_cast<const eka2l1::kernel::process *>(process_obj.get());
            if ((process->get_exit_type() == eka2l1::kernel::entity_exit_type::pending)
                && (eka2l1::common::compare_ignore_case(
                        eka2l1::filename(process->get_exe_path(), true).utf16(), u"estart.exe") == 0)) {
                LOG_INFO(SYSTEM, "[phone] ROM startup process is already running");
                return;
            }
        }

        eka2l1::kernel::process *estart = kern_->spawn_new_process(guest_path{estart_path}, u"");
        if (!estart) {
            LOG_ERROR(SYSTEM, "[phone] Could not create ROM startup process");
            return;
        }

        estart->logon([](eka2l1::kernel::process *process) {
            LOG_WARN(SYSTEM, "[phone] ROM startup exited: name={} type={} reason={} category={}",
                process->name(), static_cast<int>(process->get_exit_type()), process->get_exit_reason(),
                eka2l1::common::ucs2_to_utf8(process->get_exit_category()));
        });

        phone_boot_active_ = true;
        phone_boot_plan_ready_set_ = false;
        phone_starter_handshake_released_ = false;
        phone_startup_handoff_done_ = false;
        phone_splash_dismissed_ = false;
        phone_icons_prewarmed_ = false;
        phone_startup_handoff_next_ = std::chrono::steady_clock::now();
        phone_native_ipc_next_ = std::chrono::steady_clock::now();
        phone_oom_park_next_ = std::chrono::steady_clock::now();
        phone_visible_regions_forced_ = false;

        if (!estart->run()) {
            LOG_ERROR(SYSTEM, "[phone] Could not run ROM startup process");
            phone_boot_active_ = false;
            return;
        }

        // Start System Starter as EStart's child, exactly like the web frontend
        // does. SysStart publishes the ROM's startup states and hands control to
        // Startup; without it the country/language/time first-use dialogs never
        // run. Keep it at low priority so it waits for the staged services
        // instead of monopolising the scheduler.
        static const std::u16string sysstart_path = u"z:\\sys\\bin\\sysstart.exe";
        eka2l1::kernel::process *sysstart = kern_->spawn_new_process(guest_path{sysstart_path}, u"");
        if (!sysstart) {
            LOG_ERROR(SYSTEM, "[phone] Could not create ROM System Starter");
            phone_boot_active_ = false;
            return;
        }

        sysstart->set_priority(eka2l1::kernel::process_priority::low);
        estart->add_child_process(sysstart);
        if (!sysstart->run()) {
            LOG_ERROR(SYSTEM, "[phone] Could not run ROM System Starter");
            phone_boot_active_ = false;
            return;
        }

        phone_boot_component_index_ = 0;
        phone_boot_next_component_ = std::chrono::steady_clock::now();
        phone_boot_parent_ = sysstart;

        LOG_INFO(SYSTEM, "[phone] Started ROM boot sequence: {}", eka2l1::common::ucs2_to_utf8(estart_path));
    }

    void system_impl::advance_phone_boot_plan() {
        if (!phone_boot_active_ || !kern_ || phone_boot_plan_complete(phone_boot_component_index_)) {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now < phone_boot_next_component_) {
            return;
        }

        // Decode every registration that has no AIF icon before Menu starts
        // asking for them one by one. All such bitmap pairs then already exist
        // in FBS, so the function grid paints as a batch instead of popping in
        // icon after icon on a cold boot.
        if ((phone_boot_component_index_ == 16) && !phone_icons_prewarmed_) {
            phone_icons_prewarmed_ = true;
            if (auto *applist = kern_->get_by_name<applist_server>(
                    eka2l1::get_app_list_server_name_by_epocver(kern_->get_epoc_version()))) {
                const auto started = std::chrono::steady_clock::now();
                const std::size_t prepared = applist->preload_guest_icons();
                LOG_INFO(SYSTEM, "[phone] preloaded {} app icon pairs in {} ms", prepared,
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - started).count());
            }
        }

        const std::u16string component(PHONE_BOOT_PLAN[phone_boot_component_index_]);
        if (!start_phone_boot_component(kern_.get(), component, phone_boot_parent_)) {
            LOG_WARN(SYSTEM, "[phone] ROM boot component did not start: {}",
                eka2l1::common::ucs2_to_utf8(component));
        } else {
            LOG_INFO(SYSTEM, "[phone] ROM boot component started: {}",
                eka2l1::common::ucs2_to_utf8(component));
        }

        ++phone_boot_component_index_;
        // Let the server execute one guest scheduling slice and publish its name
        // before launching the next dependent component.
        phone_boot_next_component_ = now + std::chrono::milliseconds(400);
        if (phone_boot_plan_complete(phone_boot_component_index_) && !phone_boot_plan_ready_set_) {
            phone_boot_plan_ready_ = now;
            phone_boot_plan_ready_set_ = true;
            LOG_INFO(SYSTEM, "[phone] ROM boot launch plan complete");
        }
    }

    void system_impl::bridge_phone_native_ipc() {
        if (!phone_boot_active_ || !kern_) {
            return;
        }

        // Compatibility bridge for selected requests observed pending on the
        // ROM's native startup services. Use the emulator's loader operations
        // and normal request-status/reference accounting.
        int completed = 0;
        kern_->for_each_inflight_ipc_message([&](eka2l1::ipc_msg *msg) {
            if (!msg || !msg->own_thr || !msg->request_sts) {
                return;
            }

            eka2l1::service::server *target = msg->msg_session ? msg->msg_session->get_server() : nullptr;
            const std::string target_name = target ? target->name() : std::string();
            const bool is_native_loader = (target_name == "!Loader") && (!target || !target->is_hle());
            const bool is_native_domain = (target_name == "!DmDomainServer") && (!target || !target->is_hle());
            const bool is_estart = msg->own_thr && msg->own_thr->owning_process()
                && (eka2l1::common::lowercase_string(msg->own_thr->owning_process()->raw_name()).find("estart") == 0);
            if ((!is_native_loader && !is_native_domain)) {
                return;
            }

            const bool is_loader_bootstrap = is_native_loader && is_estart && (msg->function == 3);
            const bool is_loader_get_info = is_native_loader && (msg->function == 7);
            const bool is_loader_load_process = is_native_loader && (msg->function == 1);
            // Opcode 3 cancels a domain transition notification. This temporary
            // bridge retains the existing steady-state cancellation behavior.
            const bool is_domain_cancel_notification = is_native_domain && (msg->function == 3);
            if (!is_loader_bootstrap && !is_loader_get_info && !is_loader_load_process
                && !is_domain_cancel_notification) {
                return;
            }

            if ((is_loader_get_info || is_loader_load_process || is_domain_cancel_notification)
                && phone_native_ipc_deferred_.insert(msg->id).second) {
                return;
            }

            eka2l1::kernel::process *requester = msg->own_thr->owning_process();
            epoc::request_status *status = msg->request_sts.get(requester);
            if (!requester || !status) {
                return;
            }

            std::int32_t result = epoc::error_none;
            if (is_loader_load_process) {
                // AknCap starts the native UI shell through RLoader::LoadProcess.
                // Complete the actual kernel operation, including the process
                // handle returned in TLoaderInfo, rather than pretending that a
                // process exists.
                epoc::des8 *load_info_des = eka2l1::ptr<epoc::des8>(msg->args.args[0]).get(requester);
                epoc::desc16 *path_des = eka2l1::ptr<epoc::desc16>(msg->args.args[1]).get(requester);
                epoc::desc16 *args_des = eka2l1::ptr<epoc::desc16>(msg->args.args[2]).get(requester);
                if (!load_info_des || !path_des || !args_des || load_info_des->get_length() < sizeof(epoc::ldr_info)) {
                    result = epoc::error_argument;
                } else {
                    epoc::ldr_info load_info{};
                    std::memcpy(&load_info, load_info_des->get_pointer_raw(requester), sizeof(load_info));
                    std::u16string process_path = path_des->to_std_string(requester);
                    const std::u16string process_args = args_des->to_std_string(requester);
                    if (eka2l1::path_extension(process_path).empty()) {
                        process_path += u".exe";
                    }
                    eka2l1::process_ptr child = kern_->spawn_new_process(guest_path{process_path}, process_args, load_info.uid3,
                        kern_->get_epoc_version() == epocver::epoc91 ? 0 : load_info.min_stack_size);
                    if (!child) {
                        result = epoc::error_not_found;
                    } else {
                        requester->add_child_process(child);
                        load_info.handle = kern_->open_handle_with_thread(msg->own_thr, child,
                            static_cast<eka2l1::kernel::owner_type>(load_info.owner_type));
                        if (load_info.handle == eka2l1::kernel::INVALID_HANDLE
                            || load_info_des->assign(requester, reinterpret_cast<const std::uint8_t *>(&load_info), sizeof(load_info)) != 0
                            || !child->run()) {
                            result = epoc::error_general;
                        }
                    }
                    LOG_WARN(SYSTEM, "[phone] native Loader LoadProcess {} -> {}", eka2l1::common::ucs2_to_utf8(process_path), result);
                }
            } else if (is_loader_get_info) {
                // ECom queries a plug-in's E32 metadata through !Loader before it
                // can instantiate the active-idle implementation.
                epoc::desc16 *name = eka2l1::ptr<epoc::desc16>(msg->args.args[1]).get(requester);
                epoc::des8 *info_out = eka2l1::ptr<epoc::des8>(msg->args.args[0]).get(requester);
                epoc::des8 *image_out = eka2l1::ptr<epoc::des8>(msg->args.args[2]).get(requester);
                if (!name || !info_out || !image_out) {
                    result = epoc::error_argument;
                } else {
                    epoc::lib_info image_info{};
                    const std::u16string image_name = name->to_std_string(requester);
                    if (!epoc::get_image_info(kern_->get_lib_manager(), guest_path{image_name}, image_info)) {
                        result = epoc::error_not_found;
                    } else if (info_out->get_max_length(requester) < sizeof(epoc::ldr_info)
                        || image_out->get_max_length(requester) < sizeof(epoc::lib_info)) {
                        result = epoc::error_no_memory;
                    } else {
                        epoc::ldr_info load_info{};
                        load_info.uid1 = image_info.uid1;
                        load_info.uid2 = image_info.uid2;
                        load_info.uid3 = image_info.uid3;
                        load_info.secure_id = image_info.secure_id;
                        info_out->assign(requester, reinterpret_cast<const std::uint8_t *>(&load_info), sizeof(load_info));

                        if (image_out->get_max_length(requester) >= sizeof(epoc::lib_info2)) {
                            epoc::lib_info2 image_info2{};
                            static_cast<epoc::lib_info &>(image_info2) = image_info;
                            image_info2.debug_attrib = 1;
                            image_out->assign(requester, reinterpret_cast<const std::uint8_t *>(&image_info2), sizeof(image_info2));
                        } else {
                            image_out->assign(requester, reinterpret_cast<const std::uint8_t *>(&image_info), sizeof(image_info));
                        }
                    }
                }
                LOG_WARN(SYSTEM, "[phone] native Loader GetInfo {} -> {}", eka2l1::common::ucs2_to_utf8(name ? name->to_std_string(requester) : u""), result);
            } else if (is_domain_cancel_notification) {
                LOG_WARN(SYSTEM, "[phone] completed native domain notification cancellation from {}", requester->name());
            }

            msg->msg_status = eka2l1::ipc_message_status::completed;
            status->set(result, kern_->is_eka1());
            msg->own_thr->signal_request();
            // Native ROM servers release their accepted IPC reference while
            // receiving it. Do not unref here: unlike an HLE ipc_context this
            // compatibility completion does not own that reference.
            ++completed;
        });
        if (completed) {
            LOG_WARN(SYSTEM, "[phone] completed {} native Loader bootstrap request(s)", completed);
        }
    }

    void system_impl::release_stuck_phone_starter_handshake() {
        if (!phone_boot_active_ || !kern_ || !phone_boot_plan_ready_set_) {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        if (now < phone_boot_plan_ready_ + std::chrono::seconds(4)) {
            return;
        }
        // Do not give up permanently: on this ROM Startup connects to
        // StarterServer only after the staged services are up, which can be
        // later than the old 20 second window. Keep answering new requests.

        bool released = false;
        kern_->for_each_inflight_ipc_message([&](eka2l1::ipc_msg *msg) {
            if (!msg || !msg->own_thr || !msg->request_sts) {
                return;
            }
            if ((msg->msg_status != eka2l1::ipc_message_status::accepted)
                && (msg->msg_status != eka2l1::ipc_message_status::delivered)) {
                return;
            }
            eka2l1::service::server *target = msg->msg_session ? msg->msg_session->get_server() : nullptr;
            if (!target || target->name().find("StarterServer") == std::string::npos) {
                return;
            }
            const std::string sender = eka2l1::common::lowercase_string(msg->own_thr->name());
            if (sender.find("startup") == std::string::npos) {
                return;
            }

            epoc::request_status *status = msg->request_sts.get(msg->own_thr->owning_process());
            if (!status) {
                return;
            }

            if (!msg->delivered_msg_link.alone()) {
                msg->delivered_msg_link.deque();
            }
            if (!msg->session_msg_link.alone()) {
                msg->session_msg_link.deque();
            }

            const int function = msg->function;
            status->set(epoc::error_none, kern_->is_eka1());
            msg->msg_status = eka2l1::ipc_message_status::completed;
            msg->own_thr->signal_request();
            if (msg->thread_handle_low) {
                kern_->close(msg->thread_handle_low);
                msg->thread_handle_low = 0;
            }
            msg->unref();
            released = true;
            LOG_WARN(SYSTEM, "[phone] released Startup request {} held by StarterServer", function);
        });

        phone_starter_handshake_released_ = phone_starter_handshake_released_ || released;

        for (auto &obj : kern_->get_thread_list()) {
            auto *thr = reinterpret_cast<eka2l1::kernel::thread *>(obj.get());
            if (!thr || (thr->name() != "StarterServer")) {
                continue;
            }
            if (thr->current_state() == eka2l1::kernel::thread_state::run) {
                thr->suspend();
                LOG_WARN(SYSTEM, "[phone] parked spinning StarterServer thread");
            }
        }
    }

    int system_impl::finish_phone_startup() {
        if (!phone_boot_active_ || !kern_) {
            return -1;
        }
        if (!phone_boot_plan_complete(phone_boot_component_index_)) {
            return 1;
        }

        auto startup_state = kern_->get_prop(0x100058F4, 1);
        auto system_state = kern_->get_prop(0x101F8766, 0x41);
        if (!system_state) {
            return 1;
        }

        // The compatibility plan supplies Starter's UI-service launch phase.
        // Hand control to Startup's own animation / country / date state machine
        // once it has installed its subscriber. Do not claim its UI is finished.
        if (system_state->get_int() < 104) {
            // This ROM leaves the slot at 0 when SysStart stalls before its
            // critical-phase publication. Treat it like the uninitialised 100
            // state so Startup's own first-use state machine can take over.
            system_state->set_int(104); // ESwStateCriticalPhaseOK
        }
        if (eka2l1::property_ptr splash_state = kern_->get_prop(0x101F8766, 0x301)) {
            if (splash_state->get_int() != 101) {
                splash_state->set_int(101);
                LOG_INFO(SYSTEM, "[phone] published native Splash completion state");
            }
        }
        auto ui_phase = kern_->get_prop(0x101F8766, 0x46);
        if (ui_phase && ui_phase->get_int() == 104) { // EStartupUiPhaseAllDone, set by Startup
            if (system_state->get_int() == 104) {
                system_state->set_int(110); // ESwStateNormalRfOff: no modem backend
            }
            if (auto global_notes = kern_->get_prop(0x101F8773, 6)) {
                global_notes->set_int(1);
            }
            return 0;
        }
        if (!startup_state || !startup_state->is_defined() || startup_state->get_int() == 0) {
            return 1;
        }
        if (startup_state->get_int() == 1) {
            startup_state->set_int(2); // EStartupAppStateStartAnimations
        }
        return 1;
    }

    void system_impl::service_phone_boot() {
        if (!phone_boot_active_ || !kern_) {
            return;
        }

        advance_phone_boot_plan();

        const auto now = std::chrono::steady_clock::now();

        // AknCapServer's OOM framework thread lands in a host-visible pending
        // request loop and spins at 100% CPU. Park it as soon as it appears
        // (and keep it parked if the server recreates it): the OOM watchdog is
        // not needed by the shell, and left running it heats the device and
        // steals time from the boot plan itself.
        if (now >= phone_oom_park_next_) {
            phone_oom_park_next_ = now + std::chrono::seconds(1);
            for (const auto &thread_obj : kern_->get_thread_list()) {
                auto *thr = reinterpret_cast<eka2l1::kernel::thread *>(thread_obj.get());
                if (thr && (eka2l1::common::lowercase_string(thr->name()) == "oom fw")
                    && ((thr->current_state() == eka2l1::kernel::thread_state::run)
                        || (thr->current_state() == eka2l1::kernel::thread_state::ready))) {
                    LOG_WARN(SYSTEM, "[phone] parking spinning OOM framework thread in {}", thr->owning_process()->name());
                    thr->suspend();
                }
            }
        }

        // Native Loader/DmDomain requests only exist while the ROM shell is
        // being brought up. Scanning the fixed 4096-slot IPC pool on every OS
        // loop iteration is far too expensive while the shell is starting;
        // 2 ms still answers the handshake well before any guest notices.
        // After the shell is visible the bridge is no longer needed at all.
        if (!phone_splash_dismissed_ && (now >= phone_native_ipc_next_)) {
            phone_native_ipc_next_ = now + std::chrono::milliseconds(2);
            bridge_phone_native_ipc();
        }

        if (!phone_boot_plan_complete(phone_boot_component_index_)) {
            return;
        }

        if (!phone_boot_plan_ready_set_) {
            phone_boot_plan_ready_ = now;
            phone_boot_plan_ready_set_ = true;
        }

        // Some ROM window clients create their first group while the screen is
        // still owned by the splash. They do not always set WSERV's dirty-region
        // bit again when focus changes, leaving the native canvases with an empty
        // visible region. Recalculate once after the staged plan has completed.
        if (!phone_visible_regions_forced_ && winserv_) {
            for (epoc::screen *scr = winserv_->get_screens(); scr; scr = scr->next) {
                scr->recalculate_visible_regions();
            }
            phone_visible_regions_forced_ = true;
        }

        release_stuck_phone_starter_handshake();

        // Do not kill splashscreen.exe/Startup here. Startup owns the native
        // first-use country/language/date dialogs and only exits after the user
        // (or the frontend hand-off below) completes them. The old shortcut
        // killed Startup as soon as Menu2 created a group, which made the shell
        // appear but permanently skipped language/country setup.
        if (!phone_startup_handoff_done_ && (now >= phone_boot_plan_ready_ + std::chrono::seconds(12))
            && (now >= phone_startup_handoff_next_)) {
            const int handoff = finish_phone_startup();
            if (handoff == 0) {
                LOG_INFO(SYSTEM, "[phone] ROM startup hand-off complete");
                phone_startup_handoff_done_ = true;
                phone_splash_dismissed_ = true;

                if (winserv_ && gdriver) {
                    for (epoc::screen *scr = winserv_->get_screens(); scr; scr = scr->next) {
                        scr->recalculate_visible_regions();
                        winserv_->get_anim_scheduler()->schedule(gdriver, scr, 0);
                    }
                }
            } else {
                LOG_TRACE(SYSTEM, "[phone] ROM startup hand-off still pending: {}", handoff);
                phone_startup_handoff_next_ = now + std::chrono::seconds(5);
            }
        }
    }

    // Exploration-only entry point for the S60 desktop feasibility study (see
    // .ai-team/task-17-20261114-152825/docs/HANDOFF.md). A real phone runs the ROM's own boot
    // sequence, which ends up starting the UI framework and the idle desktop; EKA2L1 never did
    // that (kernel_system::start_bootload is empty), which is why the frontend's app list is the
    // only thing on screen. This starts the ROM executable and does nothing else: it is a probe,
    // not a boot implementation, and it is skipped entirely unless the config option asks for it.
    void system_impl::maybe_start_boot_sequence() {
        if (!conf_->boot_startup_sequence) {
            return;
        }

        if (conf_->boot_startup_entry == "phone") {
            LOG_INFO(SYSTEM, "[phone] starting staged ROM phone-shell boot");
            start_phone_boot();
            return;
        }

        // EKA2L1 never runs the ROM boot table (kernel_system::start_bootload is empty), so the
        // ROM's own SAServer.EXE is never started. The name "SAServer" is instead occupied by an
        // HLE server with a different purpose (Strong Authentication, only ordinal 1001). A guest
        // that connects to "SAServer" therefore reaches the wrong server and its boot requests
        // fail with KErrNotSupported. ROM evidence: Sys\Bin\SAServer.EXE + SAServer.DLL (27
        // exports), plus seven *adaptation.dll plugins containing the UTF-16 "SAServer" string,
        // including StartupAdaptation.dll. For this exploration only, free the name and start the
        // real ROM server before the boot entry, so the client talks to the genuine protocol.
        if (service::server *hle_sa = kern_->get_by_name<service::server>("SAServer")) {
            LOG_ERROR(SYSTEM, "[BOOTEXP] renaming HLE SAServer to free the name for the ROM server");
            hle_sa->rename("SAServerHLE");
        }

        static constexpr char16_t ROM_SA_SERVER[] = u"Z:\\sys\\bin\\SAServer.EXE";

        if (io_->exist(guest_path{ROM_SA_SERVER})) {
            process_ptr sa_process = kern_->spawn_new_process(guest_path{ROM_SA_SERVER}, std::u16string(), 0, 0);

            if (sa_process) {
                LOG_ERROR(SYSTEM, "[BOOTEXP] ROM SAServer.EXE spawned, queued={}", sa_process->run());
            } else {
                LOG_ERROR(SYSTEM, "[BOOTEXP] ROM SAServer.EXE spawn failed");
            }
        } else {
            LOG_ERROR(SYSTEM, "[BOOTEXP] ROM SAServer.EXE is not present on Z:");
        }

        // The entry name is confirmed against the ROM at runtime rather than assumed: every run
        // logs which candidate exists, so the log says where the boot executable really is.
        // Assumption 1 in REQUIREMENT.md allows the real entry to differ from startup.exe, and the
        // config option lets the exploration try an alternative without a rebuild.
        std::string entry_name = conf_->boot_startup_entry;
        if (entry_name.empty()) {
            entry_name = "startup.exe";
        }

        static const char16_t *BOOT_SEQUENCE_DIRECTORIES[] = {
            u"Z:\\sys\\bin\\",
            u"Z:\\system\\programs\\",
            u"Z:\\system\\apps\\startup\\"
        };

        std::u16string boot_path;

        for (const char16_t *directory : BOOT_SEQUENCE_DIRECTORIES) {
            const std::u16string candidate = std::u16string(directory) + common::utf8_to_ucs2(entry_name);
            const bool present = io_->exist(guest_path{candidate});
            LOG_ERROR(SYSTEM, "[BOOTEXP] probe {} exists={}", common::ucs2_to_utf8(candidate), present);

            if (present && boot_path.empty()) {
                boot_path = candidate;
            }
        }

        if (boot_path.empty()) {
            LOG_ERROR(SYSTEM, "[BOOTEXP] no boot sequence executable found, exploration stops here");
            return;
        }

        LOG_ERROR(SYSTEM, "[BOOTEXP] boot sequence enabled, launching {}", common::ucs2_to_utf8(boot_path));

        process_ptr boot_process = kern_->spawn_new_process(guest_path{boot_path}, std::u16string(), 0, 0);
        if (!boot_process) {
            LOG_ERROR(SYSTEM, "[BOOTEXP] spawn of {} failed", common::ucs2_to_utf8(boot_path));
            return;
        }

        const bool started = boot_process->run();
        LOG_ERROR(SYSTEM, "[BOOTEXP] process {} created, primary thread queued={}",
            common::ucs2_to_utf8(boot_path), started);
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

        // A phone leaves the factory with the servers' private stores already on C:. A newly
        // installed emulator device instead starts with an empty drive, and the servers that
        // own these stores (CNTSRV, AGSVEXE) open them with "must already exist" semantics, so
        // apps that enumerate the search domains (Search) fail before they can show anything.
        // C: is the drive those stores live on, and every frontend mounts it before the first
        // guest process runs, so this is the one place that sees a usable C: on all of them.
        if (drv == drive_c) {
            bootstrap_guest_databases();
        }

        return true;
    }

    void system_impl::mount_device_drives() {
        for (const drive_number drv : DEVICE_DRIVES) {
            mount_device_drive(drv);
        }
    }

    bool system_impl::remount_device_drives() {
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

        get_lib_manager()->adapt_svcs_to_rom();
        get_lib_manager()->load_patch_libraries(eka2l1::host_path{runtime_resource_path(eka2l1::host_path{PATCH_FOLDER_PATH})});
        dispatch::libraries::register_functions(kern_.get(), dispatcher_.get());

        service::init_services_post_bootup(parent_);

#ifdef ENABLE_SCRIPTING
        scripting_->import_all_modules();
#endif

        // Start the bootload
        kern_->start_bootload();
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

        // A device switch re-runs the boot sequence probe on the new device.
        boot_sequence_attempted_ = false;
        phone_boot_active_ = false;
        phone_boot_component_index_ = 0;
        phone_boot_plan_ready_set_ = false;
        phone_visible_regions_forced_ = false;
        phone_starter_handshake_released_ = false;
        phone_startup_handoff_done_ = false;
        phone_splash_dismissed_ = false;
        phone_startup_handoff_next_ = std::chrono::steady_clock::now();
        phone_native_ipc_next_ = std::chrono::steady_clock::now();
        phone_oom_park_next_ = std::chrono::steady_clock::now();
        phone_boot_parent_ = nullptr;
        phone_native_ipc_deferred_.clear();

#ifdef ENABLE_SCRIPTING
        if (scripting_) {
            scripting_.reset();
        }
#endif

        // Unregister HLE stuffs
        kern_->unregister_ldd_factory_request_callback(ldd_request_load_callback_handle_);
        kern_->unregister_breakpoint_hit_callback(gdb_stub_breakpoint_callback_handle_);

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
        setup_outsider();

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

    void system::boot_phone() {
        impl->start_phone_boot();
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
