/*
 * Copyright (c) 2018 EKA2L1 Team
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

#include <common/algorithm.h>
#include <common/path.h>
#include <common/platform.h>

#include <initializer_list>
#include <memory>
#include <string_view>
#include <vector>
#include <unordered_map>

#include <services/accessory/accessory.h>
#include <services/alarm/alarm.h>
#include <services/applist/applist.h>
#include <services/audio/alf/alf.h>
#include <services/audio/keysound/keysound.h>
#include <services/audio/mmf/audio.h>
#include <services/audio/mmf/dev.h>
#include <services/backup/backup.h>
#include <services/bluetooth/bt.h>
#include <services/bluetooth/btman.h>
#include <services/camera/camera.h>
#include <services/centralrepo/centralrepo.h>
#include <services/cdl/cdl.h>
#include <services/comm/comm.h>
#include <services/domain/domain.h>
#include <services/drm/helper.h>
#include <services/drm/notifier/notifier.h>
#include <services/drm/rights/rights.h>
#include <services/etel/etel.h>
#include <services/fbs/fbs.h>
#include <services/featmgr/featmgr.h>
#include <services/fs/fs.h>
#include <services/goommonitor/goommonitor.h>
#include <services/hwrm/haptics/haptics.h>
#include <services/hwrm/hwrm.h>
#include <services/internet/accesspoints.h>
#include <services/internet/connmonitor.h>
#include <services/internet/nifman.h>
#include <services/loader/loader.h>
#include <services/msv/msv.h>
#include <services/notifier/notifier.h>
#include <services/posix/posix.h>
#include <services/redir/redir.h>
#include <services/remcon/remcon.h>
#include <services/lbs/lbs.h>
#include <services/sensor/sensor.h>
#include <services/memorymanager/memorymanager.h>
#include <services/linnea/linnea.h>
#include <services/shutdown/shutdown.h>
#include <services/sisregistry/sisregistry.h>
#include <services/sms/settings.h>
#include <services/sms/sa/sa.h>
#include <services/sms/sendas/sendas.h>
#include <services/socket/server.h>
#include <services/sysagt/sysagt.h>
#include <services/timezone/timezone.h>
#include <services/ui/cap/coestorage.h>
#include <services/ui/cap/oom_app.h>
#include <services/ui/eikappui.h>
#include <services/ui/icon/icon.h>
#include <services/ui/skin/server.h>
#include <services/ui/view/view.h>
#include <services/uiss/uiss.h>
#include <services/unipertar/unipertar.h>
#include <services/window/window.h>
#include <services/host_launch.h>

#include <services/init.h>
#include <system/epoc.h>
#include <utils/locale.h>
#include <utils/system.h>

#include <config/config.h>
#include <system/devices.h>

#if EKA2L1_PLATFORM(WIN32)
#include <Windows.h>
#endif

#define CREATE_SERVER_D(sys, svr, ...)                                                 \
    std::unique_ptr<service::server> temp = std::make_unique<svr>(sys, ##__VA_ARGS__); \
    sys->get_kernel_system()->add_custom_server(temp)

#define CREATE_SERVER(sys, svr, ...)                  \
    temp = std::make_unique<svr>(sys, ##__VA_ARGS__); \
    sys->get_kernel_system()->add_custom_server(temp)

#define DEFINE_INT_PROP_D(sys, category, key, data)                            \
    property_ptr prop = sys->get_kernel_system()->create<service::property>(); \
    prop->first = category;                                                    \
    prop->second = key;                                                        \
    prop->define(service::property_type::int_data, 0);                         \
    prop->set_int(data);

#define DEFINE_INT_PROP(sys, category, key, data)                 \
    prop = sys->get_kernel_system()->create<service::property>(); \
    prop->first = category;                                       \
    prop->second = key;                                           \
    prop->define(service::property_type::int_data, 0);            \
    prop->set_int(data);

#define DEFINE_BIN_PROP_D(sys, category, key, size, data)                      \
    property_ptr prop = sys->get_kernel_system()->create<service::property>(); \
    prop->first = category;                                                    \
    prop->second = key;                                                        \
    prop->define(service::property_type::bin_data, size);                      \
    prop->set(data);

#define DEFINE_BIN_PROP(sys, category, key, size, data)           \
    prop = sys->get_kernel_system()->create<service::property>(); \
    prop->first = category;                                       \
    prop->second = key;                                           \
    prop->define(service::property_type::bin_data, size);         \
    prop->set(data);

namespace eka2l1::epoc {
    epoc::locale get_locale_info() {
        epoc::locale locale;

        // TODO: Move to common
#if EKA2L1_PLATFORM(WIN32)
        locale.country_code_ = static_cast<int>(GetProfileInt("intl", "iCountry", 0));
#endif

        // TODO: These are stubbed!
        // See in relation: CLocale::MonetaryLoadLocaleL in ossrv, openenvcore's libc in file localeinfo.cpp
        locale.clock_format_ = epoc::clock_digital;
        locale.start_of_week_ = epoc::monday;
        locale.date_format_ = epoc::date_format_america;
        locale.time_format_ = epoc::time_format_twenty_four_hours;
        locale.universal_time_offset_ = -14400;
        locale.device_time_state_ = epoc::device_user_time;
        locale.decimal_separator_ = '.';
        locale.thousands_separator_ = ',';
        locale.negative_currency_format_ = epoc::negative_currency_leading_minus_sign;

        locale.time_separator_[0] = 0;
        locale.time_separator_[1] = ':';
        locale.time_separator_[2] = ':';
        locale.time_separator_[3] = 0;

        locale.date_separator_[0] = 0;
        locale.date_separator_[1] = '/';
        locale.date_separator_[2] = '/';
        locale.date_separator_[3] = 0;

        return locale;
    }

    static void initialize_system_properties(eka2l1::system *sys, eka2l1::config::state *cfg) {
        auto lang = epoc::locale_language{ epoc::lang_english, 0, 0, 0, 0, 0, 0, 0 };
        auto locale = epoc::get_locale_info();
        auto &dvcs = sys->get_device_manager()->get_devices();
        kernel_system *kern = sys->get_kernel_system();

        if (dvcs.size() > cfg->device) {
            auto &dvc = dvcs[cfg->device];

            if (cfg->language == -1) {
                lang.language = static_cast<epoc::language>(dvc.default_language_code);
            } else {
                lang.language = static_cast<epoc::language>(cfg->language);
            }
        }

        const auto put_names = [kern](std::initializer_list<std::u16string_view> names) {
            std::vector<address> addresses;
            for (const auto name : names) {
                addresses.push_back(kern->put_global_kernel_binary(
                    reinterpret_cast<const std::uint8_t *>(name.data()), (name.size() + 1) * sizeof(char16_t)));
            }
            return eka2l1::ptr<char>(kern->put_static_array(addresses.data(), addresses.size()));
        };

        lang.day_table = put_names({ u"Monday", u"Tuesday", u"Wednesday", u"Thursday", u"Friday", u"Saturday", u"Sunday" });
        lang.day_abb_table = put_names({ u"Mon", u"Tue", u"Wed", u"Thu", u"Fri", u"Sat", u"Sun" });
        lang.month_table = put_names({ u"January", u"February", u"March", u"April", u"May", u"June",
            u"July", u"August", u"September", u"October", u"November", u"December" });
        lang.month_abb_table = put_names({ u"Jan", u"Feb", u"Mar", u"Apr", u"May", u"Jun",
            u"Jul", u"Aug", u"Sep", u"Oct", u"Nov", u"Dec" });
        lang.date_suffix_table = put_names({ u"st", u"nd", u"rd", u"th", u"th", u"th", u"th", u"th", u"th", u"th",
            u"th", u"th", u"th", u"th", u"th", u"th", u"th", u"th", u"th", u"th",
            u"st", u"nd", u"rd", u"th", u"th", u"th", u"th", u"th", u"th", u"th", u"st" });
        lang.am_pm_table = put_names({ u"am", u"pm" });

        epoc::locale_locale_settings locale_settings;
        locale_settings.locale_extra_settings_dll_ptr = 0;
        locale_settings.currency_symbols[0] = '$';
        locale_settings.currency_symbols[1] = '\0';

        // Unknown key, testing show that this prop return 65535 most of times
        // The prop belongs to HAL server, but the key usuage is unknown. (TODO)
        DEFINE_INT_PROP_D(sys, epoc::SYS_CATEGORY, epoc::UNK_KEY1, 65535);
        DEFINE_INT_PROP(sys, epoc::SYS_CATEGORY, epoc::PHONE_POWER_KEY, system_agent_state_on);
        DEFINE_INT_PROP(sys, epoc::SYS_CATEGORY, epoc::SOFTWARE_INSTALL_KEY, 0);
        DEFINE_INT_PROP(sys, epoc::SYS_CATEGORY, epoc::SOFTWARE_LASTEST_UID_INSTALLATION, 0);

        // Published during the native S60 boot sequence. These enum-based
        // properties use 100 as their defined "uninitialised" value; zero is
        // outside every public startup-state enum and makes the ROM starter
        // reject its first transition.
        for (std::uint32_t key = 0x41; key <= 0x4F; ++key) {
            property_ptr boot_state = sys->get_kernel_system()->create<service::property>();
            boot_state->first = 0x101F8766;
            boot_state->second = key;
            boot_state->define(service::property_type::int_data, 0);
            boot_state->set_int(100);
        }

        // Starter asks SplashScreen to close through this separate startup
        // property after the active-idle phase is ready. Defining it here
        // lets the ROM complete the screen's outstanding subscription instead
        // of having the frontend terminate the process.
        property_ptr splash_shutdown = sys->get_kernel_system()->create<service::property>();
        splash_shutdown->first = 0x101F8766;
        splash_shutdown->second = 0x301;
        splash_shutdown->define(service::property_type::int_data, 0);
        splash_shutdown->set_int(100);

        // Avkon's shell and Menu read these state slots while registering their
        // window groups. They are published by the device's UI bootstrap on a
        // phone, before either executable runs.
        DEFINE_INT_PROP(sys, 0x101F8773, 0x10, 0);
        DEFINE_INT_PROP(sys, 0x10207218, 0x7, 0);

        // SysAp is normally preceded by several device-resident daemons. Its
        // early boot reads their published integer state; provide their reset
        // values until those daemons themselves are emulated.
        static const std::pair<std::uint32_t, std::uint32_t> sysap_boot_props[] = {
            { 0x101F75B6, 0x100052CD }, { 0x101F75B6, 0x100052CE },
            { 0x101F75B6, 0x100052D1 }, { 0x101F75B6, 0x100052DB },
            { 0x101F75B6, 0x100052FF }, { 0x101F75B6, 0x100052FA },
            { 0x101F8766, 0x32 }, { 0x101F8766, 0x401 },
            { 0x101F8767, 0x102 }, { 0x101F8767, 0x103 }, { 0x101F8767, 0x104 },
            { 0x101F8767, 0x106 }, { 0x101F8767, 0x107 }, { 0x101F8767, 0x108 },
            { 0x101F8767, 0x109 }, { 0x101F8767, 0x110 }, { 0x101F8767, 0x112 },
            { 0x101F8767, 0x113 }, { 0x101F8767, 0x114 }, { 0x101F8767, 0x115 },
            { 0x101F8767, 0x116 }, { 0x101F8767, 0x117 }, { 0x101F8767, 0x201 },
            { 0x101F8767, 0x202 }, { 0x101F8767, 0x203 }, { 0x101F8767, 0x204 },
            { 0x101F8767, 0x501 }, { 0x101F8EC5, 0x2 }, { 0x102029AC, 0x1 },
            { 0x10202999, 0x1 }, { 0x10202999, 0x2 }, { 0x10205047, 0x102 },
            { 0x101F9A0B, 0x1 }, { 0x101F7989, 0x10282FAF },
            { 0x101F8771, 0x3 }, { 0x101F97B2, 0x2 },
            { 0x101F877C, 0x8 }, { 0x101F84EB, 0x1 }
        };
        for (const auto &[category, key] : sysap_boot_props) {
            property_ptr state = sys->get_kernel_system()->create<service::property>();
            state->first = category;
            state->second = key;
            state->define(service::property_type::int_data, 0);
            state->set_int(0);
        }

        // Published by the secure backup engine on a real device. Clients that watch the
        // backup state (File manager's backup engine for one) read it while constructing and
        // leave with KErrNotFound if it was never defined, taking the whole app down.
        DEFINE_INT_PROP(sys, epoc::SYS_CATEGORY, epoc::BACKUP_RESTORE_KEY, epoc::BACKUP_RESTORE_NORMAL_STATE);

        // From Domain Server request
        DEFINE_INT_PROP(sys, 0x1020e406, 0x250, 0);

        // Without these SysUtil's critical-disk-space check finds no threshold at all
        // and leaves, so a caller that checks free space before writing -- Camera
        // saving a photo, for one -- never gets to the write.
        DEFINE_INT_PROP(sys, epoc::DISK_LEVEL_CATEGORY, epoc::RAM_DISK_CRITICAL_THRESHOLD_KEY,
            epoc::RAM_DISK_CRITICAL_THRESHOLD);
        DEFINE_INT_PROP(sys, epoc::DISK_LEVEL_CATEGORY, epoc::OTHER_DISK_CRITICAL_THRESHOLD_KEY,
            epoc::OTHER_DISK_CRITICAL_THRESHOLD);

        DEFINE_BIN_PROP(sys, epoc::SYS_CATEGORY, epoc::LOCALE_LANG_KEY, sizeof(epoc::locale_language), lang);
        DEFINE_BIN_PROP(sys, epoc::SYS_CATEGORY, epoc::LOCALE_DATA_KEY, sizeof(epoc::locale), locale);
        DEFINE_BIN_PROP(sys, epoc::SYS_CATEGORY, epoc::LOCALE_LOCALE_SETTINGS_KEY, sizeof(epoc::locale_locale_settings), locale_settings);
    }
}

namespace eka2l1 {
    namespace service {
        // Mostly replace startup process of a normal EPOC startup
        void init_services(system *sys) {
            if (sys->get_kernel_system()->is_eka1()) {
                kernel_system *kern = sys->get_kernel_system();
                auto posix_servers = std::make_shared<std::unordered_map<kernel::uid, posix_server *>>();

                kern->register_codeseg_loaded_callback([sys, posix_servers](const std::string &, kernel::process *process,
                                                           codeseg_ptr code_segment) {
                    // Patch libraries are attached globally while the device boots and do not
                    // belong to a guest process.
                    if (!process) {
                        return;
                    }

                    const auto existing_server = posix_servers->find(process->unique_id());
                    if (existing_server != posix_servers->end()) {
                        // EKA1 GUI applications run inside AppRun.exe. Once its .app image is
                        // attached, that image determines the POSIX current drive rather than
                        // AppRun's Z: drive.
                        if (code_segment->get_full_path().has_extension(u".app")) {
                            existing_server->second->update_executable_path(code_segment->get_full_path());
                        }
                        return;
                    }

                    if (code_segment != process->get_codeseg()) {
                        return;
                    }

                    std::unique_ptr<posix_server> server = std::make_unique<posix_server>(sys, process, code_segment->get_full_path());
                    (*posix_servers)[process->unique_id()] = server.get();
                    std::unique_ptr<service::server> generic_server = std::move(server);
                    sys->get_kernel_system()->add_custom_server(generic_server);
                });

                kern->register_process_exit_callback([posix_servers](kernel::process *process) {
                    const auto server = posix_servers->find(process->unique_id());
                    if (server == posix_servers->end()) {
                        return;
                    }

                    // Process exit callbacks run before its session handles are released.
                    // Removing the HLE server here would leave those sessions pointing at
                    // freed memory. The server has a process-unique name, so only remove it
                    // from the lookup map and let normal kernel teardown own its lifetime.
                    posix_servers->erase(server);
                });
            }

            CREATE_SERVER_D(sys, fs_server);
            CREATE_SERVER(sys, loader_server);
            CREATE_SERVER(sys, shutdown_server);

            if (sys->get_symbian_version_use() == epocver::epoc70) {
                // Platform services UIQ applications block on; the ROM starts them at boot.
                CREATE_SERVER(sys, memory_manager_server);
                CREATE_SERVER(sys, linnea_server);
            }

            if (sys->get_kernel_system()->is_eka1()) {
                CREATE_SERVER(sys, camera_server);
            }

            config::state *cfg = sys->get_config();

            CREATE_SERVER(sys, fbs_server);
            CREATE_SERVER(sys, window_server);
            CREATE_SERVER(sys, central_repo_server, [sys](central_repo &repo) {
                provide_host_access_point(repo, sys->get_symbian_version_use());
                epoc::initialize_input_language(repo, static_cast<std::uint32_t>(sys->get_system_language()));
            });
            CREATE_SERVER(sys, featmgr_server);

            if (cfg->enable_srv_rights)
                CREATE_SERVER(sys, rights_server);

            if (cfg->enable_srv_sa)
                CREATE_SERVER(sys, sa_server);

            if (cfg->enable_srv_drm)
                CREATE_SERVER(sys, drm_helper_server);

            // These needed to be HLEd
            // The ROM's APSEXE, AknCap, HWRM and SystemAgent processes
            // publish the same public services. They must own them during a
            // handset boot; otherwise native clients silently connect to the
            // HLE implementation instead of their ROM peer.
            const bool native_phone_boot = cfg->native_phone_boot;
            CREATE_SERVER(sys, applist_server);
            // The ROM shell uses CDL to enumerate active-idle layout plug-ins.
            // Keep this compatibility implementation for handset boots; the
            // native CdlServer varies between ROMs and is absent on some
            // packages.
            if (native_phone_boot) {
                CREATE_SERVER(sys, cdl_server);
            }
            // A complete S60 startup brings up AknCapServer itself. Its server
            // name is the same one used by the app-launch HLE below, so
            // pre-registering the HLE makes the ROM server fail its
            // RServer2::Create and prevents Active Standby from loading.
            if (!native_phone_boot) {
                CREATE_SERVER(sys, oom_ui_app_server);
            }
            // The host owns lighting, vibration and power state. The ROM HWRM
            // worker busy-waits when those hardware backends are unavailable,
            // so preserve the existing HLE hardware service during phone boot.
            CREATE_SERVER(sys, hwrm_server);
            if (!sys->get_kernel_system()->is_eka1()) {
                CREATE_SERVER(sys, haptics_server);
            }
            if (!native_phone_boot) {
                // EikSrv creates the native view server with its application
                // starter callback. An existing HLE instance makes that
                // initialization fail with KErrAlreadyExists.
                CREATE_SERVER(sys, view_server);
            }
            CREATE_SERVER(sys, remcon_server);
            CREATE_SERVER(sys, etel_server);
            if (!native_phone_boot) {
                // EikSrv starts !Notifier from its idle callback. Reserving the
                // name here makes that callback leave with KErrAlreadyExists
                // and opens a modal system-error dialog during native boot.
                CREATE_SERVER(sys, notifier_server);
            }
            CREATE_SERVER(sys, msv_server);

            CREATE_SERVER(sys, sensor_server);

            if (!sys->get_kernel_system()->is_eka1()) {
                CREATE_SERVER(sys, lbs_server);
            }

            CREATE_SERVER(sys, connmonitor_server);
            CREATE_SERVER(sys, nifman_server);
            CREATE_SERVER(sys, drm_notifier_server);
            CREATE_SERVER(sys, sisregistry_server);
            CREATE_SERVER(sys, alarm_server);
            CREATE_SERVER(sys, socket_server);

            CREATE_SERVER(sys, comm_server);
            if (native_phone_boot) {
                // StartC32 waits on this property even when the socket and
                // serial services already exist. Their HLE backends are ready
                // here; advertise ECoreComponentsStarted (rscommon.h), without
                // claiming the ROM's complete CPM configuration has run.
                DEFINE_INT_PROP_D(sys, 0x101F75B6, 0x102045DD, 10);
            }
            CREATE_SERVER(sys, bt_server);
            CREATE_SERVER(sys, btman_server);
            // Accessory state is host hardware. Keep this server in-process
            // during a ROM phone boot: the S60v3 AccServer ASY proxy repeatedly
            // self-signals while no physical accessory backend is present and
            // starves the ROM UI startup threads.
            CREATE_SERVER(sys, accessory_server);

            if (!native_phone_boot) {
                // EikSrv launches its own KeySoundServer during a native phone
                // boot. Pre-registering the HLE makes LaunchServer return
                // KErrAlreadyExists and aborts CEikServAppUi::ConstructL.
                CREATE_SERVER(sys, keysound_server);
                CREATE_SERVER(sys, eikappui_server);
            }
            // The AknIconServer HLE renders icons itself (lunasvg / mbm) instead of the guest
            // ROM server. It exists to work around N95-class S60v3 FP1 ROMs, whose guest icon
            // server rasterises scalable NVG menu icons through software OpenVG -- the emulator
            // has no GPU NVG, and that draw-device path only accepts 32bpp, so it leaves on the
            // standard 64K icon and aborts the Options menu. The HLE is not a complete drop-in
            // replacement, though: newer ROMs (e.g. Nokia 5320, FP2) render every icon fine via
            // the guest server but use icon-server requests the HLE doesn't fully implement, so
            // forcing them through it regresses their UI (blank Calculator). Only replace the
            // guest server where it is actually broken; let every other ROM keep its own.
            if (sys->get_symbian_version_use() == epocver::epoc93fp1) {
                CREATE_SERVER(sys, akn_icon_server);
            }
            CREATE_SERVER(sys, akn_skin_server);

            if (!native_phone_boot) {
                CREATE_SERVER(sys, system_agent_server);
            }
            CREATE_SERVER(sys, unipertar_server);

            if (sys->get_symbian_version_use() >= epocver::epoc95) {
                CREATE_SERVER(sys, timezone_server);
            }

            // S60 3rd FP2's ROM System Starter already uses the Domain
            // Manager to drive its boot-resource states. Starting this
            // service only at 9.5 leaves a 5320's SysStart waiting forever
            // before it can parse Starter_Arm.rsc.
            if (sys->get_symbian_version_use() >= epocver::epoc93fp2) {
                CREATE_SERVER(sys, dm_domain_server);
            }

            if (sys->get_symbian_version_use() <= epocver::eka2) {
                CREATE_SERVER(sys, redir_server);
                CREATE_SERVER(sys, backup_old_server);
            } else {
                CREATE_SERVER(sys, goom_monitor_server);
                CREATE_SERVER(sys, alf_streamer_server);

                // MMF server family
                {
                    std::unique_ptr<service::server> dev_serv = std::make_unique<mmf_dev_server>(sys);
                    std::unique_ptr<service::server> aud_serv = std::make_unique<mmf_audio_server>(sys,
                        reinterpret_cast<mmf_dev_server *>(dev_serv.get()));

                    kernel_system *kern = sys->get_kernel_system();
                    kern->add_custom_server(dev_serv);
                    kern->add_custom_server(aud_serv);
                }
            }

            epoc::initialize_system_properties(sys, cfg);
            init_symbian_app_launch_to_host_launch(sys);
        }
        
        // Processes the UIQ 3 startup sequence launches before any application, in its order.
        // Their clients only connect and never start them.
        static void start_rom_boot_servers(system *sys) {
            struct boot_process {
                const char16_t *path;
                bool wait_for_start;
            };

            static const boot_process BOOT_PROCESSES[] = {
                // The shell owns the priority 0 window group the memory manager expects.
                { u"z:\\sys\\bin\\thmsrv.exe", true },
                { u"z:\\sys\\bin\\memorymanagerserver.exe", true },
                { u"z:\\sys\\bin\\linshell.exe", false },
                { u"z:\\sys\\bin\\tisrvs.exe", true }
            };

            if (!sys->is_uiq_3_device_active()) {
                return;
            }

            kernel_system *kern = sys->get_kernel_system();
            for (const boot_process &process : BOOT_PROCESSES) {
                if (sys->get_io_system()->exist(eka2l1::guest_path{process.path})) {
                    kern->start_boot_server(guest_path(process.path), process.wait_for_start);
                }
            }
        }

        void init_services_post_bootup(system *sys) {
            // ROM libraries only become loadable once the frontend has mounted drive Z.
            if (auto fbss = reinterpret_cast<fbs_server *>(sys->get_kernel_system()->get_by_name<service::server>(
                    epoc::get_fbs_server_name_by_epocver(sys->get_symbian_version_use())))) {
                fbss->initialize_palette();
            }

            epoc::sms::supply_sim_settings(sys);
            supply_plpvariant_machine_id(sys);
            start_rom_boot_servers(sys);
        }
    }
}
