/*
 * Copyright (c) 2019 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project.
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

#pragma once

#include <common/configure.h>
#include <common/path_types.h>
#include <common/platform.h>
#include <config/options.inl>

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace eka2l1 {
    static constexpr const char *LOG_FILTER_NORMAL_USE_PRESET = "*:trace Emulated.Stdout:off Service.EFsrv:warn Service.Cenrep:off Kernel:Warn Service.Track:error";
    static constexpr const char *LOG_FILTER_DEBUG_PRESET = "*:trace";
}

namespace eka2l1::config {
    using host_map = std::map<std::string, std::string>;
    struct host_target {
        std::string hostname;
        std::optional<std::uint16_t> port;

        bool operator==(const host_target &other) const {
            return hostname == other.hostname && port == other.port;
        }
    };
    std::string normalize_host_name(std::string name);
    bool valid_host_name(const std::string &name);
    bool valid_host_pattern(const std::string &pattern);
    bool numeric_host_address(const std::string &address);
    bool valid_host_target(const std::string &target);
    std::optional<host_target> parse_host_target(const std::string &target);
    static constexpr const char *KEYBIND_TYPE_KEY = "key";
    static constexpr const char *KEYBIND_TYPE_CONTROLLER = "controller";
    static constexpr const char *KEYBIND_TYPE_MOUSE = "mouse";
    static constexpr const char *KEYBIND_DEFAULT_FILE = "keybind.yml";

#if BUILD_FOR_USER
    static constexpr const char *DEFAULT_LOG_FILTERING = eka2l1::LOG_FILTER_NORMAL_USE_PRESET;
#else
    static constexpr const char *DEFAULT_LOG_FILTERING = eka2l1::LOG_FILTER_DEBUG_PRESET;
#endif

    enum screen_buffer_sync_option {
        screen_buffer_sync_option_preferred = 0,            ///< Let emulator chooses what platforms should it performed
        screen_buffer_sync_option_off = 1,                  ///< Sync is turned off permanently.
        screen_buffer_sync_option_on = 2                    ///< Sync is turned on permanently.
    };

    enum midi_backend_type {
        MIDI_BACKEND_TSF = 0,
        MIDI_BACKEND_MINIBAE = 1
    };

    screen_buffer_sync_option get_screen_buffer_sync_option_from_string(std::string str);
    const char *get_string_from_screen_buffer_sync_option(const screen_buffer_sync_option opt);

    struct keybind {
        struct {
            std::string type; // one of "key", "controller"
            union {
                std::uint32_t keycode;
                struct {
                    int controller_id;
                    int button_id;
                } button;
            } data;
        } source;
        std::uint32_t target; // target keycode
    };

    struct keybind_profile {
        std::vector<keybind> keybinds;

        void serialize(const host_path &file = host_path(KEYBIND_DEFAULT_FILE));
        void deserialize(const host_path &file = host_path(KEYBIND_DEFAULT_FILE));
    };

    struct friend_address {
        std::string addr_;
        std::uint32_t port_;
    };

#if EKA2L1_PLATFORM(IOS)
    inline constexpr const char *default_cpu_backend = "ekalynx";
#else
    inline constexpr const char *default_cpu_backend = "dynarmic";
#endif

    struct state {
        float ui_scale{ 1.0 };
        host_path bkg_path;
        host_path font_path;

        bool log_read{ false };
        bool log_write{ false };
        bool log_svc{ false };
        bool log_ipc{ false };
        bool log_passed{ false };
        bool log_exports{ false };

        std::string cpu_backend{ default_cpu_backend };
        // JIT requires an explicit opt-in regardless of the selected interpreter.
        bool ios_use_jit{ false };
        // iOS emulator thread QoS: "high-performance" (user-initiated) or
        // "balanced" (default).
        std::string ios_performance_mode{ "balanced" };
        int device{ 0 };
        int language{ -1 };
        int emulator_language{ -1 };
        int audio_master_volume{ 100 };

        bool enable_gdbstub{ false };
        int gdb_port{ 24689 };
        int internet_bluetooth_port{ 35689 };

        host_path storage{ "data" }; // Set this to dot, avoid making it absolute

        bool enable_srv_rights{ true };
        bool enable_srv_sa{ true };
        bool enable_srv_drm{ true };

        // Set by a frontend before set_device(). Full ROM startup owns the UI
        // services that the normal app-launch path receives from HLE.
        // Deliberately transient: it describes the current session, not a
        // persisted user preference.
        bool native_phone_boot{ false };
        bool boot_fast_handoff{ false };

        bool fbs_enable_compression_queue{ false };
        bool enable_btrace{ false };

        bool stop_warn_touch_disabled{ false };
        bool dump_imb_range_code{ false };
        bool hide_mouse_in_screen_space{ false };
        bool nearest_neighbor_filtering{ true };
        bool integer_scaling{ true };
        bool cpu_load_save{ true };
        bool mime_detection{ true };

        std::atomic<bool> stepping{ false };
        std::string rtos_level;

        bool ui_new_style{ true };
        bool svg_icon_cache_reset{ false };
        bool report_mmfdev_underflow{ false };
        // Exploration-only: run the ROM's own boot sequence (startup.exe) after the device is
        // ready, so the S60 UI stack can be observed. Off by default; the normal boot path is
        // byte-for-byte the same when it stays off.
        bool boot_startup_sequence{ false };
        // Which ROM executable the exploration starts. Kept configurable because the real boot
        // entry on a given ROM is an open question the exploration answers with logs.
        std::string boot_startup_entry{ "startup.exe" };
        bool disable_display_content_scale { false };
        bool enable_hw_gles1 { true };
        bool hide_system_apps { true };

        keybind_profile keybinds;

        std::string imei{ DEFAULT_IMI };
        std::string mmc_id{ DEFAULT_MMC_ID };
        std::string current_keybind_profile{ "default" };
        std::string screen_buffer_sync_string{ "preferred" };
        std::string device_display_name{ "EKA2L1" };
        std::string midi_backend_string{ "tsf" };
        host_path hsb_bank_path{ "resources/defaultbank.hsb" };
        host_path sf2_bank_path{ "resources/defaultbank.sf2" };
        std::string log_filter{ DEFAULT_LOG_FILTERING };
        std::string bt_central_server_url{ "btnetplay.12z1.com" };
        host_map hosts;
        host_path background_image{ "" };

        screen_buffer_sync_option screen_buffer_sync{ screen_buffer_sync_option_preferred };
        midi_backend_type midi_backend{ MIDI_BACKEND_TSF };

        std::atomic<std::uint32_t> display_background_color{ 0xFFD0D0D0 };
        std::vector<friend_address> friend_addresses;

        std::uint32_t btnet_port_offset{ 15000 };
        bool enable_upnp{ true };
		std::string btnet_password;
		std::uint32_t btnet_discovery_mode{ 0 };
        bool extensive_logging{ false };
        int background_image_opacity{ 255 };
        bool background_image_keep_aspect{ false };
        int screen_scale_ratio{ 100 };

        std::string current_mmc_id;

        void serialize(const bool with_bindings = true);
        void deserialize(const bool with_bindings = true);
        std::optional<host_target> host_override(const std::string &hostname) const;
    };
}
