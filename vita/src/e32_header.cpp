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

// Vita adaptation, 2026-12-24. Header parser only, with bounded input.
#include "image.hpp"
#include <common/bytes.h>
#include <cstring>
namespace eka2l1::common {
    enum class seek_where { beg };
    struct ro_stream {
        std::span<const unsigned char> data;
        size_t pos = 0;
        bool ok = true;
        void seek(size_t n, seek_where) { pos = n; }
        void read(void *out, size_t n) {
            if (pos > data.size() || n > data.size() - pos) {
                ok = false;
                return;
            }
            std::memcpy(out, data.data() + pos, n);
            pos += n;
        }
    };
}
namespace eka2l1::crypt {
    // Symbian TCheckedUid uses a pair of CRC16-CCITT values on alternate bytes.
    static uint32_t calculate_checked_uid_checksum(const uint32_t *uids) {
        const auto b = reinterpret_cast<const unsigned char *>(uids);
        uint32_t result = 0;
        for (int k = 0; k < 2; ++k) {
            uint16_t crc = 0;
            for (int i = k; i < 12; i += 2) {
                crc ^= b[i] << 8;
                for (int j = 0; j < 8; ++j)
                    crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
            }
            result |= uint32_t(crc) << (16 * k);
        }
        return result;
    }
}
namespace eka2l1::loader {
    namespace epoc {
        enum { error_none = 0,
            error_argument = -6,
            error_corrupt = -20 };
    }
    static constexpr std::uint32_t E32IMG_SIGNATURE = 0x434F5045;
    std::int32_t parse_e32img_header(common::ro_stream *stream, e32img_header &header, e32img_header_extended &extended,
        std::uint32_t &uncompressed_size, epocver &ver) {
        if (!stream) {
            return epoc::error_argument;
        }

        stream->seek(0, common::seek_where::beg);

        stream->read(&header.uid1, 4);
        stream->read(&header.uid2, 4);
        stream->read(&header.uid3, 4);
        stream->read(&header.check, 4);
        stream->read(&header.sig, 4);

        if (header.sig != E32IMG_SIGNATURE) {
            return epoc::error_corrupt;
        }

        std::uint32_t uid_type[3] = { static_cast<std::uint32_t>(header.uid1), header.uid2, header.uid3 };
        if (crypt::calculate_checked_uid_checksum(uid_type) != header.check) {
            return epoc::error_corrupt;
        }

        std::uint32_t temp = 0;
        stream->read(&temp, 4);

        if ((temp == 0x2000) || (temp == 0x1000)) {
            // Quick hack to determinate if this is an EKA1
            header.cpu = static_cast<loader::e32_cpu>(temp);
            ver = epocver::epoc6;

            stream->read(&temp, 4);
            stream->read(&header.compression_type, 4);

            stream->read(&header.petran_major, 1);
            stream->read(&header.petran_minor, 1);
            stream->read(&header.petran_build, 2);

            // NOTE (pent0): These 8 bytes are time.
            stream->read(&temp, 4);
            stream->read(&temp, 4);

            stream->read(&header.flags, 4);
            stream->read(&header.code_size, 4);
            stream->read(&header.data_size, 4);
            stream->read(&header.heap_size_min, 4);
            stream->read(&header.heap_size_max, 4);
            stream->read(&header.stack_size, 4);
            stream->read(&header.bss_size, 4);
            stream->read(&header.entry_point, 4);
            stream->read(&header.code_base, 4);
            stream->read(&header.data_base, 4);
            stream->read(&header.dll_ref_table_count, 4);
            stream->read(&header.export_dir_offset, 4);
            stream->read(&header.export_dir_count, 4);
            stream->read(&header.text_size, 4);
            stream->read(&header.code_offset, 4);
            stream->read(&header.data_offset, 4);
            stream->read(&header.import_offset, 4);
            stream->read(&header.code_reloc_offset, 4);
            stream->read(&header.data_reloc_offset, 4);

            std::uint32_t priority_val = 0;
            stream->read(&priority_val, 4);

            header.priority = static_cast<std::uint16_t>(priority_val);

            if (!(header.flags & 0xF000000)) {
                header.compression_type = 0;
            }
        } else {
            ver = epocver::epoc94;

            stream->seek(0, common::seek_where::beg);
            stream->read(&header, sizeof(e32img_header));
        }

        if (common::get_system_endian_type() == common::big_endian) {
            header.uid1 = static_cast<e32_img_type>(common::byte_swap(static_cast<std::uint32_t>(header.uid1)));
            header.uid2 = common::byte_swap(header.uid2);
            header.uid3 = common::byte_swap(header.uid3);
            header.check = common::byte_swap(header.check);
            header.sig = common::byte_swap(header.sig);
            header.petran_build = common::byte_swap(header.petran_build);
            header.flags = common::byte_swap(header.flags);
            header.code_size = common::byte_swap(header.code_size);
            header.data_size = common::byte_swap(header.data_size);
            header.heap_size_min = common::byte_swap(header.heap_size_min);
            header.stack_size = common::byte_swap(header.stack_size);
            header.bss_size = common::byte_swap(header.bss_size);
            header.entry_point = common::byte_swap(header.entry_point);
            header.code_base = common::byte_swap(header.code_base);
            header.data_base = common::byte_swap(header.data_base);
            header.dll_ref_table_count = common::byte_swap(header.dll_ref_table_count);
            header.export_dir_offset = common::byte_swap(header.export_dir_offset);
            header.export_dir_count = common::byte_swap(header.export_dir_count);
            header.text_size = common::byte_swap(header.text_size);
            header.code_offset = common::byte_swap(header.code_offset);
            header.data_offset = common::byte_swap(header.data_offset);
            header.code_reloc_offset = common::byte_swap(header.code_reloc_offset);
            header.data_reloc_offset = common::byte_swap(header.data_reloc_offset);
            header.priority = common::byte_swap(header.priority);
        }

        int header_format = (static_cast<int>(header.flags) >> 24) & 0xF;

        if (header_format > 0) {
            stream->read(&uncompressed_size, 4);

            if (header_format == 2) {
                stream->read(&extended.info, sizeof(e32img_vsec_info));
                stream->read(&extended.exception_des, 4);
                stream->read(&extended.spare2, 4);
                stream->read(&extended.export_desc_size, 2);
                stream->read(&extended.export_desc_type, 1);
                stream->read(&extended.export_desc, 1);

                if (common::get_system_endian_type() == common::big_endian) {
                    extended.exception_des = common::byte_swap(extended.exception_des);
                    extended.spare2 = common::byte_swap(extended.spare2);
                    extended.export_desc_size = common::byte_swap(extended.export_desc_size);
                    extended.info.cap1 = common::byte_swap(extended.info.cap1);
                    extended.info.cap2 = common::byte_swap(extended.info.cap2);
                    extended.info.secure_id = common::byte_swap(extended.info.secure_id);
                    extended.info.vendor_id = common::byte_swap(extended.info.vendor_id);
                }
            }

            if (common::get_system_endian_type() == common::big_endian) {
                uncompressed_size = common::byte_swap(uncompressed_size);
            }
        }

        return epoc::error_none;
    }

}
bool Image::parse(std::span<const unsigned char> bytes) {
    static_assert(sizeof(h) == 124);
    h = {};
    if (bytes.size() < sizeof(h))
        return false;
    eka2l1::common::ro_stream stream{ bytes };
    eka2l1::loader::e32img_header_extended ext{};
    uint32_t size = 0;
    return !eka2l1::loader::parse_e32img_header(&stream, h, ext, size, ver) && stream.ok;
}
