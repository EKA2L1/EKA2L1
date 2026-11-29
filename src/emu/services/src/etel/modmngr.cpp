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

#include <services/etel/line.h>
#include <services/etel/modmngr.h>
#include <services/etel/phone.h>

#include <common/algorithm.h>
#include <common/cvt.h>
#include <common/log.h>
#include <common/path.h>

#include <kernel/kernel.h>
#include <vfs/vfs.h>

namespace eka2l1::epoc::etel {
    module_manager::module_manager() {
    }

    bool module_manager::load_tsy(kernel_system *kern, io_system *io, const kernel::uid borrowed_session, const std::string &module_name) {
        const std::string module_lowercased = common::lowercase_string(eka2l1::replace_extension(eka2l1::filename(module_name), ""));
        auto find_result = std::find_if(loaded_.begin(), loaded_.end(), [module_lowercased](const tsy_module_info &info) {
            return info.name_ == module_lowercased;
        });

        if (find_result != loaded_.end()) {
            // The module already loaded.
            if (!std::binary_search(find_result->used_sessions_.begin(), find_result->used_sessions_.end(), borrowed_session)) {
                find_result->used_sessions_.push_back(borrowed_session);
                std::sort(find_result->used_sessions_.begin(), find_result->used_sessions_.end());
            }

            return true;
        }

        LOG_TRACE(SERVICE_ETEL, "Loading TSY temporary stubbed with module name {}", module_name);

        epoc::etel_line_info line_info;
        line_info.hook_sts_ = epoc::etel_line_hook_sts_off;
        line_info.sts_ = epoc::etel_line_status_idle;
        line_info.last_call_added_.set_length(nullptr, 0);
        line_info.last_call_answering_.set_length(nullptr, 0);

        // The common TSY always reports these four lines, in this order. Clients open a line by the
        // name at a fixed index without checking the result, so every index must resolve.
        struct line_layout {
            const char *name_;
            std::uint32_t caps_;
        };

        static constexpr line_layout TSY_LINES[] = {
            { "Voice1", epoc::etel_line_caps_voice | epoc::etel_line_caps_event_incoming_call },
            { "Voice2", epoc::etel_line_caps_aux_voice | epoc::etel_line_caps_event_incoming_call },
            { "Data", epoc::etel_line_caps_data | epoc::etel_line_caps_event_incoming_call },
            { "Fax", epoc::etel_line_caps_fax | epoc::etel_line_caps_event_incoming_call }
        };

        std::vector<etel_module_entry> line_entries;
        for (const line_layout &layout : TSY_LINES) {
            etel_module_entry line_entry;
            line_entry.tsy_name_ = module_lowercased;
            line_entry.entity_ = std::make_unique<etel_line>(line_info, layout.name_, layout.caps_);
            line_entries.push_back(std::move(line_entry));
        }

        etel_module_entry phone_entry;
        phone_entry.tsy_name_ = module_lowercased;

        epoc::etel_phone_info phone_info;
        phone_info.exts_ = 0;
        phone_info.network_ = epoc::etel_network_type_mobile_digital;

        static constexpr const char16_t *LEGACY_TSY_PHONE_NAME = u"Calypso";
        static constexpr const char16_t *MORDENIZE_TSY_PHONE_NAME = u"DefaultPhone";

        std::u16string phone_name_meme = MORDENIZE_TSY_PHONE_NAME;
        if (kern->get_epoc_version() <= epocver::epoc6) {
            phone_name_meme = LEGACY_TSY_PHONE_NAME;
        }

        phone_info.phone_name_.assign(nullptr, phone_name_meme);

        auto phone_obj = std::make_unique<etel_phone>(phone_info);
        for (etel_module_entry &line_entry : line_entries) {
            phone_obj->lines_.push_back(reinterpret_cast<etel_line *>(line_entry.entity_.get()));
        }

        // Native call handling opens all four standard lines even while offline.
        // Each line has independent status and notification subscriptions.
        const std::pair<const char *, std::uint32_t> extra_lines[] = {
            { "Voice2", epoc::etel_line_caps_voice },
            { "Data", epoc::etel_line_caps_data },
            { "Fax", epoc::etel_line_caps_fax }
        };
        for (const auto &[name, caps] : extra_lines) {
            etel_module_entry entry;
            entry.tsy_name_ = module_lowercased;
            auto line = std::make_unique<etel_line>(line_info, name, caps);
            phone_obj->lines_.push_back(line.get());
            entry.entity_ = std::move(line);
            entries_.push_back(std::move(entry));
        }

        phone_entry.entity_ = std::move(phone_obj);

        entries_.push_back(std::move(phone_entry));
        for (etel_module_entry &line_entry : line_entries) {
            entries_.push_back(std::move(line_entry));
        }

        tsy_module_info info;
        info.name_ = module_lowercased;
        info.used_sessions_.push_back(borrowed_session);

        // Find a free slot actually
        find_result = std::find_if(loaded_.begin(), loaded_.end(), [module_lowercased](const tsy_module_info &info) {
            return info.used_sessions_.empty();
        });

        if (find_result != loaded_.end()) {
            *find_result = info;
        } else {
            loaded_.push_back(info);
        }

        return true;
    }

