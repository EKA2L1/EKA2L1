/*
 * Copyright (c) 2026 EKA2L1 Team.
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
#include <vfs/journal.h>
#include <vfs/vfs.h>

#include <common/fileutils.h>
#include <common/log.h>
#include <common/path.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace eka2l1 {
    static std::filesystem::path to_std_path(const host_path &path) {
        return std::filesystem::path(std::u8string(path.begin(), path.end()));
    }

    static guest_path without_trailing_separator(guest_path path) {
        while (!path.empty() && eka2l1::is_separator(path.back())) {
            path.pop_back();
        }

        return path;
    }

    static bool read_whole(const host_path &path, std::vector<std::uint8_t> &data) {
        FILE *f = common::open_c_file(path, "rb");

        if (!f) {
            return false;
        }

        std::uint8_t buffer[0x4000];
        std::size_t got = 0;

        while ((got = std::fread(buffer, 1, sizeof(buffer), f)) != 0) {
            data.insert(data.end(), buffer, buffer + got);
        }

        const bool good = !std::ferror(f);
        std::fclose(f);

        return good;
    }

    static bool write_whole(const host_path &path, const std::vector<std::uint8_t> &data) {
        FILE *f = common::open_c_file(path, "wb");

        if (!f) {
            return false;
        }

        const bool good = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        return (std::fclose(f) == 0) && good;
    }

    file_journal::file_journal(io_system &io)
        : io_(io) {
    }

    void file_journal::collect() {
        for (std::size_t i = layers_.size(); i-- > 0;) {
            if (!layers_[i].mark.expired()) {
                continue;
            }

            // The layer below also needs these changes, but knows the older content better
            if (i > 0) {
                layers_[i - 1].records.merge(layers_[i].records);
            }

            layers_.erase(layers_.begin() + i);
        }
    }

    file_journal::mark_type file_journal::mark() {
        collect();

        mark_type token = std::make_shared<char>();
        layers_.push_back({ token, {} });

        return token;
    }

    void file_journal::keep(const guest_path &path) {
        record_map &records = layers_.back().records;

        if (path.empty() || (records.find(path) != records.end())) {
            return;
        }

        const std::optional<host_path> real = io_.get_raw_path(path);

        if (!real) {
            return;
        }

        record kept;

        if (!common::exists(*real)) {
            // Creating it may also create the directories above
            const guest_path parent = without_trailing_separator(path.parent());

            if (!parent.empty() && (parent != path)) {
                keep(parent);
            }
        } else if (common::is_file(*real, common::FILE_DIRECTORY)) {
            kept.kind = entry_kind::directory;
        } else {
            kept.kind = entry_kind::file;

            if (!read_whole(*real, kept.data)) {
                LOG_ERROR(VFS, "Can't keep the content of {}, it won't be rolled back", path);
                return;
            }

            std::error_code err;
            const auto modified = std::filesystem::last_write_time(to_std_path(*real), err);

            if (!err) {
                kept.modified = static_cast<std::int64_t>(modified.time_since_epoch().count());
            }
        }

        records.emplace(path, std::move(kept));
    }

    void file_journal::keep_tree(const guest_path &source, const guest_path *target) {
        keep(source);

        if (target) {
            keep(*target);
        }

        const std::optional<host_path> real = io_.get_raw_path(source);

        if (!real || !common::is_file(*real, common::FILE_DIRECTORY)) {
            return;
        }

        auto iterator = common::make_directory_iterator(*real, "");

        if (!iterator) {
            return;
        }

        common::dir_entry entry;

        while (iterator->is_valid() && (iterator->next_entry(entry) == 0)) {
            if ((entry.name == ".") || (entry.name == "..")) {
                continue;
            }

            const guest_path name = guest_path::from_utf8(entry.name.utf8());
            const guest_path source_child = source + u'\\' + name;

            if (target) {
                const guest_path target_child = *target + u'\\' + name;
                keep_tree(source_child, &target_child);
            } else {
                keep_tree(source_child, nullptr);
            }
        }
    }

    void file_journal::touch(const guest_path &path) {
        if (layers_.empty()) {
            return;
        }

        collect();

        if (!layers_.empty()) {
            keep(without_trailing_separator(path));
        }
    }

    void file_journal::touch_move(const guest_path &source, const guest_path &target) {
        if (layers_.empty()) {
            return;
        }

        collect();

        if (!layers_.empty()) {
            const guest_path to = without_trailing_separator(target);
            keep_tree(without_trailing_separator(source), &to);
        }
    }

    void file_journal::restore(const record_map &records) {
        // Children sort after their directory
        for (auto it = records.rbegin(); it != records.rend(); ++it) {
            const std::optional<host_path> real = io_.get_raw_path(it->first);

            if (!real || !common::exists(*real)) {
                continue;
            }

            const bool is_dir = common::is_file(*real, common::FILE_DIRECTORY);
            const bool want_dir = (it->second.kind == entry_kind::directory);

            if ((it->second.kind == entry_kind::absent) || (is_dir != want_dir)) {
                // A trailing separator tells common::remove to remove a directory on Windows
                const host_path target = (is_dir && (real->back() != '/') && (real->back() != '\\')) ? (*real + '/') : *real;

                if (!common::remove(target)) {
                    LOG_WARN(VFS, "Can't remove {} while rolling back", it->first);
                }
            }
        }

        for (const auto &[path, kept] : records) {
            const std::optional<host_path> real = io_.get_raw_path(path);

            if (!real || (kept.kind == entry_kind::absent)) {
                continue;
            }

            if (kept.kind == entry_kind::directory) {
                if (!common::exists(*real)) {
                    common::create_directory(*real);
                }

                continue;
            }

            if (!write_whole(*real, kept.data)) {
                LOG_ERROR(VFS, "Can't restore {} while rolling back", path);
                continue;
            }

            if (kept.modified) {
                using file_time = std::filesystem::file_time_type;

                std::error_code err;
                std::filesystem::last_write_time(to_std_path(*real),
                    file_time(file_time::duration(static_cast<file_time::rep>(*kept.modified))), err);
            }
        }

        common::invalidate_folded_directory_indexes();
    }

    bool file_journal::rollback(const mark_type &mark) {
        collect();

        const auto target = std::find_if(layers_.begin(), layers_.end(), [&mark](const layer &entry) {
            return entry.mark.lock() == mark;
        });

        if (!mark || (target == layers_.end())) {
            return false;
        }

        record_map wanted;

        for (auto it = target; it != layers_.end(); ++it) {
            for (const auto &[path, kept] : it->records) {
                wanted.emplace(path, kept);
            }
        }

        // The newest mark has to see this as any other change
        for (const auto &[path, kept] : wanted) {
            keep(path);
        }

        restore(wanted);
        return true;
    }
}
