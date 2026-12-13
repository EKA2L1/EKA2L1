/*
 * Copyright (c) 2018 EKA2L1 Team.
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

#include <common/path_types.h>
#include <common/algorithm.h>
#include <common/armemitter.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/ini.h>
#include <common/log.h>
#include <common/path.h>
#include <common/random.h>

#include <kernel/common.h>
#include <kernel/libmanager.h>
#include <kernel/reg.h>

#include <common/configure.h>
#include <config/config.h>

#include <loader/e32img.h>
#include <loader/romimage.h>
#include <mem/page.h>
#include <utils/dll.h>
#include <utils/err.h>
#include <vfs/vfs.h>

#include <kernel/codeseg.h>
#include <kernel/kernel.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string_view>

namespace eka2l1::hle {
    static std::array<std::u16string, 2> LDD_SKIP_LOAD_LIST = {
        u"VideoDriver.LDD",
        u"EKeyb.LDD"
    };

    // Given relocation entries, relocate the code and data
    static bool build_relocation_list(const std::vector<loader::e32_reloc_entry> &entries, std::vector<std::uint64_t> &relocation_list, const loader::relocate_section sect) {
        for (std::uint32_t i = 0; i < entries.size(); i++) {
            const loader::e32_reloc_entry &entry = entries[i];

            for (const auto &rel_info : entry.rels_info) {
                // Get the lower 12 bit for virtual_address
                const std::uint32_t virtual_addr = entry.base + (rel_info & 0x0FFF);
                loader::relocation_type rel_type = static_cast<loader::relocation_type>(rel_info & 0xF000);

                relocation_list.push_back((virtual_addr) | (static_cast<std::uint64_t>(rel_type) << 32) | (static_cast<std::uint64_t>(sect) << 48));
            }
        }

        return true;
    }

    static bool build_relocation_list(std::vector<std::uint64_t> &relocation_list, loader::e32img *img) {
        if (!build_relocation_list(img->code_reloc_section.entries, relocation_list, loader::relocate_section::relocate_section_text)) {
            return false;
        }

        if ((img->header.bss_size) || (img->header.data_size)) {
            return build_relocation_list(img->data_reloc_section.entries, relocation_list, loader::relocate_section::relocate_section_data);
        }

        return true;
    }

    static std::string get_real_dll_name(std::string dll_name) {
        const std::string ext = eka2l1::path_extension(dll_name);
        size_t dll_name_end_pos = dll_name.find_first_of("{");

        if (FOUND_STR(dll_name_end_pos)) {
            dll_name = dll_name.substr(0, dll_name_end_pos);
        } else {
            dll_name_end_pos = dll_name.find_last_of("[");

            if (FOUND_STR(dll_name_end_pos)) {
                dll_name = dll_name.substr(0, dll_name_end_pos);
            } else {
                return dll_name;
            }
        }

        return dll_name + (ext.empty() ? ".dll" : ext);
    }

    static bool pe_fix_up_iat(memory_system *mem, hle::lib_manager &mngr, const std::uint32_t iat_offset_from_codebase,
        loader::e32img_import_block &import_block, uint32_t &crr_idx, codeseg_ptr &parent_codeseg) {
        const std::string dll_name8 = get_real_dll_name(import_block.dll_name);
        const guest_path dll_name(guest_path::from_utf8(dll_name8));

        codeseg_ptr cs = mngr.load(dll_name);

        if (!cs) {
            // Skip these ordinals
            LOG_TRACE(KERNEL, "Can't find {}", dll_name8);
            crr_idx += static_cast<std::uint32_t>(import_block.ordinals.size());

            return false;
        }

        kernel::codeseg_dependency_info dependency_info;
        dependency_info.dep_ = cs;

        uint32_t *imdir = &(import_block.ordinals[0]);

        for (std::uint32_t j = 0; j < import_block.ordinals.size(); crr_idx++, j++) {
            dependency_info.import_info_.push_back(kernel::make_import_info(iat_offset_from_codebase + sizeof(address) * crr_idx, import_block.ordinals[j]));
        }

        // Add dependency for the codeseg
        if (!parent_codeseg->add_dependency(dependency_info)) {
            LOG_ERROR(KERNEL, "Fail to add a codeseg as dependency!");
            return false;
        }

        return true;
    }

    static bool elf_fix_up_import_dir(memory_system *mem, hle::lib_manager &mngr, std::uint8_t *code_addr, loader::e32img_import_block &import_block,
        codeseg_ptr &parent_cs) {
        // LOG_INFO(KERNEL, "Fixup for: {}", import_block.dll_name);

        const std::string dll_name8 = get_real_dll_name(import_block.dll_name);
        const guest_path dll_name(guest_path::from_utf8(dll_name8));

        // Use parent drive first
        const guest_path dll_name_with_drive(eka2l1::root_name(parent_cs->get_full_path(), true) + dll_name);

        codeseg_ptr cs = mngr.load(dll_name_with_drive);

        if (!cs) {
            // Freestyle with the path this time.
            cs = mngr.load(dll_name);

            if (!cs) {
                LOG_ERROR(KERNEL, "Can't load {}: imported DLL {} not found", parent_cs->name(), dll_name8);
                return false;
            }
        }

        kernel::codeseg_dependency_info dependency_info;
        dependency_info.dep_ = cs;

        std::uint32_t *imdir = &(import_block.ordinals[0]);

        for (uint32_t i = 0; i < import_block.ordinals.size(); i++) {
            const std::uint32_t off = imdir[i];
            const std::uint32_t *code_ptr = reinterpret_cast<std::uint32_t *>(code_addr + off);

            const std::uint32_t import_inf = *code_ptr;
            const std::uint16_t ord = import_inf & 0xFFFF;
            const std::uint16_t adj = static_cast<std::uint16_t>(import_inf >> 16);

            dependency_info.import_info_.push_back(kernel::make_import_info(off, ord, adj));
        }

        // Add that codeseg as our dependency
        parent_cs->add_dependency(dependency_info);
        return true;
    }

    static bool buildup_import_fixup_table(loader::e32img *img, memory_system *mem, hle::lib_manager &mngr, codeseg_ptr cs) {
        if (img->epoc_ver < epocver::eka2) {
            std::uint32_t track = 0;

            for (auto &ib : img->import_section.imports) {
                if (!pe_fix_up_iat(mem, mngr, img->header.text_size, ib, track, cs)) {
                    return false;
                }
            }
        } else {
            for (auto &ib : img->import_section.imports) {
                if (!elf_fix_up_import_dir(mem, mngr, reinterpret_cast<std::uint8_t *>(&img->data[img->header.code_offset]), ib, cs)) {
                    return false;
                }
            }
        }

        return true;
    }

    static std::string get_e32_codeseg_name_from_path(const guest_path &path) {
        std::string res = common::lowercase_string(common::ucs2_to_utf8(eka2l1::filename(path)));
        if (!res.empty() && res.back() == '\0') {
            res.pop_back();
        }

        return res;
    }

    codeseg_ptr lib_manager::import_e32img(loader::e32img *img, const guest_path &path, const address force_code_addr) {
        std::uint32_t data_seg_size = img->header.data_size + img->header.bss_size;
        kernel::codeseg_create_info info;

        info.full_path = path;
        info.uids[0] = static_cast<std::uint32_t>(img->header.uid1);
        info.uids[1] = img->header.uid2;
        info.uids[2] = img->header.uid3;
        info.code_base = img->header.code_base;
        info.data_base = img->header.data_base;
        info.code_size = img->header.code_size;
        info.data_size = img->header.data_size;
        info.text_size = img->header.text_size;
        info.bss_size = img->header.bss_size;
        info.entry_point = img->header.entry_point;
        info.export_table = img->ed.syms;

        if (img->epoc_ver <= epocver::eka2) {
            // The offset of exports have base code at address 0. Add in the code base
            // to each export. EKA2L1's emulated kernel works with export which has an actual base.
            for (auto &exp : info.export_table) {
                exp += info.code_base;
            }
        }

        if (img->has_extended_header) {
            info.sinfo.caps_u[0] = img->header_extended.info.cap1;
            info.sinfo.caps_u[1] = img->header_extended.info.cap2;
            info.sinfo.vendor_id = img->header_extended.info.vendor_id;
            info.sinfo.secure_id = img->header_extended.info.secure_id;

            if (img->has_extended_header && (img->header_extended.exception_des & 1)) {
                info.exception_descriptor = img->header_extended.exception_des - 1;
            } else {
                info.exception_descriptor = 0;
            }
        }

        info.constant_data = reinterpret_cast<std::uint8_t *>(&img->data[img->header.data_offset]);
        info.code_data = reinterpret_cast<std::uint8_t *>(&img->data[img->header.code_offset]);

        // Add relocation info in
        build_relocation_list(info.relocation_list, img);

        if (force_code_addr != 0) {
            info.code_load_addr = force_code_addr;

            // Fixed-address segments report the descriptor as-is, so it must be absolute like a ROM image's.
            if (info.exception_descriptor != 0) {
                info.exception_descriptor += force_code_addr;
            }
        }

        codeseg_ptr cs = kern_->create<kernel::codeseg>(get_e32_codeseg_name_from_path(path), info);

        if (!cs) {
            LOG_ERROR(KERNEL, "E32 image loading failed!");
            return nullptr;
        }

        const std::size_t first = loading_codesegs_.size();
        cs->set_loading(true);
        loading_codesegs_.push_back(cs);
        if (!buildup_import_fixup_table(img, mem_, *this, cs)) {
            for (std::size_t i = first; i < loading_codesegs_.size(); i++) {
                loading_codesegs_[i]->clear_dependencies();
            }
            for (std::size_t i = first; i < loading_codesegs_.size(); i++) {
                kern_->destroy(loading_codesegs_[i]);
            }
            loading_codesegs_.resize(first);
            return nullptr;
        }
        try_apply_patch(cs);

        if (first == 0) {
            for (auto segment : loading_codesegs_) {
                segment->set_loading(false);
            }
            loading_codesegs_.clear();
        }

        return cs;
    }

    static void patch_rom_export(std::map<address, address> &trampoline_map, memory_system *mem, codeseg_ptr source_seg, codeseg_ptr dest_seg, const std::uint32_t source_export, const std::uint32_t dest_export) {
        if (dest_export == 0) {
            LOG_ERROR(KERNEL, "Export should not have the value of 0!");
            return;
        }

        const address source_ptr = source_seg->lookup(nullptr, source_export);
        const address dest_ptr = dest_seg->lookup(nullptr, dest_export);

        std::uint8_t *dest_ptr_host = reinterpret_cast<std::uint8_t *>(mem->get_real_pointer(dest_ptr & ~1));

        if (!dest_ptr_host) {
            LOG_WARN(KERNEL, "Unable to patch export {} of {} due to export not exist", source_export, source_seg->name());
            return;
        }

        // For some functions that is too small (bx lr etc...) That can't fit the trampoline, use an SVC call and then lookup
        // the PC
        bool resolve_to_trampoline_map = false;

        // Quick check if the size is overlapped
        const address dest_addr = dest_ptr & ~1;
        const std::size_t trampoline_size = (dest_ptr & 1)
            ? (sizeof(THUMB_TRAMPOLINE_ASM) + sizeof(std::uint32_t) - ((dest_addr & 3) == 0 ? 2 : 0))
            : (sizeof(ARM_TRAMPOLINE_ASM) + sizeof(std::uint32_t));

        std::vector<std::uint32_t> export_tables = dest_seg->get_export_table_raw();
        auto will_current_export_resolve_to_trampoline_map = [&](const std::size_t index) -> bool {
            const address other_addr = export_tables[index] & ~1;
            if ((other_addr > dest_addr) && ((other_addr - dest_addr) < trampoline_size)) {
                resolve_to_trampoline_map = true;
                trampoline_map.emplace(dest_ptr, source_ptr);

                return true;
            }

            return false;
        };

        // Resolve to find later entries, they likely are neighbor. Of course the end entry will reiterate
        // from the first to find neighbor, but we did try to shorten our searches on others
        for (std::size_t i = dest_export; i < export_tables.size(); i++) {
            if (will_current_export_resolve_to_trampoline_map(i)) {
                break;
            }
        }

        if (!resolve_to_trampoline_map) {
            for (std::size_t i = 0; i < dest_export - 1; i++) {
                if (will_current_export_resolve_to_trampoline_map(i)) {
                    break;
                }
            }
        }

        if (resolve_to_trampoline_map) {
            if (dest_ptr & 1) {
                *reinterpret_cast<std::uint16_t *>(dest_ptr_host) = 0xDFFF;            // SVC #0xFF
            } else {
                *reinterpret_cast<std::uint32_t *>(dest_ptr_host) = 0xEF0000FF;        // SVC #0xFF
            }
        } else {
            if (dest_ptr & 1) {
                std::memcpy(dest_ptr_host, THUMB_TRAMPOLINE_ASM, sizeof(THUMB_TRAMPOLINE_ASM));

                // It's thumb
                // Hope it's big enough
                if (((dest_ptr & ~1) & 3) == 0) {
                    dest_ptr_host -= 2;
                }

                *reinterpret_cast<std::uint32_t *>(dest_ptr_host + sizeof(THUMB_TRAMPOLINE_ASM)) = source_ptr;
            } else {
                // ARM!!!!!!!!!
                std::memcpy(dest_ptr_host, ARM_TRAMPOLINE_ASM, sizeof(ARM_TRAMPOLINE_ASM));
                *reinterpret_cast<std::uint32_t *>(dest_ptr_host + sizeof(ARM_TRAMPOLINE_ASM)) = source_ptr;
            }
        }
    }

    static void patch_original_codeseg(std::map<address, address> &trampoline_map, const std::vector<patch_route_info> &infos, memory_system *mem, codeseg_ptr source_seg,
        codeseg_ptr dest_seg) {
        if (dest_seg->is_rom()) {
            for (const auto &rinfo : infos) {
                patch_rom_export(trampoline_map, mem, source_seg, dest_seg, rinfo.first, rinfo.second);
            }
        }

        // Can't set upper since export table in upper loop needs to be in shape and unmodified
        for (const auto &rinfo : infos) {
            dest_seg->set_export(rinfo.second, source_seg->lookup(nullptr, rinfo.first));
        }

        dest_seg->set_patched();
        dest_seg->set_entry_point_disabled();
    }

    static void get_route_from_ini_section(common::ini_section &section, std::vector<patch_route_info> &infos) {
        for (auto &pair_node : section) {
            common::ini_pair *pair = pair_node->get_as<common::ini_pair>();
            const std::uint32_t source_export = pair->key_as<std::uint32_t>();

            std::uint32_t dest_export = 0;
            pair->get(&dest_export, 1, 0);

            infos.push_back({ source_export, dest_export });
        }
    }

    static std::string epocver_to_plat_suffix(const epocver ver) {
        switch (ver) {
        case epocver::epoc6:
        case epocver::epoc70:
            return "v6";

        case epocver::epoc81b:
            return "v81b";

        case epocver::epoc81a:
            return "v81a";

        case epocver::epoc80:
            return "v80";

        case epocver::epoc91:
            return "v91";

        case epocver::epoc93fp1:
            return "v93fp1";
            
        case epocver::epoc93fp2:
            return "v93fp2";

        case epocver::epoc94:
            return "v94";

        case epocver::epoc95:
            return "v95";

        case epocver::epoc10:
            return "v100";

        default:
            break;
        }

        return "";
    }

    void lib_manager::load_patch_libraries(const host_path &patch_folder) {
        auto iterator = common::make_directory_iterator(patch_folder, "*.map");
        if (!iterator) {
            return;
        }

        common::dir_entry entry;

        patches_.clear();
        replacements_.clear();

        std::vector<host_path> patch_image_paths;

        while (iterator->next_entry(entry) == 0) {
            const std::string original_map_name = entry.name.filename().with_extension("").utf8();
            const host_path patch_map_path(eka2l1::add_path(patch_folder, entry.name));

            epocver start_ver = kern_->get_epoc_version();

            host_path patch_dll_map;

            // Look for map file. These describes the export maps.
            // This function will replace original ROM subroutines with route to these functions.
            common::ini_file map_file_parser;
            map_file_parser.load(patch_map_path);

            const auto requirements_node = map_file_parser.find("requirements");
            auto *requirements = requirements_node && requirements_node->get_node_type() == common::INI_NODE_SECTION
                ? requirements_node->get_as<common::ini_section>() : nullptr;
            if (requirements && requirements->find("host-tls") &&
                kern_->get_epoc_version() < epocver::epoc93fp1) {
                continue;
            }

            patch_info the_patch;

            the_patch.name_ = original_map_name;
            the_patch.patch_ = nullptr;
            the_patch.req_uid2_ = 0;
            the_patch.req_uid3_ = 0;

            // Get the requirements
            common::ini_section *req_section = map_file_parser.find("requirements")->get_as<common::ini_section>();
            if (req_section) {
                common::ini_pair *u2 = req_section->find("uid2")->get_as<common::ini_pair>();
                if (u2) {
                    u2->get(&the_patch.req_uid2_, 1, 0);
                }

                common::ini_pair *u3 = req_section->find("uid3")->get_as<common::ini_pair>();
                if (u3) {
                    u3->get(&the_patch.req_uid3_, 1, 0);
                }

                if (req_section->find("inrom") != nullptr) {
                    the_patch.need_dest_rom_ = true;
                } else {
                    the_patch.need_dest_rom_ = false;
                }
            } else {
                LOG_TRACE(KERNEL, "Patch {} has no hard requirements", entry.name);
            }

            // A replacing patch stands in for the whole image, so it has no routes.
            const bool replace_image = req_section && req_section->find("replace");

            if (!replace_image) {
                // Patch out the shared segment first
                common::ini_section *shared_section = map_file_parser.find("shared")->get_as<common::ini_section>();

                if (shared_section) {
                    get_route_from_ini_section(*shared_section, the_patch.routes_);
                } else {
                    LOG_TRACE(KERNEL, "Shared section not found for patch DLL {}", entry.name);
                }

                const char *alone_section_name = epocver_to_string(kern_->get_epoc_version());

                if (alone_section_name) {
                    common::ini_section *indi_section = map_file_parser.find(alone_section_name)->get_as<common::ini_section>();

                    if (indi_section) {
                        get_route_from_ini_section(*indi_section, the_patch.routes_);
                    } else {
                        LOG_TRACE(KERNEL, "Seperate section not found for epoc version {} of patch DLL {}", static_cast<int>(kern_->get_epoc_version()),
                            entry.name);
                    }
                }

                if (the_patch.routes_.empty()) {
                    continue;
                }
            }

            std::string source_dll_name_from_patch = eka2l1::replace_extension(original_map_name, "_");
            common::ini_node_ptr pair_source_node = map_file_parser.find("source");
            if (pair_source_node != nullptr) {
                common::ini_pair *pair = pair_source_node->get_as<common::ini_pair>();
                if (pair != nullptr) {
                    if (pair->get_value_count() >= 1) {
                        std::vector<std::string> sources_dll_list(1);
                        pair->get(sources_dll_list);

                        if (sources_dll_list.size() >= 1) {
                            source_dll_name_from_patch = sources_dll_list[0] + "_";
                        }
                    }
                }
            }

            while (true) {
                if (start_ver >= epocver::epocverend || (kern_->is_eka1() && start_ver >= epocver::eka2)) {
                    break;
                }

                const std::string source_dll_name = source_dll_name_from_patch + epocver_to_plat_suffix(start_ver) + ".dll";
                patch_dll_map = eka2l1::add_path(patch_folder, source_dll_name);

                if (!common::exists(patch_dll_map)) {
                    patch_dll_map.clear();
                    start_ver++;

                    continue;
                }

                LOG_TRACE(KERNEL, "Using dll {} as patch dll for map file {}", source_dll_name, original_map_name);
                break;
            }

            if (patch_dll_map.empty()) {
                // General patches use the EKA2 ABI and cannot bind against EKA1 imports.
                if (kern_->is_eka1()) {
                    LOG_TRACE(KERNEL, "No EKA1 patch DLL for {}", original_map_name);
                    continue;
                }

                const std::string source_dll_name = source_dll_name_from_patch + "general.dll";
                patch_dll_map = eka2l1::add_path(patch_folder, source_dll_name);

                if (!common::exists(patch_dll_map)) {
                    LOG_ERROR(KERNEL, "Can't find suitable patch DLL for map {}", original_map_name);
                    continue;
                }

                LOG_TRACE(KERNEL, "Using general DLL {} as patch DLL for map file {}", source_dll_name, original_map_name);
            }

            if (replace_image) {
                image_replacement replacement;
                replacement.name_ = the_patch.name_;
                replacement.image_path_ = patch_dll_map;
                replacement.req_uid2_ = the_patch.req_uid2_;
                replacement.req_uid3_ = the_patch.req_uid3_;
                replacement.need_dest_rom_ = the_patch.need_dest_rom_;
                replacement.qt_plugin_ = (req_section->find("qt-plugin") != nullptr);

                replacements_.push_back(std::move(replacement));
                continue;
            }

            patch_image_paths.push_back(patch_dll_map);
            patches_.push_back(the_patch);
        }

        const std::uint32_t last_add_mode = additional_mode_;
        additional_mode_ = 0;

        std::unordered_map<host_path, codeseg_ptr> patch_segs_lookup;

        for (std::size_t i = 0; i < patch_image_paths.size(); i++) {
            codeseg_ptr patch_seg = nullptr;
            auto lookup_result = patch_segs_lookup.find(patch_image_paths[i]);

            if (lookup_result != patch_segs_lookup.end()) {
                patch_seg = lookup_result->second;
            } else {
                // We want to patch ROM image though. Do it.
                auto e32imgfile = eka2l1::physical_file_proxy(host_path(patch_image_paths[i]), READ_MODE | BIN_MODE);
                eka2l1::ro_file_stream image_data_stream(e32imgfile.get());

                // Try to load them to ROM section
                auto e32img = loader::parse_e32img(reinterpret_cast<common::ro_stream *>(&image_data_stream));

                if (!e32img) {
                    // Ignore.
                    continue;
                }

                // Create the code chunk in ROM
                kernel::chunk *code_chunk = kern_->create<kernel::chunk>(kern_->get_memory_system(), nullptr, "",
                    0, static_cast<eka2l1::address>(e32img->header.code_size), e32img->header.code_size, prot_read_write_exec,
                    kernel::chunk_type::normal, kernel::chunk_access::rom, kernel::chunk_attrib::anonymous);

                if (!code_chunk) {
                    continue;
                }

                // Relocate imports (yes we want to make codeseg object think this is a ROM image)
                const std::uint32_t code_delta = code_chunk->base(nullptr).ptr_address() - e32img->header.code_base;

                for (auto &export_entry : e32img->ed.syms) {
                    export_entry += code_delta;
                }

                memory_system *mem = kern_->get_memory_system();

                // Relocate! Import
                std::memcpy(code_chunk->host_base(), e32img->data.data() + e32img->header.code_offset, e32img->header.code_size);
                patch_seg = import_e32img(&e32img.value(), guest_path::from_utf8(patch_image_paths[i].filename().utf8()),
                    code_chunk->base(nullptr).ptr_address());

                patch_segs_lookup.emplace(patch_image_paths[i], patch_seg);

                if (patch_seg) {
                    patch_seg->attach(nullptr, true);
                    patch_seg->unmark();
                }
            }

            if (!patch_seg) {
                continue;
            }

            patches_[i].patch_ = patch_seg;
        }

        additional_mode_ = last_add_mode;

        apply_pending_patches();
        apply_trick_or_treat_algo();
    }

    struct qt_plugin_verification {
        std::uint32_t version = 0;
        bool debug = false;
        std::string build_key;
    };

    // The block Q_EXPORT_PLUGIN2 embeds in every Qt 4 plugin; see qt_parse_pattern() in qlibrary.cpp.
    static std::optional<qt_plugin_verification> find_qt_plugin_verification(const char *data, const std::size_t size) {
        static constexpr std::string_view PATTERN = "pattern=QT_PLUGIN_VERIFICATION_DATA\n";

        const std::string_view image(data, size);
        const std::size_t start = image.find(PATTERN);
        if (start == std::string_view::npos) {
            return std::nullopt;
        }

        std::string_view block = image.substr(start + PATTERN.size());
        block = block.substr(0, block.find('\0'));

        qt_plugin_verification result;

        while (!block.empty()) {
            const std::size_t line_end = block.find('\n');
            const std::string_view line = block.substr(0, line_end);
            block = (line_end == std::string_view::npos) ? std::string_view() : block.substr(line_end + 1);

            const std::size_t equal = line.find('=');
            if (equal == std::string_view::npos) {
                continue;
            }

            const std::string_view key = line.substr(0, equal);
            const std::string value(line.substr(equal + 1));

            if (key == "version") {
                unsigned int major = 0, minor = 0, patch = 0;
                std::sscanf(value.c_str(), "%u.%u.%u", &major, &minor, &patch);
                result.version = (major << 16) | (minor << 8) | patch;
            } else if (key == "debug") {
                result.debug = (value == "true");
            } else if (key == "buildkey") {
                result.build_key = value;
            }
        }

        return result;
    }

    // The checks QLibraryPrivate::isPlugin() runs, with the original plugin standing in for the Qt it was built with.
    static bool qt_accepts_plugin(const qt_plugin_verification &host, const qt_plugin_verification &plugin) {
        return ((plugin.version & 0xFF0000) == (host.version & 0xFF0000)) && ((plugin.version & 0xFF00) <= (host.version & 0xFF00))
            && (plugin.debug == host.debug) && (plugin.build_key == host.build_key);
    }

    std::optional<loader::e32img> lib_manager::load_replacement_image(const guest_path &path, file *original) {
        const std::string name = common::ucs2_to_utf8(eka2l1::filename(path));

        auto replacement = std::find_if(replacements_.begin(), replacements_.end(), [&](const image_replacement &candidate) {
            return common::compare_ignore_case(name.c_str(), candidate.name_.c_str()) == 0;
        });

        if (replacement == replacements_.end()) {
            return std::nullopt;
        }

        if (replacement->need_dest_rom_ && (path.empty() || (char16_to_drive(path[0]) != get_drive_rom()))) {
            return std::nullopt;
        }

        std::uint32_t original_uid2 = 0;
        std::uint32_t original_uid3 = 0;
        std::optional<qt_plugin_verification> host_qt;

        original->seek(0, file_seek_mode::beg);
        eka2l1::ro_file_stream original_stream(original);

        if (loader::is_e32img(&original_stream)) {
            auto image = loader::parse_e32img(&original_stream, false);
            if (!image) {
                return std::nullopt;
            }

            original_uid2 = image->header.uid2;
            original_uid3 = image->header.uid3;

            if (replacement->qt_plugin_) {
                host_qt = find_qt_plugin_verification(image->data.data(), image->data.size());
            }
        } else {
            auto image = loader::parse_romimg(&original_stream, mem_, kern_->get_epoc_version());
            if (!image) {
                return std::nullopt;
            }

            original_uid2 = image->header.uid2;
            original_uid3 = image->header.uid3;

            if (replacement->qt_plugin_) {
                const char *code = reinterpret_cast<const char *>(mem_->get_real_pointer(image->header.code_address));
                if (code) {
                    host_qt = find_qt_plugin_verification(code, image->header.code_size);
                }
            }
        }

        original->seek(0, file_seek_mode::beg);

        if ((replacement->req_uid2_ && (replacement->req_uid2_ != original_uid2)) || (replacement->req_uid3_ && (replacement->req_uid3_ != original_uid3))) {
            return std::nullopt;
        }

        if (replacement->qt_plugin_ && !host_qt) {
            return std::nullopt;
        }

        symfile replacement_file = eka2l1::physical_file_proxy(host_path(replacement->image_path_), READ_MODE | BIN_MODE);
        if (!replacement_file) {
            return std::nullopt;
        }

        eka2l1::ro_file_stream replacement_stream(replacement_file.get());
        auto image = loader::parse_e32img(&replacement_stream);

        if (!image) {
            return std::nullopt;
        }

        if (replacement->qt_plugin_) {
            const auto plugin_qt = find_qt_plugin_verification(image->data.data(), image->data.size());
            if (!plugin_qt || !qt_accepts_plugin(*host_qt, *plugin_qt)) {
                LOG_INFO(KERNEL, "Qt of {} would reject its replacement plugin, keeping the original", name);
                return std::nullopt;
            }
        }

        LOG_TRACE(KERNEL, "Loading {} in place of {}", replacement->image_path_, common::ucs2_to_utf8(path));
        return image;
    }

    static bool does_condition_meet_for_patch(codeseg_ptr original, patch_info &patch, const bool check_name) {
        if (check_name) {
            const std::string org_name = original->name();

            if (common::compare_ignore_case(org_name.c_str(), patch.name_.c_str()) != 0) {
                return false;
            }
        }

        if (patch.need_dest_rom_ && !original->is_rom()) {
            return false;
        }

        const auto the_uids = original->get_uids();
        const bool uid2_sas = (!patch.req_uid2_ || (patch.req_uid2_ == std::get<1>(the_uids)));
        const bool uid3_sas = (!patch.req_uid3_ || (patch.req_uid3_ == std::get<2>(the_uids)));

        if (uid2_sas && uid3_sas) {
            return true;
        }

        return false;
    }

    void lib_manager::apply_trick_or_treat_algo() {
        for (auto &patch : patches_) {
            // Auto apply
            codeseg_ptr cc = load(guest_path::from_utf8(patch.name_));
        }
    }

    bool lib_manager::try_apply_patch(codeseg_ptr original) {
        if (!original) {
            return false;
        }

        for (std::size_t i = 0; i < patches_.size(); i++) {
            if (does_condition_meet_for_patch(original, patches_[i], true)) {
                if (!patches_[i].patch_) {
                    patch_pending_entry entry;
                    entry.info_index_ = i;
                    entry.dest_ = original;

                    patch_pendings_.push_back(entry);
                } else {
                    patch_codeseg(original, patches_[i].patch_, patches_[i].routes_);
                }

                return true;
            }
        }

        return false;
    }

    void lib_manager::patch_codeseg(codeseg_ptr original, codeseg_ptr patch, const std::vector<patch_route_info> &routes) {
        patch_original_codeseg(trampoline_lookup_, routes, kern_->get_memory_system(), patch, original);
    }

    void lib_manager::apply_pending_patches() {
        for (auto &pending_entry : patch_pendings_) {
            if (pending_entry.info_index_ >= patches_.size()) {
                continue;
            }

            patch_info &info = patches_[pending_entry.info_index_];
            patch_codeseg(pending_entry.dest_, info.patch_, info.routes_);
        }
    }

    drive_number lib_manager::get_drive_rom() {
        if (rom_drv_ == drive_invalid) {
            // Stepping one below drive_a would leave the enum's value range.
            for (int drv_index = drive_z; drv_index >= drive_a; drv_index--) {
                const drive_number drv = static_cast<drive_number>(drv_index);
                if (auto ent = io_->get_drive_entry(drv)) {
                    if (ent->media_type == drive_media::rom) {
                        rom_drv_ = drv;
                        break;
                    }
                }
            }
        }

        return rom_drv_;
    }

    codeseg_ptr lib_manager::load_as_e32img(loader::e32img &img, const guest_path &path) {
        if (auto seg = kern_->get_by_name<kernel::codeseg>(get_e32_codeseg_name_from_path(path))) {
            return seg;
        }

        return import_e32img(&img, path);
    }

    // Stage ROFS ROM images at their linked address.
    bool lib_manager::stage_rom_image_outside_core(common::ro_stream *stream, const address code_address) {
        const std::uint64_t image_size = stream->size();

        if (mem_->get_real_pointer(code_address)) {
            return true;
        }

        const address image_base = code_address - loader::rom_image_header_file_size(kern_->get_epoc_version());

        mem::control_base *control = mem_->get_control();
        const std::uint32_t table_size = (1U << control->page_per_tab_shift_) << control->page_size_bits_;
        const address chunk_addr = image_base & ~(table_size - 1);
        const std::size_t head_gap = image_base - chunk_addr;
        const std::size_t chunk_size = head_gap + static_cast<std::size_t>(image_size);

        kernel::chunk *img_chunk = kern_->create<kernel::chunk>(mem_, nullptr, "ROFS image", static_cast<address>(head_gap),
            static_cast<address>(chunk_size), chunk_size, prot_read_write_exec, kernel::chunk_type::normal,
            kernel::chunk_access::rom, kernel::chunk_attrib::none, 0x00, false, chunk_addr);

        if (!img_chunk) {
            LOG_ERROR(KERNEL, "Can't map a ROM image linked at 0x{:X}", image_base);
            return false;
        }

        std::uint8_t *host = reinterpret_cast<std::uint8_t *>(img_chunk->host_base()) + head_gap;

        if (stream->read(host, static_cast<std::uint32_t>(image_size)) != image_size) {
            kern_->destroy(img_chunk);
            return false;
        }

        stream->seek(0, common::seek_where::beg);
        return true;
    }

    // The code address of a ROM image copied out of an EKA1 ROM, or 0 if the stream holds something else.
    static address peek_rom_image_code_address(common::ro_stream *stream, const epocver ver) {
        static constexpr std::uint32_t UID1_DLL = 0x10000079;
        static constexpr std::uint32_t UID1_EXE = 0x1000007A;

        if (stream->size() <= loader::rom_image_header_file_size(ver)) {
            return 0;
        }

        const std::uint64_t saved = stream->tell();
        std::uint32_t head[6] = {};
        const bool read_ok = (stream->read(head, sizeof(head)) == sizeof(head));
        stream->seek(saved, common::seek_where::beg);

        if (!read_ok || ((head[0] != UID1_DLL) && (head[0] != UID1_EXE))) {
            return 0;
        }

        // Not a ROM image if the code does not sit in the ROM address range (an E32 image has a checksum there).
        if ((head[5] < mem::rom_eka1) || (head[5] >= mem::kern_mapping_eka1)) {
            return 0;
        }

        return head[5];
    }

    // Some EKA1 ROM dumps stop short of the image: the files of the variant area past the end of the
    // dump are only present in the Z: dump, as verbatim ROM images linked at addresses beyond the ROM.
    // Map all of them in one block, so that they and their dependencies resolve like ROM files.
    void lib_manager::stage_images_outside_core() {
        if (tail_images_staged_ || !kern_->is_eka1()) {
            return;
        }

        tail_images_staged_ = true;

        struct outside_image {
            guest_path path_;
            address base_;
            std::uint64_t size_;
        };

        std::vector<outside_image> images;
        std::vector<guest_path> dirs{ guest_path(std::u16string(1, drive_to_char16(rom_drv_)) + u":\\") };

        while (!dirs.empty()) {
            const guest_path dir_path = dirs.back();
            dirs.pop_back();

            auto dir = io_->open_dir(dir_path, {}, io_attrib_include_file | io_attrib_include_dir);
            if (!dir) {
                continue;
            }

            while (auto entry = dir->get_next_entry()) {
                guest_path full = guest_path(common::utf8_to_ucs2(entry->full_path));

                if (entry->type == io_component_type::dir) {
                    if (!full.empty() && full.back() != u'\\') {
                        full += u'\\';
                    }

                    dirs.push_back(full);
                    continue;
                }

                symfile f = io_->open_file(full, READ_MODE | BIN_MODE | additional_mode_);
                if (!f || f->is_in_rom()) {
                    continue;
                }

                eka2l1::ro_file_stream stream(f.get());
                const address code_address = peek_rom_image_code_address(reinterpret_cast<common::ro_stream *>(&stream), kern_->get_epoc_version());

                if ((code_address == 0) || mem_->get_real_pointer(code_address)) {
                    continue;
                }

                images.push_back({ full, code_address - loader::rom_image_header_file_size(kern_->get_epoc_version()), stream.size() });
            }
        }

        if (images.empty()) {
            return;
        }

        address low = images.front().base_;
        std::uint64_t high = 0;

        for (const outside_image &img : images) {
            low = std::min(low, img.base_);
            high = std::max<std::uint64_t>(high, static_cast<std::uint64_t>(img.base_) + img.size_);
        }

        kernel::chunk *tail_chunk = kern_->get_by_name<kernel::chunk>(kernel::ROM_TAIL_CHUNK_NAME);

        if (!tail_chunk || (low < tail_chunk->base(nullptr).ptr_address())
            || (high > static_cast<std::uint64_t>(tail_chunk->base(nullptr).ptr_address()) + kernel::ROM_TAIL_MAX_SIZE)) {
            LOG_ERROR(KERNEL, "No room to map the ROM images past the end of the ROM (0x{:X}-0x{:X})", low, high);
            return;
        }

        const address chunk_addr = tail_chunk->base(nullptr).ptr_address();

        if (!tail_chunk->adjust(static_cast<std::size_t>(high - chunk_addr))) {
            LOG_ERROR(KERNEL, "Can't map the ROM images past the end of the ROM (0x{:X}-0x{:X})", low, high);
            return;
        }

        std::uint8_t *host_base = reinterpret_cast<std::uint8_t *>(tail_chunk->host_base());

        for (const outside_image &img : images) {
            symfile f = io_->open_file(img.path_, READ_MODE | BIN_MODE | additional_mode_);
            if (!f) {
                continue;
            }

            const std::size_t offset = img.base_ - chunk_addr;
            const std::uint64_t got = f->read_file(host_base + offset, 1, static_cast<std::size_t>(img.size_));

            if (got != img.size_) {
                LOG_WARN(KERNEL, "Short read staging {}", common::ucs2_to_utf8(img.path_));
            }
        }

        // Data the dump lacks around those images (import slots, the end of their reference tables), if provided.
        // An image that no record touches keeps empty import slots, so it can not run: see is_unrepaired_tail_image.
        std::vector<bool> repaired(images.size(), false);
        const guest_path patch_path = guest_path(std::u16string(1, drive_to_char16(rom_drv_)) + u":\\System\\tail_patch.bin");

        if (symfile pf = io_->open_file(patch_path, READ_MODE | BIN_MODE | additional_mode_)) {
            std::uint32_t record[2];
            std::size_t patched = 0;

            while (pf->read_file(record, 1, sizeof(record)) == sizeof(record)) {
                const address addr = record[0];

                if ((addr < chunk_addr) || (static_cast<std::uint64_t>(addr) + record[1] > static_cast<std::uint64_t>(chunk_addr) + (high - chunk_addr))) {
                    pf->seek(record[1], file_seek_mode::crr);
                    continue;
                }

                pf->read_file(host_base + (addr - chunk_addr), 1, record[1]);
                patched++;

                for (std::size_t i = 0; i < images.size(); i++) {
                    // The import slots end right before the image, so a record may end at its start.
                    if ((static_cast<std::uint64_t>(addr) + record[1] >= images[i].base_) && (addr < images[i].base_ + images[i].size_)) {
                        repaired[i] = true;
                    }
                }
            }

            LOG_INFO(KERNEL, "Applied {} patch records to the ROM images past the end of the ROM", patched);
        } else {
            LOG_INFO(KERNEL, "No patch file {} for the ROM images past the end of the ROM", common::ucs2_to_utf8(patch_path));
        }

        for (std::size_t i = 0; i < images.size(); i++) {
            if (!repaired[i]) {
                unrepaired_tail_images_.push_back({ images[i].base_, static_cast<address>(images[i].base_ + images[i].size_) });
                LOG_DEBUG(KERNEL, "{} has no repair data in the patch file, it will not be loaded", common::ucs2_to_utf8(images[i].path_));
            }
        }

        LOG_INFO(KERNEL, "Mapped {} ROM images past the end of the ROM (0x{:X}-0x{:X}), {} without repair data that will not load", images.size(), low, high,
            unrepaired_tail_images_.size());
    }

    codeseg_ptr lib_manager::load_as_romimg(loader::romimg &romimg, const guest_path &path, const bool only_shell) {
        if (auto seg = kern_->pull_codeseg_by_ep(romimg.header.entry_point)) {
            return seg;
        }

        kernel::codeseg_create_info info;

        info.full_path = path;
        info.uids[0] = romimg.header.uid1;
        info.uids[1] = romimg.header.uid2;
        info.uids[2] = romimg.header.uid3;
        info.code_base = romimg.header.code_address;
        info.data_base = romimg.header.data_bss_linear_base_address;
        info.code_load_addr = romimg.header.code_address;
        info.data_load_addr = romimg.header.data_address;
        info.code_size = romimg.header.code_size;
        info.data_size = romimg.header.data_size;
        info.text_size = romimg.header.text_size;
        info.entry_point = romimg.header.entry_point;
        info.bss_size = romimg.header.bss_size;
        info.export_table = romimg.exports;
        info.sinfo.caps_u[0] = romimg.header.sec_info.cap1;
        info.sinfo.caps_u[1] = romimg.header.sec_info.cap2;
        info.sinfo.vendor_id = romimg.header.sec_info.vendor_id;
        info.sinfo.secure_id = romimg.header.sec_info.secure_id;
        info.exception_descriptor = romimg.header.exception_des;
        info.constant_data = reinterpret_cast<std::uint8_t *>(mem_->get_real_pointer(romimg.header.data_address));

        const std::string seg_name = (path.empty()) ? "codeseg" :
            common::lowercase_string(common::ucs2_to_utf8(eka2l1::filename(path)));

        auto cs = kern_->create<kernel::codeseg>(seg_name, info);

        if (only_shell) {
            return cs;
        }

        struct dll_ref_table {
            std::uint16_t flags;
            std::uint16_t num_entries;
            std::uint32_t rom_img_headers_ref[25];
        };

        // Find dependencies
        std::function<void(loader::rom_image_header *, codeseg_ptr)> dig_dependencies;
        dig_dependencies = [&](loader::rom_image_header *header, codeseg_ptr acs) {
            if (header->dll_ref_table_address != 0) {
                dll_ref_table *ref_table = eka2l1::ptr<dll_ref_table>(header->dll_ref_table_address).get(mem_);

                for (std::uint16_t i = 0; i < ref_table->num_entries; i++) {
                    loader::rom_image_header *ref_header = nullptr;
                    address entry_point = 0;

                    if (kern_->is_eka1()) {
                        // See sf.os.buildtools, release.txt of elf2e32.
                        // A mentioned by Morgan tell an dll ref entry is made up of entry point and
                        // another address to that entry point's DLL ref table. Each is 4 bytes
                        entry_point = ref_table->rom_img_headers_ref[i * 2];

                        // A ROM image copied out of a ROM can end before its DLL reference table does.
                        if (entry_point == 0) {
                            continue;
                        }
                    } else {
                        ref_header = eka2l1::ptr<loader::rom_image_header>(ref_table->rom_img_headers_ref[i])
                                         .get(mem_);

                        entry_point = ref_header->entry_point;
                    }

                    if (auto ref_seg = kern_->pull_codeseg_by_ep(entry_point)) {
                        kernel::codeseg_dependency_info dep_info;
                        dep_info.dep_ = ref_seg;

                        acs->add_dependency(dep_info);
                    } else {
                        address romimg_addr = 0;
                        address ep_org = entry_point;

                        if (kern_->is_eka1()) {
                            // Look for entry point word, from there trace back to the ROM image header
                            // Align down entry point address to word size
                            entry_point = common::align(entry_point, 4, 0);
                            address *the_word = eka2l1::ptr<address>(entry_point).get(mem_);

                            static constexpr std::uint32_t MAX_BACK_TRACE = 100;
                            std::uint32_t traced = 0;

                            while (traced < MAX_BACK_TRACE) {
                                if (*(the_word - traced) == ep_org) {
                                    break;
                                }

                                traced++;
                            }

                            if (*(the_word - traced) != ep_org) {
                                LOG_ERROR(KERNEL, "Unable to find DLL image for entry point address: 0x{:X}", ep_org);
                            } else {
                                entry_point -= traced * sizeof(address);
                                the_word -= traced;

                                traced = 0;

                                // The header has two variables: entry point and code address. They may be same, so looks on the furthest
                                while ((traced < MAX_BACK_TRACE) && (*(the_word - traced - 1) == ep_org)) {
                                    traced++;
                                }

                                romimg_addr = entry_point - traced * sizeof(address) - offsetof(loader::rom_image_header, entry_point);
                            }
                        } else {
                            romimg_addr = ref_table->rom_img_headers_ref[i];
                        }

                        if (romimg_addr != 0) {
                            // TODO: Supply right size. The loader doesn't care about size right now
                            common::ro_buf_stream buf_stream(eka2l1::ptr<std::uint8_t>(romimg_addr).get(mem_), 0xFFFF);

                            // Load new romimage and add dependency
                            loader::romimg rimg = *loader::parse_romimg(reinterpret_cast<common::ro_stream *>(&buf_stream), mem_, kern_->get_epoc_version());
                            guest_path path_to_dll;

                            for (std::size_t i = 0; i < search_paths.size(); i++) {
                                if (!eka2l1::has_root_name(search_paths[i])) {
                                    path_to_dll = guest_path(std::u16string(1, drive_to_char16(get_drive_rom())));
                                    path_to_dll += u':';
                                }

                                path_to_dll += search_paths[i];

                                std::optional<guest_path> dll_name = io_->find_entry_with_address(path_to_dll, romimg_addr);

                                if (dll_name) {
                                    path_to_dll += dll_name.value();
                                    break;
                                }
                            }

                            kernel::codeseg_dependency_info dep_info;
                            dep_info.dep_ = load_as_romimg(rimg, path_to_dll);

                            acs->add_dependency(dep_info);
                        }
                    }
                }
            }
        };

        dig_dependencies(&romimg.header, cs);
        try_apply_patch(cs);

        return cs;
    }

    std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>> lib_manager::try_search_and_parse(const guest_path &path, guest_path *full_path) {
        guest_path lib_path(path);

        // Try opening e32img, if fail, try open as romimg
        auto open_and_get = [&](const guest_path &path) -> std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>> {
            std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>>
                result{ std::nullopt, std::nullopt };

            if (io_->exist(path)) {
                symfile f = io_->open_file(path, READ_MODE | BIN_MODE | additional_mode_);
                if (!f) {
                    return result;
                }

                eka2l1::ro_file_stream image_data_stream(f.get());

                auto parse_result = loader::parse_e32img(reinterpret_cast<common::ro_stream *>(&image_data_stream));
                if (parse_result != std::nullopt) {
                    f->close();
                    result.first = std::move(parse_result);

                    return result;
                }

                image_data_stream.seek(0, common::seek_where::beg);
                auto parse_result_2 = loader::parse_romimg(reinterpret_cast<common::ro_stream *>(&image_data_stream), mem_, kern_->get_epoc_version());
                if (parse_result_2 != std::nullopt) {
                    f->close();
                    result.second = std::move(parse_result_2);

                    return result;
                }

                f->close();
            }

            return std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>>{};
        };

        if (!eka2l1::has_root_dir(lib_path)) {
            auto org_root_name = eka2l1::root_name(lib_path, true);
            auto fname = eka2l1::filename(lib_path, true);

            // Nope ? We need to cycle through all possibilities
            for (std::size_t i = 0; i < search_paths.size(); i++) {
                bool only_once = eka2l1::has_root_name(search_paths[i], true);

                if (only_once && !org_root_name.empty()) {
                    continue;
                }

                for (drive_number drv = drive_a; drv <= drive_z; drv = static_cast<drive_number>(static_cast<int>(drv) + 1)) {
                    const char16_t drvc = drive_to_char16(drv);

                    if (!org_root_name.empty()) {
                        lib_path = org_root_name;
                    } else if (!only_once) {
                        lib_path = guest_path(std::u16string(1, drvc));
                        lib_path += u':';
                    } else {
                        lib_path.clear();
                    }

                    lib_path += search_paths[i];
                    lib_path += fname;

                    auto result = open_and_get(lib_path);
                    if (result.first != std::nullopt || result.second != std::nullopt) {
                        if (full_path)
                            *full_path = lib_path;

                        return result;
                    }

                    if (only_once) {
                        break;
                    }
                }
            }

            return std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>>{};
        }

        if (!eka2l1::has_root_name(lib_path, true)) {
            // A path like \sys\bin\foo.exe names a directory but no drive. Symbian's
            // loader searches every drive for it; opening it verbatim finds nothing.
            for (drive_number drv = drive_a; drv <= drive_z; drv = static_cast<drive_number>(static_cast<int>(drv) + 1)) {
                guest_path candidate(std::u16string(1, drive_to_char16(drv)));
                candidate += u':';
                candidate += lib_path;

                auto result = open_and_get(candidate);
                if (result.first != std::nullopt || result.second != std::nullopt) {
                    if (full_path)
                        *full_path = candidate;

                    return result;
                }
            }

            return std::pair<std::optional<loader::e32img>, std::optional<loader::romimg>>{};
        }

        if (full_path) {
            *full_path = lib_path;
        }

        return open_and_get(lib_path);
    }

    bool lib_manager::is_dll_tls_keyed_by_uid() {
        if (!dll_tls_keyed_by_uid_.has_value()) {
            // EUSER ordinal of UserSvr::DllSetTls(TInt, TInt, TAny*), which only exists with the UID-keyed executive.
            static constexpr std::uint32_t DLL_SET_TLS_WITH_UID_ORDINAL = 2177;

            if (kern_->get_epoc_version() != epocver::epoc91) {
                return true;
            }

            codeseg_ptr euser = load(guest_path(u"Z:\\sys\\bin\\euser.dll"));
            if (!euser) {
                return false;
            }
            dll_tls_keyed_by_uid_ = euser->lookup_no_relocate(DLL_SET_TLS_WITH_UID_ORDINAL) != 0;
        }

        return dll_tls_keyed_by_uid_.value();
    }

    void lib_manager::adapt_svcs_to_rom() {
        // EUSER ordinal of RMutex::Wait(), whose first call goes to the Exec::MutexWait stub.
        static constexpr std::uint32_t MUTEX_WAIT_ORDINAL = 922;
        static constexpr std::uint32_t BELLE_FP2_MUTEX_WAIT_SVC = 0xEF000013;
        static constexpr int MAX_PROLOGUE_HALFWORDS = 8;

        if (svcs_adapted_ || (kern_->get_epoc_version() < epocver::epoc95)) {
            return;
        }

        svcs_adapted_ = true;

        codeseg_ptr euser = load(guest_path(u"Z:\\sys\\bin\\euser.dll"));
        const address wait_func = euser ? euser->lookup_no_relocate(MUTEX_WAIT_ORDINAL) : 0;
        if (!(wait_func & 1)) {
            return;
        }

        const std::uint16_t *code = reinterpret_cast<const std::uint16_t *>(mem_->get_real_pointer(wait_func & ~1));
        if (!code) {
            return;
        }

        address stub = 0;
        for (int i = 0; i + 1 < MAX_PROLOGUE_HALFWORDS; i++) {
            const std::uint16_t hi = code[i];
            const std::uint16_t lo = code[i + 1];

            // Thumb-2 BL (lo bit 12 set) or BLX to ARM (clear).
            if (((hi & 0xF800) != 0xF000) || ((lo & 0xC000) != 0xC000)) {
                continue;
            }

            const std::uint32_t s = (hi >> 10) & 1;
            const std::uint32_t i1 = 1 - (((lo >> 13) & 1) ^ s);
            const std::uint32_t i2 = 1 - (((lo >> 11) & 1) ^ s);
            std::int32_t offset = static_cast<std::int32_t>((s << 24) | (i1 << 23) | (i2 << 22) | ((hi & 0x3FF) << 12) | ((lo & 0x7FF) << 1));
            if (s) {
                offset -= (1 << 25);
            }

            const address pc = (wait_func & ~1) + i * 2 + 4;
            stub = (lo & 0x1000) ? (pc + offset) : ((pc & ~3) + offset);
            break;
        }

        const std::uint32_t *stub_code = stub ? reinterpret_cast<const std::uint32_t *>(mem_->get_real_pointer(stub & ~1)) : nullptr;
        if (!stub_code || (*stub_code != BELLE_FP2_MUTEX_WAIT_SVC)) {
            return;
        }

        epoc::register_epocv10_belle_fp2(*this);
        LOG_INFO(KERNEL, "Using the Belle FP2 executive call numbering");
    }

    codeseg_ptr lib_manager::load(const guest_path &name) {
        bool is_driver_lib = false;

        if (kern_->is_eka1()) {
            const guest_path filename(eka2l1::filename(name));
            for (std::size_t i = 0; i < LDD_SKIP_LOAD_LIST.size(); i++) {
                if (filename == LDD_SKIP_LOAD_LIST[i]) {
                    is_driver_lib = true;
                    break;
                }
            }
        }
    
        auto load_depend_on_drive = [&](const guest_path &lib_path, const bool is_driver_lib = false) -> codeseg_ptr {
            symfile f = io_->open_file(lib_path, READ_MODE | BIN_MODE | additional_mode_);
            if (!f) {
                LOG_ERROR(KERNEL, "Can't open {}", common::ucs2_to_utf8(lib_path));
                return nullptr;
            }

            if (auto replacement = load_replacement_image(lib_path, f.get())) {
                return load_as_e32img(*replacement, lib_path);
            }

            eka2l1::ro_file_stream image_data_stream(f.get());

            const bool is_e32 = loader::is_e32img(reinterpret_cast<common::ro_stream *>(&image_data_stream));
            bool is_rom = !is_e32 && (f->is_in_rom() || (kern_->get_epoc_version() == epocver::epoc91));

            if (!is_e32 && !is_rom && kern_->is_eka1()) {
                const address code_address = peek_rom_image_code_address(reinterpret_cast<common::ro_stream *>(&image_data_stream), kern_->get_epoc_version());

                if (code_address != 0) {
                    // The ROM of the dump may not reach this image, but the Z: dump holds it.
                    stage_images_outside_core();
                    is_rom = (mem_->get_real_pointer(code_address) != nullptr);

                    // Running one would use its empty import slots.
                    for (const auto &range : unrepaired_tail_images_) {
                        if ((code_address >= range.first) && (code_address < range.second)) {
                            LOG_ERROR(KERNEL, "{} lies past the end of the ROM and can not be repaired, not loading it", common::ucs2_to_utf8(lib_path));
                            return nullptr;
                        }
                    }
                }
            }

            if (is_rom) {
                auto romimg = loader::parse_romimg(reinterpret_cast<common::ro_stream *>(&image_data_stream), mem_, kern_->get_epoc_version(), is_driver_lib);
                if (!romimg) {
                    return nullptr;
                }

                if ((kern_->get_epoc_version() == epocver::epoc91)
                    && !stage_rom_image_outside_core(reinterpret_cast<common::ro_stream *>(&image_data_stream),
                        romimg->header.code_address)) {
                    return nullptr;
                }

                return load_as_romimg(*romimg, lib_path, is_driver_lib);
            } else {
                auto e32img = loader::parse_e32img(reinterpret_cast<common::ro_stream *>(&image_data_stream));
                if (!e32img) {
                    return nullptr;
                }

                return load_as_e32img(*e32img, lib_path);
            }

            return nullptr;
        };

        guest_path lib_path(name);

        // A Symbian absolute path can be rooted without naming a drive (for
        // example, "\\sys\\bin\\foo.dll"). Resolve that form against each
        // mounted drive instead of treating it as a complete VFS path.
        if (eka2l1::has_root_dir(lib_path) && eka2l1::root_name(lib_path, true).empty()) {
            for (drive_number drv = drive_a; drv <= drive_z; drv = static_cast<drive_number>(static_cast<int>(drv) + 1)) {
                guest_path candidate(std::u16string(1, drive_to_char16(drv)));
                candidate += u':';
                candidate += lib_path;

                if (io_->exist(candidate)) {
                    if (codeseg_ptr result = load_depend_on_drive(candidate, is_driver_lib)) {
                        result->set_full_path(candidate);
                        return result;
                    }
                }
            }

            return nullptr;
        }

        // Create a new codeseg, we should try search these files
        // Absolute yet ?
        if (!eka2l1::has_root_dir(lib_path)) {
            auto org_root_name = eka2l1::root_name(lib_path, true);
            auto fname = eka2l1::filename(lib_path, true);
            const bool is_bare_name = !fname.empty() && org_root_name.empty() && eka2l1::file_directory(lib_path, true).empty();

            // Nope ? We need to cycle through all possibilities
            for (std::size_t i = 0; i < search_paths.size(); i++) {
                bool only_once = eka2l1::has_root_name(search_paths[i]);

                if (only_once && !org_root_name.empty()) {
                    continue;
                }

                for (drive_number drv = drive_a; drv <= drive_z; drv = static_cast<drive_number>(static_cast<int>(drv) + 1)) {
                    const char16_t drvc = drive_to_char16(drv);

                    if (!org_root_name.empty()) {
                        lib_path = org_root_name;
                    } else {
                        if (!only_once) {
                            lib_path = guest_path(std::u16string(1, drvc));
                            lib_path += u':';
                        } else {
                            lib_path.clear();
                        }
                    }

                    lib_path += search_paths[i];
                    lib_path += fname;

                    if (io_->exist(lib_path)) {
                        auto result = load_depend_on_drive(lib_path, is_driver_lib);
                        if (result != nullptr) {
                            result->set_full_path(lib_path);
                            return result;
                        }
                    }

                    if (only_once || !org_root_name.empty())
                        break;
                }
            }

            // Symbian's loader resolves bare library names against already-loaded modules.
            if (is_bare_name) {
                if (codeseg_ptr loaded = kern_->get_by_name<kernel::codeseg>(get_e32_codeseg_name_from_path(name))) {
                    return loaded;
                }
            }

            return nullptr;
        }

        if (!io_->exist(lib_path)) {
            return nullptr;
        }

        // Add the codeseg that trying to be loaded path to search path, for dependencies search.
        search_paths.insert(search_paths.begin(), eka2l1::file_directory(lib_path, true));

        if (auto cs = load_depend_on_drive(lib_path, is_driver_lib)) {
            cs->set_full_path(lib_path);
            search_paths.erase(search_paths.begin());
            return cs;
        }

        search_paths.erase(search_paths.begin());
        return nullptr;
    }

    void lib_manager::jump_trampoline_through_svc() {
        arm::core *cpu = kern_->get_cpu();
        const bool thumb = (cpu->get_cpsr() & 0x20) != 0;

        // CPU backends advance PC before invoking the SVC handler. The
        // trampoline map is keyed by the address at which the SVC was
        // installed, so recover that instruction address before lookup.
        const address lookup_addr = (cpu->get_pc() - (thumb ? 2 : 4)) | (thumb ? 1 : 0);

        auto branch_to = [cpu](const address target) {
            std::uint32_t cpsr = cpu->get_cpsr() & ~0x20;
            if (target & 1) {
                cpsr |= 0x20;
            }
            cpu->set_cpsr(cpsr);
            cpu->set_pc(target & ~1);
        };

        auto ite = trampoline_lookup_.find(lookup_addr);
        if (ite != trampoline_lookup_.end()) {
            branch_to(ite->second);
        } else {
            LOG_ERROR(KERNEL, "Unable to find jump for patched address 0x{:X} (impossible)", lookup_addr);
            branch_to(cpu->get_lr());
        }
    }

    bool lib_manager::call_svc(sid svcnum) {
        // Lock the kernel so SVC call can operate in safety
        kern_->lock();
        
        // Trampoline lookup here
        if (svcnum == 0xFF) {
            jump_trampoline_through_svc();
            kern_->unlock();

            return true;
        }

        auto res = svc_funcs_.find(svcnum);

        if (res == svc_funcs_.end()) {
            LOG_ERROR(KERNEL, "Unimplement system call: 0x{:X}!", svcnum);

            kern_->unlock();
            return false;
        }

        const epoc_import_func &func = res->second;

        if (kern_->get_config()->log_svc) {
            LOG_TRACE(KERNEL, "Calling SVC 0x{:x} {}", svcnum, func.name);
        }

        func.func(kern_, kern_->crr_process(), kern_->get_cpu());

        kern_->unlock();
        return true;
    }

    bool lib_manager::build_eka1_thread_bootstrap_code() {
        static constexpr const char *BOOTSTRAP_CHUNK_NAME = "EKA1ThreadBootstrapCodeChunk";
        bootstrap_chunk_ = kern_->create<kernel::chunk>(kern_->get_memory_system(), nullptr, BOOTSTRAP_CHUNK_NAME,
            0, 0x1000, 0x1000, prot_read_write_exec, kernel::chunk_type::normal, kernel::chunk_access::rom,
            kernel::chunk_attrib::none);

        if (!bootstrap_chunk_) {
            LOG_ERROR(KERNEL, "Failed to create bootstrap chunk for EKA1 thread!");
            return false;
        }

        codeseg_ptr userlib = load(guest_path(u"euser.dll"));

        if (!userlib) {
            LOG_ERROR(KERNEL, "Unable to load euser.dll to build EKA1 bootstrap code!");
            return false;
        }

        static constexpr std::uint32_t CHUNK_HEAP_CREATE_FUNC_ORDINAL = 166;
        static constexpr std::uint32_t THREAD_EXIT_FUNC_ORDINAL = 397;
        static constexpr std::uint32_t HEAP_SWITCH_FUNC_ORDINAL = 1127;

        const address chunk_heap_create_func_addr = userlib->lookup(nullptr, CHUNK_HEAP_CREATE_FUNC_ORDINAL);
        const address heap_switch_func_addr = userlib->lookup(nullptr, HEAP_SWITCH_FUNC_ORDINAL);
        const address thread_exit_func_addr = userlib->lookup(nullptr, THREAD_EXIT_FUNC_ORDINAL);

        common::cpu_info info;
        info.bARMv7 = false;
        info.bASIMD = false;

        common::armgen::armx_emitter emitter(reinterpret_cast<std::uint8_t *>(bootstrap_chunk_->host_base()), info);

        // SP should points to the thread info struct
        entry_points_call_routine_ = emitter.get_code_pointer();

        const std::uint32_t STATIC_CALL_LIST_SVC_FAKE = 0xFE;
        const std::uint32_t TOTAL_EP_TO_ALLOC = 100;

        /* CODE FOR DLL's ENTRY POINTS INVOKE */
        emitter.PUSH(6, common::armgen::R3, common::armgen::R4, common::armgen::R5, common::armgen::R6, common::armgen::R7, common::armgen::R_LR);

        // Allocate entry point addresses on stack, plus also allocate the total entry point count
        emitter.MOVI2R(common::armgen::R3, TOTAL_EP_TO_ALLOC * sizeof(address) + sizeof(std::uint32_t));
        emitter.SUB(common::armgen::R_SP, common::armgen::R_SP, common::armgen::R3);
        emitter.MOVI2R(common::armgen::R3, TOTAL_EP_TO_ALLOC); // Assign allocated entry point count
        emitter.STR(common::armgen::R3, common::armgen::R_SP); // Store it to the count variable.
        emitter.MOV(common::armgen::R5, common::armgen::R0); // Store dll entry point invoke reason in R5

        emitter.MOV(common::armgen::R0, common::armgen::R_SP); // First arugment is pointer to total number of entry point
        emitter.ADD(common::armgen::R1, common::armgen::R_SP, sizeof(std::uint32_t)); // Second argument is pointer to EP array

        // The SVC call convention on EKA1 assigns PC after SVC with LR, which is horrible, we gotta follow it
        emitter.MOV(common::armgen::R_LR, common::armgen::R_PC); // This PC will skip forwards to the POP, no need to add or sub more thing.
        emitter.SVC(STATIC_CALL_LIST_SVC_FAKE); // Call SVC StaticCallList, our own SVC :D

        emitter.MOV(common::armgen::R6, 0);
        emitter.LDR(common::armgen::R4, common::armgen::R_SP); // R4 is total of entry point to iterate.
        emitter.SUB(common::armgen::R4, common::armgen::R4, 1);
        emitter.ADD(common::armgen::R_SP, common::armgen::R_SP, sizeof(std::uint32_t)); // Free our count variable

        std::uint8_t *loop_continue_ptr = emitter.get_writeable_code_ptr();
        emitter.CMP(common::armgen::R6, common::armgen::R4);

        common::armgen::fixup_branch entry_point_call_loop_done = emitter.B_CC(common::cc_flags::CC_GE);

        emitter.MOV(common::armgen::R0, common::armgen::R5); // Move in the entry point invoke reason, in case other function trashed this out.
        emitter.LSL(common::armgen::R12, common::armgen::R6, 2); // Calculate the offset of this entry point, 4 bytes
        emitter.ADD(common::armgen::R12, common::armgen::R12, common::armgen::R_SP);
        emitter.LDR(common::armgen::R12, common::armgen::R12); // Jump
        emitter.BL(common::armgen::R12);
        emitter.ADD(common::armgen::R6, common::armgen::R6, 1);
        emitter.B(loop_continue_ptr);

        emitter.set_jump_target(entry_point_call_loop_done);

        emitter.MOVI2R(common::armgen::R3, TOTAL_EP_TO_ALLOC * sizeof(address));
        emitter.ADD(common::armgen::R_SP, common::armgen::R_SP, common::armgen::R3);
        emitter.POP(6, common::armgen::R3, common::armgen::R4, common::armgen::R5, common::armgen::R6, common::armgen::R7, common::armgen::R_PC);

        emitter.flush_lit_pool();

        /* CODE FOR THREAD INITIALIZATION */
        thread_entry_routine_ = emitter.get_code_pointer();

        emitter.MOV(common::armgen::R4, common::armgen::R1); // Info struct in R1 to R4

        // Check the allocator in the thread create info
        emitter.LDR(common::armgen::R0, common::armgen::R4, offsetof(kernel::epoc9_std_epoc_thread_create_info, allocator));
        emitter.CMP(common::armgen::R0, 0);
        common::armgen::fixup_branch allocator_unavail_block = emitter.B_CC(common::CC_EQ);

        // Block: allocator available, switch it
        emitter.MOVI2R(common::armgen::R12, heap_switch_func_addr);
        emitter.BL(common::armgen::R12);
        common::armgen::fixup_branch allocator_setup_done = emitter.B();

        emitter.set_jump_target(allocator_unavail_block);
        emitter.MOV(common::armgen::R0, 0);
        emitter.LDR(common::armgen::R1, common::armgen::R4, offsetof(kernel::epoc9_std_epoc_thread_create_info, heap_min));
        emitter.LDR(common::armgen::R2, common::armgen::R4, offsetof(kernel::epoc9_std_epoc_thread_create_info, heap_max));
        emitter.MOVI2R(common::armgen::R3, 0x1000); // Grow by

        emitter.MOVI2R(common::armgen::R12, chunk_heap_create_func_addr);
        emitter.BL(common::armgen::R12);

        // Switch the heap
        emitter.MOVI2R(common::armgen::R12, heap_switch_func_addr);
        emitter.BL(common::armgen::R12);

        emitter.set_jump_target(allocator_setup_done);

        // DLL entry points may allocate from the thread heap.
        emitter.MOV(common::armgen::R0, kernel::dll_reason_thread_attach);
        emitter.BL(entry_points_call_routine_);

        // Jump to our friend
        // Load userdata to first argument.
        emitter.LDR(common::armgen::R0, common::armgen::R4, offsetof(kernel::epoc9_std_epoc_thread_create_info, ptr));
        emitter.LDR(common::armgen::R12, common::armgen::R4, offsetof(kernel::epoc9_std_epoc_thread_create_info, func_ptr));

        // Pop our struct friend from the stack
        emitter.ADD(common::armgen::R_SP, common::armgen::R_SP, sizeof(kernel::epoc9_std_epoc_thread_create_info));
        emitter.BL(common::armgen::R12);

        // Exit the thread, reason is already in R0 after calling our friend.
        emitter.MOVI2R(common::armgen::R12, thread_exit_func_addr);
        emitter.BL(common::armgen::R12);

        emitter.flush_lit_pool();

        return true;
    }

    lib_manager::lib_manager(kernel_system *kerns, io_system *ios, memory_system *mems)
        : kern_(kerns)
        , io_(ios)
        , mem_(mems)
        , bootstrap_chunk_(nullptr)
        , rom_drv_(drive_invalid)
        , additional_mode_(0)
        , entry_points_call_routine_(nullptr)
        , thread_entry_routine_(nullptr) {
        hle::symbols sb;
        std::string lib_name;

#define LIB(x) lib_name = #x;
#define EXPORT(x, y) \
    sb.push_back(x);
#define ENDLIB()                       \
    lib_symbols.emplace(lib_name, sb); \
    sb.clear();

        if (kern_->get_epoc_version() == epocver::epoc6) {
            //  #include <bridge/epoc6_n.def>
        } else {
            // #include <bridge/epoc9_n.def>
        }

#undef LIB
#undef EXPORT
#undef ENLIB

        switch (kern_->get_epoc_version()) {
        case epocver::epoc6:
        case epocver::epoc70:
            epoc::register_epocv6(*this);
            break;

        case epocver::epoc7:
            // For now seems to match exactly
            epoc::register_epocv80(*this);
            break;

        case epocver::epoc80:
            epoc::register_epocv80(*this);
            break;

        case epocver::epoc81a:
            epoc::register_epocv81a(*this);
            break;

        case epocver::epoc94:
            epoc::register_epocv94(*this);
            break;

        case epocver::epoc91:
            epoc::register_epocv91(*this);
            break;

        case epocver::epoc93fp1:
        case epocver::epoc93fp2:
            epoc::register_epocv93(*this);
            break;

        case epocver::epoc95:
        case epocver::epoc10:
            epoc::register_epocv10(*this);
            break;

        default:
            break;
        }

        if (kern_->is_eka1()) {
            search_paths.emplace_back(u"\\System\\Libs\\");
            search_paths.emplace_back(u"\\System\\Programs\\");
            search_paths.emplace_back(u"\\System\\Fep\\");
        } else {
            search_paths.emplace_back(u"\\Sys\\Bin\\");

            // Circumvent ROM vs ROFS issue at the moment.
            additional_mode_ = PREFER_PHYSICAL;
        }
    }

    lib_manager::~lib_manager() {
        svc_funcs_.clear();
    }

    system *lib_manager::get_sys() {
        return kern_->get_system();
    }

    address lib_manager::get_entry_point_call_routine_address() const {
        if (!entry_points_call_routine_) {
            return 0;
        }

        return static_cast<address>(entry_points_call_routine_ - reinterpret_cast<std::uint8_t *>(bootstrap_chunk_->host_base())) + bootstrap_chunk_->base(nullptr).ptr_address();
    }

    address lib_manager::get_thread_entry_routine_address() const {
        if (!thread_entry_routine_) {
            return 0;
        }

        return static_cast<address>(thread_entry_routine_ - reinterpret_cast<std::uint8_t *>(bootstrap_chunk_->host_base())) + bootstrap_chunk_->base(nullptr).ptr_address();
    }
}