    bool module_manager::close_tsy(io_system *io, const kernel::uid borrowed, const std::string &module_name) {
        const std::string module_lowercased = common::lowercase_string(eka2l1::replace_extension(eka2l1::filename(module_name), ""));

        auto name_res = std::find_if(loaded_.begin(), loaded_.end(), [module_lowercased](const tsy_module_info &info) {
            return info.name_ == module_lowercased;
        });

        if (name_res == loaded_.end()) {
            return false;
        }

        auto borrow_res = std::lower_bound(name_res->used_sessions_.begin(), name_res->used_sessions_.end(), borrowed);

        if ((borrow_res == name_res->used_sessions_.end()) || (*borrow_res != borrowed)) {
            return false;
        }

        // The order should stay the same when we remove one integer
        name_res->used_sessions_.erase(borrow_res);

        if (name_res->used_sessions_.empty()) {
            auto entry_res = std::remove_if(entries_.begin(), entries_.end(),
                [=](const auto &entry) {
                    if (common::lowercase_string(entry.tsy_name_) == module_lowercased) {
                        return true;
                    }
                    return false;
                });

            entries_.erase(entry_res, entries_.end());
        }

        return true;
    }

    void module_manager::unload_from_sessions(io_system *io, const kernel::uid borrowed_session) {
        for (std::size_t i = 0; i < loaded_.size(); i++) {
            if (std::binary_search(loaded_[i].used_sessions_.begin(), loaded_[i].used_sessions_.end(), borrowed_session)) {
                close_tsy(io, borrowed_session, loaded_[i].name_);
            }
        }
    }

    std::optional<std::uint32_t> module_manager::get_entry_real_index(const std::uint32_t respective_index, const etel_entry_type type) {
        std::uint32_t matched = 0;
        for (std::uint32_t i = 0; i < entries_.size(); ++i) {
            if (entries_[i].entity_->type() == type && matched++ == respective_index) {
                return i;
            }
        }
        return std::nullopt;
    }

    bool module_manager::get_entry(const std::uint32_t real_index, etel_module_entry **entry) {
        if (real_index >= entries_.size()) {
            return false;
        }

        *entry = &entries_[real_index];
        return true;
    }

    bool module_manager::get_entry_by_name(const std::string &name, etel_module_entry **entry) {
        auto result = std::find_if(entries_.begin(), entries_.end(), [name](etel_module_entry &search_entry) {
            if (search_entry.entity_->type() == etel_entry_phone) {
                etel_phone &phone = static_cast<etel_phone &>(*search_entry.entity_);
                return common::ucs2_to_utf8(phone.info_.phone_name_.to_std_string(nullptr)) == name;
            }

            return false;
        });

        if (result == entries_.end()) {
            return false;
        }

        *entry = &(*result);
        return true;
    }

    std::size_t module_manager::total_entries(const etel_entry_type type) const {
        std::size_t total = 0;

        for (std::size_t i = 0; i < entries_.size(); i++) {
            if (entries_[i].entity_->type() == type) {
                total++;
            }
        }

        return total;
    }
}