
#if defined(__vita__)
#include <cstdio>

static void vita_service_trace(const char *msg) {
    FILE *f = std::fopen("ux0:data/eka2l1/core.log", "a");
    if (f) {
        std::fprintf(f, "[SERVICE] %s\n", msg);
        std::fflush(f);
        std::fclose(f);
    }
}
#else
static void vita_service_trace(const char *) {}
#endif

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
        epoc::locale locale{};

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

            vita_service_trace("Before fs_server");
            CREATE_SERVER_D(sys, fs_server);
            vita_service_trace("OK fs_server");
            {
                vita_service_trace("Before loader_server");
                CREATE_SERVER(sys, loader_server);
                vita_service_trace("OK loader_server");
            }
            {
                vita_service_trace("Before shutdown_server");
                CREATE_SERVER(sys, shutdown_server);
                vita_service_trace("OK shutdown_server");
            }

            if (sys->get_symbian_version_use() == epocver::epoc70) {
                // Platform services UIQ applications block on; the ROM starts them at boot.
                {
                    vita_service_trace("Before memory_manager_server");
                    CREATE_SERVER(sys, memory_manager_server);
                    vita_service_trace("OK memory_manager_server");
                }
                {
                    vita_service_trace("Before linnea_server");
                    CREATE_SERVER(sys, linnea_server);
                    vita_service_trace("OK linnea_server");
                }
            }

            if (sys->get_kernel_system()->is_eka1()) {
                {
                    vita_service_trace("Before camera_server");
                    CREATE_SERVER(sys, camera_server);
                    vita_service_trace("OK camera_server");
                }
            }

            config::state *cfg = sys->get_config();

            {
                vita_service_trace("Before fbs_server");
                CREATE_SERVER(sys, fbs_server);
                vita_service_trace("OK fbs_server");
            }
            {
                vita_service_trace("Before window_server");
                CREATE_SERVER(sys, window_server);
                vita_service_trace("OK window_server");
            }
            {
                vita_service_trace("Before central_repo_server");
                CREATE_SERVER(sys, central_repo_server, [sys](central_repo &repo) {
                provide_host_access_point(repo, sys->get_symbian_version_use());
                epoc::initialize_input_language(repo, static_cast<std::uint32_t>(sys->get_system_language()));
            });
                vita_service_trace("OK central_repo_server");
            }
            {
                vita_service_trace("Before featmgr_server");
                CREATE_SERVER(sys, featmgr_server);
                vita_service_trace("OK featmgr_server");
            }

            if (cfg->enable_srv_rights)
                {
                    vita_service_trace("Before rights_server");
                    CREATE_SERVER(sys, rights_server);
                    vita_service_trace("OK rights_server");
                }

            if (cfg->enable_srv_sa)
                {
                    vita_service_trace("Before sa_server");
                    CREATE_SERVER(sys, sa_server);
                    vita_service_trace("OK sa_server");
                }

            if (cfg->enable_srv_drm)
                {
                    vita_service_trace("Before drm_helper_server");
                    CREATE_SERVER(sys, drm_helper_server);
                    vita_service_trace("OK drm_helper_server");
                }

            // These needed to be HLEd
            {
                vita_service_trace("Before applist_server");
                CREATE_SERVER(sys, applist_server);
                vita_service_trace("OK applist_server");
            }
            {
                vita_service_trace("Before oom_ui_app_server");
                CREATE_SERVER(sys, oom_ui_app_server);
                vita_service_trace("OK oom_ui_app_server");
            }
            {
                vita_service_trace("Before hwrm_server");
                CREATE_SERVER(sys, hwrm_server);
                vita_service_trace("OK hwrm_server");
            }
            if (!sys->get_kernel_system()->is_eka1()) {
                {
                    vita_service_trace("Before haptics_server");
                    CREATE_SERVER(sys, haptics_server);
                    vita_service_trace("OK haptics_server");
                }
            }
            {
                vita_service_trace("Before view_server");
                CREATE_SERVER(sys, view_server);
                vita_service_trace("OK view_server");
            }
            {
                vita_service_trace("Before remcon_server");
                CREATE_SERVER(sys, remcon_server);
                vita_service_trace("OK remcon_server");
            }
            {
                vita_service_trace("Before etel_server");
                CREATE_SERVER(sys, etel_server);
                vita_service_trace("OK etel_server");
            }
            {
                vita_service_trace("Before notifier_server");
                CREATE_SERVER(sys, notifier_server);
                vita_service_trace("OK notifier_server");
            }
            {
                vita_service_trace("Before msv_server");
                CREATE_SERVER(sys, msv_server);
                vita_service_trace("OK msv_server");
            }

            {
                vita_service_trace("Before sensor_server");
                CREATE_SERVER(sys, sensor_server);
                vita_service_trace("OK sensor_server");
            }

            if (!sys->get_kernel_system()->is_eka1()) {
                {
                    vita_service_trace("Before lbs_server");
                    CREATE_SERVER(sys, lbs_server);
                    vita_service_trace("OK lbs_server");
                }
            }

            {
                vita_service_trace("Before connmonitor_server");
                CREATE_SERVER(sys, connmonitor_server);
                vita_service_trace("OK connmonitor_server");
            }
            {
                vita_service_trace("Before nifman_server");
                CREATE_SERVER(sys, nifman_server);
                vita_service_trace("OK nifman_server");
            }
            {
                vita_service_trace("Before drm_notifier_server");
                CREATE_SERVER(sys, drm_notifier_server);
                vita_service_trace("OK drm_notifier_server");
            }
            {
                vita_service_trace("Before sisregistry_server");
                CREATE_SERVER(sys, sisregistry_server);
                vita_service_trace("OK sisregistry_server");
            }
            {
                vita_service_trace("Before alarm_server");
                CREATE_SERVER(sys, alarm_server);
                vita_service_trace("OK alarm_server");
            }
            {
                vita_service_trace("Before socket_server");
                CREATE_SERVER(sys, socket_server);
                vita_service_trace("OK socket_server");
            }

            {
                vita_service_trace("Before comm_server");
                CREATE_SERVER(sys, comm_server);
                vita_service_trace("OK comm_server");
            }
            {
                vita_service_trace("Before bt_server");
                CREATE_SERVER(sys, bt_server);
                vita_service_trace("OK bt_server");
            }
            {
                vita_service_trace("Before btman_server");
                CREATE_SERVER(sys, btman_server);
                vita_service_trace("OK btman_server");
            }
            {
                vita_service_trace("Before accessory_server");
                CREATE_SERVER(sys, accessory_server);
                vita_service_trace("OK accessory_server");
            }

            // Not really sure about this one
            {
                vita_service_trace("Before keysound_server");
                CREATE_SERVER(sys, keysound_server);
                vita_service_trace("OK keysound_server");
            }

            {
                vita_service_trace("Before eikappui_server");
                CREATE_SERVER(sys, eikappui_server);
                vita_service_trace("OK eikappui_server");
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
                {
                    vita_service_trace("Before akn_icon_server");
                    CREATE_SERVER(sys, akn_icon_server);
                    vita_service_trace("OK akn_icon_server");
                }
            }
            {
                vita_service_trace("Before akn_skin_server");
                CREATE_SERVER(sys, akn_skin_server);
                vita_service_trace("OK akn_skin_server");
            }

            {
                vita_service_trace("Before system_agent_server");
                CREATE_SERVER(sys, system_agent_server);
                vita_service_trace("OK system_agent_server");
            }
            {
                vita_service_trace("Before unipertar_server");
                CREATE_SERVER(sys, unipertar_server);
                vita_service_trace("OK unipertar_server");
            }

            if (sys->get_symbian_version_use() >= epocver::epoc95) {
                {
                    vita_service_trace("Before timezone_server");
                    CREATE_SERVER(sys, timezone_server);
                    vita_service_trace("OK timezone_server");
                }
            }

            if (sys->get_symbian_version_use() <= epocver::eka2) {
                {
                    vita_service_trace("Before redir_server");
                    CREATE_SERVER(sys, redir_server);
                    vita_service_trace("OK redir_server");
                }
                {
                    vita_service_trace("Before backup_old_server");
                    CREATE_SERVER(sys, backup_old_server);
                    vita_service_trace("OK backup_old_server");
                }
            } else {
                {
                    vita_service_trace("Before goom_monitor_server");
                    CREATE_SERVER(sys, goom_monitor_server);
                    vita_service_trace("OK goom_monitor_server");
                }
                {
                    vita_service_trace("Before alf_streamer_server");
                    CREATE_SERVER(sys, alf_streamer_server);
                    vita_service_trace("OK alf_streamer_server");
                }
                {
                    vita_service_trace("Before dm_domain_server");
                    CREATE_SERVER(sys, dm_domain_server);
                    vita_service_trace("OK dm_domain_server");
                }

                // MMF server family
                {
                    vita_service_trace("Before MMF device server");
                    std::unique_ptr<service::server> dev_serv = std::make_unique<mmf_dev_server>(sys);
                    vita_service_trace("Before MMF audio server");
                    std::unique_ptr<service::server> aud_serv = std::make_unique<mmf_audio_server>(sys,
                        reinterpret_cast<mmf_dev_server *>(dev_serv.get()));

                    kernel_system *kern = sys->get_kernel_system();
                    kern->add_custom_server(dev_serv);
                    kern->add_custom_server(aud_serv);
                }
            }

            vita_service_trace("Before system properties");
            epoc::initialize_system_properties(sys, cfg);
            vita_service_trace("OK system properties");
            vita_service_trace("Before host app launch");
            init_symbian_app_launch_to_host_launch(sys);
            vita_service_trace("OK host app launch");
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
