/*
 * Copyright (c) 2019 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
 * (see bentokun.github.com/EKA2L1).
 * 
 * Initial contributor: pent0
 * Contributors:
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
#include <services/allocator.h>
#include <services/fbs/adapter/font_adapter.h>
#include <services/fbs/bitmap.h>
#include <services/fbs/compress_queue.h>
#include <services/fbs/font.h>
#include <services/fbs/font_atlas.h>
#include <services/fbs/font_store.h>
#include <services/framework.h>
#include <services/window/common.h>

#include <common/allocator.h>
#include <common/hash.h>

#include <drivers/graphics/common.h>

#include <atomic>
#include <array>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace eka2l1 {
    struct file;
    struct directory;

    using symfile = std::unique_ptr<file>;

    namespace drivers {
        class graphics_driver;
    }

    namespace epoc {
        // Before and in build 94, the multiple memory model still make it possible to directly return pointer, since
        // chunk address don't change with each process.
        // But since build 95, the flexible memory model comes in with multi-core, and chunk address may be different
        // with each process, so they use offset instead. This makes a huge change in FBS.
        // They should probably use offset from the beginning.
        constexpr std::uint16_t RETURN_POINTER_NOT_OFFSET_BUILD_LIMIT = 94;

        struct bitmapfont_base;
        struct open_font;
        struct open_font_info;

        bool does_client_use_pointer_instead_of_offset(fbscli *cli);
        std::string get_fbs_server_name_by_epocver(const epocver ver);
        void query_fbs_feature_support(fbs_server *serv, bool &support_current_display_mode, bool &support_dirty_bitmap);
    }

    enum fbs_opcode {
        fbs_init,
        fbs_shutdown,
        fbs_close,
        fbs_resource_count,
        fbs_num_typefaces,
        fbs_typeface_support,
        fbs_font_height_in_twips,
        fbs_font_height_in_pixels,
        fbs_add_font_store_file,
        fbs_install_font_store_file,
        fbs_remove_font_store_file,
        fbs_set_pixel_size_in_twips,
        fbs_get_font_by_id,
        fbs_font_dup,
        fbs_bitmap_create,
        fbs_bitmap_resize,
        fbs_bitmap_dup,
        fbs_bitmap_load,
        fbs_bitmap_default_alloc_fail,
        fbs_bitmap_default_mark,
        fbs_bitmap_default_mark_end,
        fbs_user_alloc_fail,
        fbs_user_mark,
        fbs_user_mark_end,
        fbs_heap_check,
        fbs_rasterize,
        fbs_face_attrib,
        fbs_has_character,
        fbs_set_default_glyph_bitmap_type,
        fbs_get_default_glyph_bitmap_type,
        fbs_font_name_alias,
        fbs_bitmap_compress,
        fbs_get_heap_sizes,
        fbs_nearest_font_design_height_in_twips,
        fbs_nearest_font_max_height_in_twips,
        fbs_nearest_font_design_height_in_pixels,
        fbs_nearest_font_max_height_in_pixels,
        fbs_shape_text,
        fbs_shape_delete,
        fbs_default_lang_for_metrics,
        fbs_set_twips_height,
        fbs_get_twips_height,
        fbs_compress,
        fbs_bitmap_bg_compress,
        fbs_unused1,
        fbs_set_system_default_typeface_name,
        fbs_get_all_bitmap_handles,
        fbs_mess_unused1,
        fbs_set_heap_fail,
        fbs_heap_count,
        fbs_set_heap_reset,
        fbs_set_heap_check,
        fbs_heap,
        fbs_mess_unused2,
        fbs_bitmap_clean,
        fbs_bitmap_load_fast,
        fbs_bitmap_notify_dirty,
        fbs_bitmap_cancel_notify_dirty,
        fbs_register_linked_typeface,
        fbs_fetch_linked_typeface,
        fbs_set_duplicate_fail,
        fbs_update_linked_typeface,
        fbs_get_font_table,
        fbs_release_font_table,
        fbs_get_glyph_outline,
        fbs_release_glyph_outline,
        fbs_get_glyphs,
        fbs_no_op,
        fbs_get_glyph_metrics,
        fbs_atlas_font_count,
        fbs_atlas_glyph_count,
        fbs_oogm_notification,
        fbs_get_glyph_cache_metrics,

        // Past the public TFbsMessage enum: Symbian^3 fbserv moves these CFbsBitmap
        // header mutations server-side, where stock Symbian does them in the client.
        fbs_bitmap_set_display_mode = 73,
        fbs_bitmap_set_size_in_twips = 74,
        fbs_bitmap_swap_width_height = 75
    };

    enum fbs_legacy_level {
        FBS_LEGACY_LEVEL_MORDEN = 0,
        FBS_LEGACY_LEVEL_EARLY_EKA2 = 1,
        FBS_LEGACY_LEVEL_SYMBIAN_92 = 2,
        FBS_LEGACY_LEVEL_KERNEL_TRANSITION = 3,
        FBS_LEGACY_LEVEL_EARLY_KERNEL_TRANSITION = 4,
        FBS_LEGACY_LEVEL_S60V1 = 5
    };

    enum class fbsobj_kind {
        font,
        bitmap
    };

    struct fbsobj : public epoc::ref_count_object {
        fbsobj_kind kind;

        explicit fbsobj(const fbsobj_kind kind)
            : kind(kind) {
        }

        ~fbsobj() override {
        }
    };

    class fbs_server;
    struct fbscli;

    struct fbsfont;

    struct fbscli : public service::typical_session {
        service::uid connection_id_{ 0 };
        epoc::notify_info dirty_nof_;

        bool support_dirty_bitmap{ true };
        bool support_current_display_mode{ true };

        epoc::open_font_glyph_v1_use_for_fbs *glyph_info_for_legacy_return_;
        address glyph_info_for_legacy_return_addr_;

        // Info is adjusted after this function to fit the spec
        epoc::bitmapfont_base *create_bitmap_open_font(epoc::open_font_info &info, epoc::font_spec_base &spec,
            kernel::process *font_user);

        template <typename T, typename Q>
        void fill_bitmap_information(T *bitmapfont, Q *of, epoc::open_font_info &info, epoc::font_spec_base &spec,
            kernel::process *font_user);

        void write_font_handle(service::ipc_context *ctx, fbsfont *font, const int index);

        explicit fbscli(service::typical_server *serv, const kernel::uid ss_id, epoc::version client_version);

        ~fbscli();

        void get_nearest_font(service::ipc_context *ctx);
        void load_bitmap(service::ipc_context *ctx);
        void load_bitmap_fast(service::ipc_context *ctx);
        void get_face_attrib(service::ipc_context *ctx);
        void duplicate_font(service::ipc_context *ctx);
        void duplicate_bitmap(service::ipc_context *ctx);
        void create_bitmap(service::ipc_context *ctx);
        void resize_bitmap(service::ipc_context *ctx);
        void set_bitmap_size_in_twips(service::ipc_context *ctx);
        void notify_dirty_bitmap(service::ipc_context *ctx);
        void cancel_notify_dirty_bitmap(service::ipc_context *ctx);
        void get_clean_bitmap(service::ipc_context *ctx);
        void rasterize_glyph(service::ipc_context *ctx);
        void background_compress_bitmap(service::ipc_context *ctx);
        void compress_bitmap(service::ipc_context *ctx);
        void num_typefaces(service::ipc_context *ctx);
        void typeface_support(service::ipc_context *ctx);
        void get_twips_height(service::ipc_context *ctx);
        void set_pixel_size_in_twips(service::ipc_context *ctx);
        void get_font_by_uid(service::ipc_context *ctx);
        void set_default_glyph_bitmap_type(service::ipc_context *ctx);
        void get_default_glyph_bitmap_type(service::ipc_context *ctx);
        void has_character(service::ipc_context *ctx);
        void add_font_file_store(service::ipc_context *ctx);
        void remove_font_file_store(service::ipc_context *ctx);
        void get_font_shaping(service::ipc_context *ctx);
        void delete_font_shaping(service::ipc_context *ctx);
        void get_font_table(service::ipc_context *ctx);
        void release_font_table(service::ipc_context *ctx);

        fbsbitmap *get_clean_bitmap(fbsbitmap *bmp);
        void load_bitmap_impl(service::ipc_context *ctx, file *source);

        void fetch(service::ipc_context *ctx) override;

        fbsfont *get_font_object(service::ipc_context *ctx);

        void snapshot_state(kernel::state_archive &ar) override;
    };

    struct fbsfont : public fbsobj {
        std::int32_t guest_font_offset;
        epoc::open_font_info of_info;
        fbs_server *serv;

        epoc::font_atlas atlas;
        std::vector<std::uint8_t*> shapings;

        struct tf_table_info {
            std::uint32_t offset;
            std::uint32_t length;
            std::int32_t ref_count = 0;
        };

        std::map<std::uint32_t, tf_table_info> font_tables;

        explicit fbsfont()
            : fbsobj(fbsobj_kind::font)
            , serv(nullptr) {
        }

        ~fbsfont() override;

        void snapshot_state(kernel::state_archive &ar) override;
        void on_retire() override;
        void on_discard() override;
    };

    struct fbsbitmap : public fbsobj {
    private:
        std::shared_ptr<void> lifetime_;

    public:
        epoc::bitwise_bitmap *bitmap_;
        fbs_server *serv_;
        bool shared_{ false };
        fbsbitmap *clean_bitmap;
        bool support_dirty_bitmap;
        epoc::notify_info compress_done_nof;

        std::uint32_t reserved_height_each_side_;

        explicit fbsbitmap(fbs_server *srv, epoc::bitwise_bitmap *bitmap, const bool shared,
            const bool support_dirty_bitmap, const std::uint32_t reserved_height_each_size = 0)
            : fbsobj(fbsobj_kind::bitmap)
            , bitmap_(bitmap)
            , serv_(srv)
            , shared_(shared)
            , clean_bitmap(nullptr)
            , support_dirty_bitmap(support_dirty_bitmap)
            , reserved_height_each_side_(reserved_height_each_size) {
        }

        ~fbsbitmap() override;

        void snapshot_state(kernel::state_archive &ar) override;
        void on_retire() override;
        void on_discard() override;

        std::shared_ptr<fbsbitmap> retain();
        fbsbitmap *final_clean();

        std::uint8_t *original_pointer(fbs_server *serv) {
            return bitmap_->data_block_pointer(serv) - bitmap_->byte_width_ * reserved_height_each_side_;
        }
    };

    struct fbsbitmap_cache_info {
        guest_path path;
        int bitmap_idx;
    };

    inline bool operator==(const fbsbitmap_cache_info &lhs, const fbsbitmap_cache_info &rhs) {
        return (lhs.path == rhs.path) && (lhs.bitmap_idx == rhs.bitmap_idx);
    }
}

namespace std {
    template <>
    struct hash<eka2l1::fbsbitmap_cache_info> {
        std::size_t operator()(eka2l1::fbsbitmap_cache_info const &info) const noexcept {
            std::size_t seed = 0x151A5151;

            eka2l1::common::hash_combine(seed, info.path);
            eka2l1::common::hash_combine(seed, info.bitmap_idx);

            return seed;
        }
    };
}

namespace eka2l1 {
    class io_system;

    namespace common {
        class ro_stream;
    }

    enum fbs_load_data_err {
        fbs_load_data_err_none,
        fbs_load_data_err_out_of_mem,
        fbs_load_data_err_invalid_arg,
        fbs_load_data_err_read_decomp_fail,
        fbs_load_data_err_small_bitmap
    };

    struct fbs_bitmap_data_info {
        eka2l1::vec2 size_;
        epoc::display_mode dpm_;
        epoc::bitmap_file_compression comp_;
        std::uint8_t *data_;
        std::size_t data_size_;

        explicit fbs_bitmap_data_info();
    };

    class fbs_server : public service::typical_server {
        friend struct fbscli;
        friend struct fbsfont;

        server_ptr fs_server;

        chunk_ptr shared_chunk;
        chunk_ptr large_chunk;

        mutex_ptr large_bitmap_access_mutex;

        std::uint8_t *base_shared_chunk;
        std::uint8_t *base_large_chunk;

        eka2l1::ptr<void> bmp_font_vtab;
        codeseg_ptr fntstr_seg;

        // Bytes the client library expects between a large bitmap's data offset and its pixels.
        std::uint32_t bitmap_data_header_size_ = 0;

        std::u16string default_system_font;

        std::unordered_map<fbsbitmap_cache_info, fbsbitmap *> shared_bitmaps;
        std::unordered_map<address, fbsbitmap *> rom_bitmaps_;

        std::unique_ptr<epoc::chunk_allocator> shared_chunk_allocator;
        std::unique_ptr<epoc::chunk_allocator> large_chunk_allocator;

        // The applist server loads registries (including their icon bitmaps) on a worker
        // thread pool, so create_bitmap()/free_bitmap() and the general/large data
        // allocators can be entered concurrently with the main HLE thread. The two chunk
        // allocators are plain host allocators with no internal locking, so guard every
        // mutation of them with this recursive mutex to avoid heap corruption.
        std::recursive_mutex allocator_lock_;

        std::unique_ptr<compress_queue> compressor;
        std::unique_ptr<std::thread> compressor_thread;

        epoc::open_font_session_cache_list *session_cache_list;
        epoc::open_font_session_cache_link *session_cache_link;

        epoc::font_store persistent_font_store;

        std::array<std::uint32_t, 256> palette_256_{};

        void load_fonts(eka2l1::io_system *io);
        void load_custom_fonts(const host_path &storage);
        void load_linked_fonts(eka2l1::io_system *io);

        std::atomic<service::uid> connection_id_counter{ 0x1234 }; // Easier to debug

        service::normal_object_container font_obj_container; ///< Specifically storing fonts

        eka2l1::vec2 pixel_size_in_twips;
        epoc::glyph_bitmap_type default_glyph_bitmap_type;

    protected:
        void load_fonts_from_directory(eka2l1::io_system *io, eka2l1::directory *dir);
        void load_linked_fonts_from_directory(eka2l1::io_system *io, const guest_path &fonts_folder_path);
        void initialize_server();

        bool add_font(common::ro_stream &stream, const std::string &name, const bool user_font = false);
        bool add_single_font(eka2l1::io_system *io, const guest_path &path);

    public:
        explicit fbs_server(eka2l1::system *sys);
        ~fbs_server() override;

        service::uid init();

        void snapshot_state(kernel::state_archive &ar) override;

        /**
         * \brief   Resolve the Color256 table from the ROM's palette or GDI library.
         *
         * Call once drive Z is mounted; until then the version-based table is used.
         */
        void initialize_palette();

        const std::array<std::uint32_t, 256> &palette_256() const {
            return palette_256_;
        }

        void connect(service::ipc_context &context) override;

        /**
         * @brief       Check if a bitmap is considered to be large bitmap.
         * 
         * For legacy level 2 or lower server, the size of compressed must be larger or equal to 2^12 to be consider large.
         * For newer legacy level, this is always true.
         * 
         * @returns     True if it's large.
         */
        bool is_large_bitmap(const std::uint32_t compressed_size) const;

        /**
         * \brief  Create a new empty bitmap.
         * 
         * \param  info           Bitmap creation info struct.
         * \param  alloc_data     If true, bitmap data will be allocated right away.
         * \param  support_dirty  True if this bitmap supports clean variant. For backwards compatibility.
         * 
         * \returns Bitmap object. The ID of bitmap is the server handle.
         * 
         * \see    free_bitmap
         */
        fbsbitmap *create_bitmap(fbs_bitmap_data_info &info, const bool alloc_data = true, const bool support_current_display_mod_flag = true,
            const bool support_dirty = true);

        /**
         * \brief   Get the bitmap a client uses in place from ROM.
         *
         * CFbsBitmap::Handle() of such a bitmap is the address of its CBitwiseBitmap,
         * which the server and the window server must accept like a normal handle.
         *
         * \returns The bitmap, or nullptr if the address is not a ROM bitmap.
         */
        fbsbitmap *get_rom_bitmap(const address addr);

        /**
         * \brief   Turn an NVG extended bitmap into a plain raster one, in place.
         *
         * Replaces the vector data in the shared region with rendered pixels in the
         * bitmap's own display mode and clears the extended UID, so guest code that
         * blits the bitmap itself gets pixels instead of the compressed commands.
         *
         * \param   bmp The server bitmap object.
         * \returns True if the bitmap was an NVG one and has been rasterised.
         */
        bool rasterize_nvg_bitmap(fbsbitmap *bmp);

        /**
         * \brief   Free a bitmap object.
         * 
         * The function frees bitmap pixels and allocated object from the server's heap.
         * 
         * It will fail if the object is still being referenced by some forces, meaning, if the object
         * reference count is bigger than 0, the function will fail.
         * 
         * \param   bmp The server bitmap object.
         * \returns True if success.
         * 
         * \see     create_bitmap
         */
        bool free_bitmap(fbsbitmap *bmp);

        /**
         * @brief   Get the legacy level of FBS we are working on.
         * 
         * - Level 0 (FBS_LEGACY_LEVEL_MORDEN): Morden FBS, no large bitmap. 
         * - Level 1 (FBS_LEGACY_LEVEL_EARLY_EKA2): Large bitmap flag is available.
         * - Level 2 (FBS_LEGACY_LEVEL_KERNEL_TRANSITION): Large bitmap flag is not available, but current display mode flag is available
         * - Level 3 (FBS_LEGACY_LEVEL_S60V1): Bitwise bitmap flag is replaced with the display mode of the bitmap (persistent across use).
         *            Dirty bitmap is non-existent concept.
         * 
         * @returns Legacy level of FBS.
         */
        int legacy_level() const;

        drivers::graphics_driver *get_graphics_driver();

        fbsfont *look_for_font_with_address(const eka2l1::address addr);

        std::uint8_t *get_shared_chunk_base() const {
            return base_shared_chunk;
        }

        std::uint8_t *get_large_chunk_base() const {
            return base_large_chunk;
        }

        std::uint8_t *get_large_chunk_pointer(const std::uint64_t start_offset) const {
            return base_large_chunk + start_offset;
        }

        ptr<std::uint8_t> host_ptr_to_guest_general_data(void *ptr) {
            return shared_chunk->base(nullptr) + static_cast<std::uint32_t>(reinterpret_cast<std::uint8_t *>(ptr) - base_shared_chunk);
        }

        void *guest_general_data_to_host_ptr(ptr<std::uint8_t> addr) {
            return base_shared_chunk + (addr.ptr_address() - shared_chunk->base(nullptr).ptr_address());
        }

        std::int32_t host_ptr_to_guest_shared_offset(void *ptr) {
            return static_cast<std::int32_t>(reinterpret_cast<std::uint8_t *>(ptr) - base_shared_chunk);
        }

        /**
         * @brief   Get the number of bytes readable from a host pointer that lives in
         *          the shared or large bitmap chunk.
         *
         * Bitmap headers sit in guest-writable memory, so sizes derived from them can
         * claim more data than the backing chunk actually commits. Use this to bound
         * host-side reads of bitmap data.
         *
         * @returns Bytes readable up to the containing chunk's committed end, or zero
         *          if the pointer belongs to neither chunk. All bitmap pixels are
         *          allocated from one of the two, so a pointer that is in neither is
         *          not something the host may read at all.
         */
        std::size_t readable_bytes_from(const std::uint8_t *ptr) const;

        template <typename T>
        void destroy_bitmap_font(T *bitmapfont);

        /**
         * \brief Load image data to large chunk.
         * 
         * Normally it's compressed as it is in the source MBM file, but in circumstances where the legacy system
         * forces it to be unable to compress as it is, the data will be decompressed.
         * 
         * In that case upper, the size parameter will be assigned with uncompressed size. Normally it will be 0.
         * 
         * \param mbmf_         The MBM file stream
         * \param idx_          Index of the bitmap in MBM. Index base is 0.
         * \param size_         Reference variable to assign the new size in case the data is decompressed.
         * \param err_code      Pointer to integer which will holds error code. Must not be null.
         * 
         * \return Pointer to the data.
         */
        void *load_data_to_rom(loader::mbm_file &mbmf_, const std::size_t idx_, std::size_t &size_decomp, int *err_code);

        /*! \brief Use to Allocate structure from server side.
         *
         * Symbian usually avoids sending struct that usually changes its structure
         * to preserve compatibility. Especially, struct with vtable should be avoided.
         * 
         * Using a shared global chunk, this could be solved someway.
        */
        void *allocate_general_data_impl(const std::size_t s);

        // General...
        bool free_general_data_impl(const void *ptr);

        /**
         * \brief Use to allocate large data such as bitmap (font bitmap, raw bitmap, etc...).
         * 
         * \param     s Size of data to be allocated.
         * \returns   Pointer to the large data if memory is efficient.   
         */
        void *allocate_large_data(const std::size_t s);

        /**
         * \brief    Free the large data pointer.
         * \returns  True on success.
         */
        bool free_large_data(const void *ptr);

        /**
         * \brief    Allocate pixel storage for a bitmap in the large chunk.
         *
         * Reserves bitmap_data_header_size() bytes in front of the returned pointer.
         */
        void *allocate_bitmap_pixels(const std::size_t s);

        std::uint32_t bitmap_data_header_size() const {
            return bitmap_data_header_size_;
        }

        /*! \brief Use to Allocate structure from server side.
         *
         * Symbian usually avoids sendings struct that usually changes its structure
         * to preserve compability. Especially, struct with vtable should be avoided.
         * 
         * Using a shared global chunk, this could be solved someway.
        */
        template <typename T, typename... Args>
        T *allocate_general_data(Args... construct_args) {
            const std::lock_guard<std::recursive_mutex> guard(allocator_lock_);
            return shared_chunk_allocator->allocate_struct<T>(construct_args...);
        }

        /**
         * \brief   Get a font by its ID.
         * 
         * \param   id The ID of the font.
         * \returns Pointer to the font object if it exists.
         */
        fbsfont *get_font(const service::uid id);

        bool is_heap_busy();
        void spin_wait_heap(const std::uint32_t max_times = 200);

        template <typename T>
        bool free_general_data(const T *dat) {
            return free_general_data_impl(dat);
        }

        eka2l1::vec2 get_pixel_size_in_twips() const {
            return pixel_size_in_twips;
        }

        void set_pixel_size_in_twips(const eka2l1::vec2 &new_pixel_size_in_twips) {
            pixel_size_in_twips = new_pixel_size_in_twips;
        }

        epoc::glyph_bitmap_type get_default_glyph_bitmap_type() const {
            return default_glyph_bitmap_type;
        }

        void set_default_glyph_bitmap_type(const epoc::glyph_bitmap_type new_value) {
            default_glyph_bitmap_type = new_value;
        }
    };
}

namespace eka2l1::epoc {
    bool does_client_use_pointer_instead_of_offset(fbscli *cli);
    std::string get_fbs_server_name_by_epocver(const epocver ver);
}
