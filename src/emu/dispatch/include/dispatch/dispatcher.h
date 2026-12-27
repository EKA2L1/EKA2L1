/*
 * Copyright (c) 2020 EKA2L1 Team.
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

#include <common/path_types.h>
#include <cstdint>

#include <dispatch/management.h>
#include <dispatch/libraries/egl/def.h>

#include <drivers/audio/clip_writer.h>
#include <drivers/audio/dsp.h>
#include <drivers/audio/player.h>
#include <drivers/audio/stream.h>
#include <drivers/camera/camera.h>
#include <dispatch/video.h>
#include <dispatch/hui.h>
#include <dispatch/tls.h>
#include <dispatch/tone.h>

#include <drivers/itc.h>

#include <utils/des.h>
#include <utils/reqsts.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include <map>

// Foward declarations
namespace eka2l1 {
    class window_server;
    class kernel_system;
    class memory_system;
    class system;
    class ntimer;

    namespace kernel {
        class chunk;
        class process;
    }

    namespace hle {
        class lib_manager;
    }

    namespace epoc {
        struct screen;
    }
}

namespace eka2l1::dispatch {
    struct patch_info;
    struct dsp_epoc_audren_sema;
    struct dsp_manager;

    enum dsp_medium_type {
        DSP_MEDIUM_TYPE_EPOC_STREAM = 0,
        DSP_MEDIUM_TYPE_EPOC_PLAYER = 1,
        DSP_MEDIUM_TYPE_EPOC_TONE = 2
    };

    enum camera_image_stack_type {
        CAMERA_IMAGE_STACK_CAPTURE_IMAGE,
        CAMERA_IMAGE_STACK_VIEWFINDER_FRAME
    };

    struct dsp_medium_state {
        epoc::notify_info notify_;
        drivers::finish_callback notify_callback_;
        std::uint32_t volume_ = 0;
        bool playing_ = false;

        // Streams
        std::uint32_t freq_ = 0;
        std::uint32_t channels_ = 0;
        drivers::four_cc format_ = 0;
        std::uint64_t samples_played_ = 0;
        std::uint64_t samples_copied_ = 0;

        // Players
        std::string source_url_;
        std::shared_ptr<epoc::rw_des_stream> source_buffer_;
        std::uint64_t source_id_ = 0;
        std::uint64_t position_us_ = 0;
        std::uint32_t repeat_times_ = 0;
        std::uint32_t trailing_silence_us_ = 0;

        // Tones
        tone_program program_;
        std::int32_t tone_repeats_ = 0;
        std::uint64_t tone_trailing_silence_us_ = 0;
        std::int32_t dtmf_tone_on_us_ = 0;
        std::uint32_t dtmf_tone_off_us_ = 0;
        std::uint32_t dtmf_pause_us_ = 0;
        std::uint32_t play_generation_ = 0;
    };

    struct dsp_medium {
    protected:
        dsp_manager *manager_;
        std::uint32_t logical_volume_;

        dsp_medium_type type_;

        // Unique ID of the process that created this medium, so that everything it owns can
        // be torn down when it dies without running its guest destructors. Stored as an ID
        // rather than a pointer: the process object may already be gone by then.
        std::uint64_t owner_process_id_;

    public:
        explicit dsp_medium(dsp_manager *manager, dsp_medium_type type);
        virtual ~dsp_medium() {}

        void owner_process_id(const std::uint64_t id) {
            owner_process_id_ = id;
        }

        std::uint64_t owner_process_id() const {
            return owner_process_id_;
        }

        virtual std::uint32_t volume() const {
            return logical_volume_;
        }

        dsp_medium_type type() const {
            return type_;
        }

        virtual std::uint32_t max_volume() const = 0;
        virtual void volume(const std::uint32_t volume) = 0;

        virtual void save_state(dsp_medium_state &state) = 0;

        // The output must be suspended.
        virtual void restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) = 0;

        // Falls silent and forgets the guest's request; a snapshot may still bring the medium back.
        virtual void retire() = 0;
    };

    struct dsp_epoc_stream : public dsp_medium {
        std::unique_ptr<drivers::dsp_stream> ll_stream_;
        epoc::notify_info copied_info_;

        std::mutex lock_;

        explicit dsp_epoc_stream(std::unique_ptr<drivers::dsp_stream> &stream, dsp_manager *manager);
        ~dsp_epoc_stream() override;

        void save_state(dsp_medium_state &state) override;
        void restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) override;
        void retire() override;

        void volume(const std::uint32_t volume) override;
        std::uint32_t max_volume() const override;

        std::uint32_t volume() const override {
            return dsp_medium::volume();
        }
    };

    enum dsp_epoc_player_flags {
        dsp_epoc_player_flags_prepare_play_when_queue = 1 << 0
    };

    struct dsp_epoc_player : public dsp_medium {
    public:
        std::shared_ptr<epoc::rw_des_stream> custom_stream_;
        std::unique_ptr<drivers::player> impl_;

        // Empty when the source is the custom stream. The ID changes each time a source is opened.
        std::string source_url_;
        std::uint64_t source_id_ = 0;

        std::uint32_t flags_;

        std::uint32_t stored_repeat_times;
        std::uint32_t stored_trailing_silence_us;

        std::uint64_t last_position_query_us_ = 0;

        // The clip a recorder utility opened; its format applies to the destination settings.
        std::unique_ptr<drivers::clip_writer> record_clip_;
        host_path record_clip_path_;

        std::unique_ptr<drivers::audio_input_stream> record_stream_;
        std::mutex record_lock_;
        std::vector<std::int16_t> pending_samples_;
        std::uint64_t recorded_frame_count_ = 0;

        explicit dsp_epoc_player(dsp_manager *manager, const std::uint32_t init_flags);
        ~dsp_epoc_player() override;

        bool open_url(drivers::audio_driver *driver, const std::string &url);
        bool open_buffer(drivers::audio_driver *driver, const std::shared_ptr<epoc::rw_des_stream> &buffer);

        void save_state(dsp_medium_state &state) override;
        void restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) override;
        void retire() override;

        bool open_record_clip(const eka2l1::host_path &file_path);

        // Captured audio is encoded as it is flushed; the guest watches the clip grow to estimate free space.
        bool start_recording(drivers::audio_driver *driver, const eka2l1::host_path &file_path);
        bool flush_recording();
        bool stop_recording();
        bool is_recording() const {
            return record_stream_ != nullptr;
        }

        std::uint64_t recorded_duration_us();

        void volume(const std::uint32_t volume) override;
        std::uint32_t max_volume() const override;

        std::uint32_t volume() const override {
            return dsp_medium::volume();
        }
    };

    struct dsp_epoc_tone : public dsp_medium {
        tone_program program_;
        std::int32_t repeats_ = 0;
        std::uint64_t trailing_silence_us_ = 0;

        // DevSound's defaults (CMMFDevSoundSvrImp).
        std::int32_t dtmf_tone_on_us_ = 250000;
        std::uint32_t dtmf_tone_off_us_ = 50000;
        std::uint32_t dtmf_pause_us_ = 250000;

        std::unique_ptr<tone_generator> generator_;
        std::unique_ptr<drivers::audio_output_stream> stream_;

        epoc::notify_info done_info_;

        // Identifies the play a scheduled completion belongs to.
        std::uint32_t play_generation_ = 0;

        explicit dsp_epoc_tone(dsp_manager *manager);
        ~dsp_epoc_tone() override;

        void save_state(dsp_medium_state &state) override;
        void restore_state(const dsp_medium_state &state, drivers::audio_driver *driver) override;
        void retire() override;

        // Sound is best effort: without an output stream the tone still lasts as long, silently.
        void play(drivers::audio_driver *driver);
        void stop();

        void volume(const std::uint32_t volume) override;

        std::uint32_t max_volume() const override {
            return 10;
        }

        std::uint32_t volume() const override {
            return dsp_medium::volume();
        }
    };

    struct host_state {
        // Slots of the manager, and what each held medium was doing
        std::vector<std::shared_ptr<dsp_medium>> mediums_;
        std::vector<dsp_medium_state> medium_states_;

        std::map<std::uint32_t, epoc::notify_info> videos_;
        std::map<std::uint64_t, epoc::notify_info> vsyncs_;
    };

    struct dsp_epoc_audren_sema {
        std::atomic<std::int64_t> own_;

    public:
        explicit dsp_epoc_audren_sema();

        bool destroy() const;

        // Argument reserved
        void acquire(void * /* owner */);
        void release(void * /* owner */);
    };

    struct dsp_manager {
    private:
        std::unique_ptr<dsp_epoc_audren_sema> audren_sema_;
        object_manager<dsp_medium> mediums_;

    public:
        explicit dsp_manager();

        object_manager<dsp_medium>::handle add_object(std::unique_ptr<dsp_medium> &obj) {
            return mediums_.add_object(obj);
        }

        template <typename T>
        T *get_object(const object_manager<dsp_medium>::handle handle) {
            dsp_medium *medium = mediums_.get_object(handle);
            if (!medium) {
                return nullptr;
            }

            if constexpr (std::is_same_v<T, dsp_epoc_stream>) {
                if (medium->type() != DSP_MEDIUM_TYPE_EPOC_STREAM) {
                    return nullptr;
                }
            }

            if constexpr (std::is_same_v<T, dsp_epoc_player>) {
                if (medium->type() != DSP_MEDIUM_TYPE_EPOC_PLAYER) {
                    return nullptr;
                }
            }

            if constexpr (std::is_same_v<T, dsp_epoc_tone>) {
                if (medium->type() != DSP_MEDIUM_TYPE_EPOC_TONE) {
                    return nullptr;
                }
            }

            return reinterpret_cast<T *>(medium);
        }

        bool remove_object(const object_manager<dsp_medium>::handle handle) {
            if (dsp_medium *medium = mediums_.get_object(handle)) {
                medium->retire();
            }

            return mediums_.remove_object(handle);
        }

        /**
         * \brief   Take every medium a process owns out of the manager, without destroying them.
         *
         * \param   process_id  Unique ID of the owning process.
         * \param   out         Vector the detached mediums are appended to.
         */
        void detach_objects_of_process(const std::uint64_t process_id,
            std::vector<std::shared_ptr<dsp_medium>> &out) {
            mediums_.detach_objects_if([process_id](const dsp_medium &medium) {
                return medium.owner_process_id() == process_id;
            }, out);
        }

        std::vector<std::shared_ptr<dsp_medium>> mediums() {
            return mediums_.objects();
        }

        void mediums(const std::vector<std::shared_ptr<dsp_medium>> &objs) {
            mediums_.objects(objs);
        }

        dsp_epoc_audren_sema *audio_renderer_semaphore() {
            return audren_sema_.get();
        }

        void shutdown() {
            mediums_.clear();
        }
    };

    class screen_post_transferer {
    private:
        struct screen_post_source_info {
            drivers::handle transfer_texture_;
            eka2l1::vec2 transfer_texture_size_;
            std::int32_t format_;
        };

        std::vector<screen_post_source_info> infos_;
        std::map<std::uint64_t, epoc::notify_info> vsync_notifies_;
        std::uint64_t next_vsync_notify_id_ = 0;
        int vsync_notify_event_;
        
        std::mutex lock_;
        ntimer *timing_;

    public:
        void complete_notify(const std::uint64_t id);

        void construct(ntimer *timing);
        void destroy(drivers::graphics_driver *drv);

        void wait_vsync(std::uint64_t delay_us, epoc::notify_info &info);
        void cancel_wait_vsync(const epoc::notify_info &info);

        std::map<std::uint64_t, epoc::notify_info> vsync_notifies();
        void vsync_notifies(const std::map<std::uint64_t, epoc::notify_info> &notifies);

        drivers::handle transfer_data_to_texture(drivers::graphics_driver *drv, drivers::graphics_command_builder &builder,
            std::int32_t screen_index, std::uint8_t *data, eka2l1::vec2 size, std::int32_t format);
    };

    struct epoc_camera {
        static constexpr std::size_t QUEUE_MAX_PENDING = 5;

        epoc::notify_info done_frame_viewfinder_notify_;
        epoc::notify_info done_image_capture_notify_;
        drivers::camera::info cached_info_;

        std::array<std::vector<char>, QUEUE_MAX_PENDING> received_viewfinder_frame_;
        std::vector<char> received_image_capture_;
        std::int32_t current_frame_index_;
        bool image_capture_taken_;

        std::map<drivers::camera::frame_format, std::vector<eka2l1::vec2>> cached_frame_sizes_;
        std::unique_ptr<drivers::camera::instance> impl_;

        std::mutex lock_;

        explicit epoc_camera(std::unique_ptr<drivers::camera::instance> &camera)
            : impl_(std::move(camera))
            , current_frame_index_(-1)
            , image_capture_taken_(true) {
        }
    };

    struct dispatcher {
    private:
        kernel::chunk *trampoline_chunk_;
        kernel::chunk *static_data_chunk_;

        hle::lib_manager *libmngr_;
        memory_system *mem_;
        kernel_system *kern_;

        std::uint32_t trampoline_allocated_;
        std::uint32_t static_data_allocated_;

        dsp_manager dsp_manager_;
        screen_post_transferer post_transferer_;
        std::unique_ptr<egl_controller> egl_controller_;
        ehui_controller hui_controller_;
        tls_controller tls_controller_;

        std::map<std::uint32_t, address> static_string_addrs_;
        std::map<std::string, address> symbol_lookup_;
        address window_attach_stub_ = 0;

        bool graphics_string_added_;

        // Mediums whose owner process died, waiting to be destroyed on the emulation thread.
        // See on_process_exit() for why the destruction can not happen where they are orphaned.
        std::vector<std::shared_ptr<dsp_medium>> mediums_pending_destroy_;
        std::mutex mediums_pending_destroy_lock_;
        std::atomic<bool> has_mediums_pending_destroy_;

        // Players whose done-notification the audio render thread could not complete because
        // the kernel lock was taken. See defer_player_notify().
        std::vector<std::uint32_t> players_notify_deferred_;
        std::mutex players_notify_deferred_lock_;
        std::atomic<bool> has_players_notify_deferred_;

        // Streams whose buffer-ready notification the audio render thread could not complete
        // because the kernel lock was taken. See defer_stream_buffer_notify().
        std::vector<std::uint32_t> streams_notify_deferred_;
        std::mutex streams_notify_deferred_lock_;
        std::atomic<bool> has_streams_notify_deferred_;

        std::size_t process_exit_callback_handle_;

        void on_process_exit(kernel::process *pr);

        // Deliver the handed-over notifications. The kernel lock must already be held.
        void complete_deferred_player_notifies_locked();
        void complete_deferred_stream_notifies_locked();

    public:
        window_server *winserv_;
        ntimer *timing_;

        // Well, we gonna share it anyway... So as well as just make it public.
        object_manager<epoc_video_player> video_player_container_;
        object_manager<epoc_camera> cameras_;

        explicit dispatcher(kernel_system *kern, ntimer *timing);
        ~dispatcher();

        void set_graphics_driver(drivers::graphics_driver *driver);
        void shutdown(drivers::graphics_driver *driver);

        bool patch_libraries(const guest_path &path, const patch_info *patches,
            const std::size_t patch_count);

        void resolve(eka2l1::system *sys, const std::uint32_t function_ord);
        void update_all_screens(eka2l1::system *sys);

        /**
         * \brief   Destroy the objects orphaned by processes that exited, and deliver the guest
         *          audio notifications the render thread had to hand over.
         *
         * Must be called from the emulation thread, with no kernel lock held.
         */
        void flush_pending_teardown();

        /**
         * \brief   Hand a player's done-notification over to the emulation thread.
         *
         * The audio backend fires the play-done callback on its own render thread, and that
         * thread must never block on the kernel lock: a guest thread stops or destroys a player
         * from a dispatch call that runs under the kernel lock, and the host stop waits for the
         * render callback in flight. Completing the notification from there would deadlock the
         * two. The emulation thread completes whatever request the player has armed by then,
         * which is what the render thread would have completed had it been able to take the
         * lock right away.
         */
        void defer_player_notify(const std::uint32_t player_handle);

        /**
         * \brief   Hand a DSP stream's buffer-ready notification over to the emulation thread.
         *
         * Same constraint as defer_player_notify(): the render thread can not block on the
         * kernel lock. Dropping the notification instead and retrying on the next render
         * callback is what starves a streaming guest - the retry only comes one hardware
         * buffer later, and under the dispatch traffic of a busy title the lock is taken often
         * enough that several retries in a row miss, which drains the ring buffer.
         */
        void defer_stream_buffer_notify(const std::uint32_t stream_handle);

        // Kernel lock held, emulation frozen. The restore follows the kernel's own.
        host_state save_host_state();
        void restore_host_state(const host_state &state, drivers::audio_driver *driver);

        // Same conditions. Null if what the guest runs can't be captured.
        std::shared_ptr<egl_snapshot> save_graphics();

        dsp_manager &get_dsp_manager() {
            return dsp_manager_;
        }

        screen_post_transferer &get_screen_post_transferer() {
            return post_transferer_;
        }

        egl_controller &get_egl_controller() {
            return *egl_controller_;
        }

        ehui_controller &get_hui_controller() {
            return hui_controller_;
        }

        tls_controller &get_tls_controller() {
            return tls_controller_;
        }

        address add_static_string(const std::uint32_t key, const std::string &value);
        address retrieve_static_string(const std::uint32_t key);
        address lookup_dispatcher_function_by_symbol(const char *symbol);

        // Guest code that calls REglWindowBase::SetBackgroundSurface with the frame
        // eglCreateWindowSurface pushed, then returns through the given dispatch function.
        address window_attach_stub(const std::uint32_t done_function);
    };
}