namespace eka2l1::epoc {
    bool get_image_info(hle::lib_manager *mngr, const guest_path &name, epoc::lib_info &linfo) {
        auto imgs = mngr->try_search_and_parse(name);
        LOG_TRACE(KERNEL, "Get Info of {}", common::ucs2_to_utf8(name));

        if (!imgs.first && !imgs.second) {
            return false;
        }

        if (!imgs.first && imgs.second) {
            auto &rimg = imgs.second;

            linfo.uid1 = rimg->header.uid1;
            linfo.uid2 = rimg->header.uid2;
            linfo.uid3 = rimg->header.uid3;
            linfo.secure_id = rimg->header.sec_info.secure_id;
            linfo.caps[0] = rimg->header.sec_info.cap1;
            linfo.caps[1] = rimg->header.sec_info.cap2;
            linfo.vendor_id = rimg->header.sec_info.vendor_id;
            linfo.major = rimg->header.major;
            linfo.minor = rimg->header.minor;

            return true;
        }

        auto &eimg = imgs.first;
        memcpy(&linfo.uid1, &eimg->header.uid1, 12);

        linfo.secure_id = eimg->header_extended.info.secure_id;
        linfo.caps[0] = eimg->header_extended.info.cap1;
        linfo.caps[1] = eimg->header_extended.info.cap2;
        linfo.vendor_id = eimg->header_extended.info.vendor_id;
        linfo.major = eimg->header.major;
        linfo.minor = eimg->header.minor;

        return true;
    }

    std::int32_t get_image_info_from_stream(common::ro_stream *stream, epoc::lib_info &linfo) {
        loader::e32img_header header;
        loader::e32img_header_extended header_extended;
        [[maybe_unused]] epocver ver_use = epocver::epoc94;
        [[maybe_unused]] std::uint32_t uncomp_size = 0;

        const std::int32_t error = loader::parse_e32img_header(stream, header, header_extended, uncomp_size, ver_use);
        if (error != epoc::error_none) {
            return error;
        }

        memcpy(&linfo.uid1, &header.uid1, 12);

        linfo.secure_id = header_extended.info.secure_id;
        linfo.caps[0] = header_extended.info.cap1;
        linfo.caps[1] = header_extended.info.cap2;
        linfo.vendor_id = header_extended.info.vendor_id;
        linfo.major = header.major;
        linfo.minor = header.minor;

        return epoc::error_none;
    }
}
