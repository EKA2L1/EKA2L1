// Copyright (c) 2026 EKA2L1 Team.
// SPDX-License-Identifier: GPL-2.0-or-later

#include <services/applist/applist.h>
#include <services/fbs/bitmap.h>
#include <common/buffer.h>
#include <common/cvt.h>
#include <common/fileutils.h>
#include <common/path.h>
#include <loader/mbm.h>
#include <loader/mif.h>
#include <system/devices.h>
#include <system/epoc.h>
#include <config/config.h>

#include <cmath>
#include <fstream>
#include <limits>
#include <lunasvg.h>

namespace eka2l1 {
    static std::optional<app_icon_image> allocate_icon(const vec2 &size) {
        if (size.x <= 0 || size.y <= 0 || size.x > std::numeric_limits<std::int32_t>::max() / 4
            || static_cast<std::size_t>(size.x) > std::numeric_limits<std::size_t>::max() / size.y / 4) {
            return std::nullopt;
        }
        return app_icon_image{ size, std::vector<std::uint8_t>(static_cast<std::size_t>(size.x) * size.y * 4) };
    }

    static void premultiply_icon(app_icon_image &icon) {
        for (std::size_t i = 0; i < icon.pixels.size(); i += 4) {
            const std::uint32_t alpha = icon.pixels[i + 3];
            for (std::size_t channel = 0; channel < 3; ++channel) {
                icon.pixels[i + channel] = (icon.pixels[i + channel] * alpha + 127) / 255;
            }
        }
    }

    std::optional<app_icon_image> decode_mbm_app_icon(fbs_server *fbs, common::ro_stream &stream, const epocver version) {
        loader::mbm_file parser(&stream);
        if (!parser.do_read_headers() || parser.sbm_headers.empty()) {
            return std::nullopt;
        }
        auto icon = allocate_icon(parser.sbm_headers[0].size_pixels);
        if (!icon) return std::nullopt;
        common::wo_buf_stream output(icon->pixels.data(), icon->pixels.size());
        if (!epoc::convert_to_rgba8888(fbs, parser, 0, output)) return std::nullopt;

        if (parser.sbm_headers.size() > 1 && parser.sbm_headers[1].size_pixels == icon->size) {
            std::vector<std::uint8_t> mask(icon->pixels.size());
            common::wo_buf_stream mask_output(mask.data(), mask.size());
            if (epoc::convert_to_rgba8888(fbs, parser, 1, mask_output, true)) {
                const auto &header = parser.sbm_headers[1];
                const auto composition = version >= epocver::epoc10
                    ? epoc::icon_mask_composition::alf_canvas : epoc::icon_mask_composition::avkon;
                epoc::apply_icon_mask_alpha(icon->pixels.data(), mask.data(), icon->size.x, icon->size.y,
                    epoc::get_display_mode_from_bpp(header.bit_per_pixels, header.color), composition);
            }
        }
        premultiply_icon(*icon);
        return icon;
    }

    static std::optional<app_icon_image> decode_mif_app_icon(io_system *io, const apa_app_registry &registry,
        const std::string &cache_dir) {
        const std::string cached_path = cache_dir.empty() ? std::string()
            : add_path(cache_dir, fmt::format("debinarized_{:08X}.svg", registry.mandatory_info.uid));
        std::unique_ptr<lunasvg::Document> document;
        if (!cached_path.empty() && common::exists(cached_path)) {
            document = lunasvg::Document::loadFromFile(cached_path);
        }

        if (!document) {
            const std::string original_path = cache_dir.empty() ? std::string()
                : add_path(cache_dir, fmt::format("{:08X}.orig.mif", static_cast<std::uint32_t>(registry.mandatory_info.uid)));

            symfile guest_file;
            std::unique_ptr<ro_file_stream> guest_stream;
            std::unique_ptr<common::ro_std_file_stream> backup_stream;
            common::ro_stream *source = nullptr;

            if (!original_path.empty() && common::exists(original_path)) {
                backup_stream = std::make_unique<common::ro_std_file_stream>(original_path, true);
                if (!backup_stream || !backup_stream->valid()) {
                    return std::nullopt;
                }
                source = backup_stream.get();
            } else {
                guest_file = io->open_file(registry.icon_file_path, READ_MODE | BIN_MODE);
                if (!guest_file) {
                    return std::nullopt;
                }
                guest_stream = std::make_unique<ro_file_stream>(guest_file.get());
                source = guest_stream.get();
            }

            loader::mif_file parser(source);
            int size = 0;
            if (parser.do_parse() && parser.read_mif_entry(0, nullptr, size) && size > 0) {
                std::vector<std::uint8_t> data(size);
                if (parser.read_mif_entry(0, data.data(), size)) {
                    common::wo_growable_buf_stream svg;
                    if (loader::convert_mif_icon_to_svg(data.data(), data.size(), svg)) {
                        const std::string contents = svg.content();
                        document = lunasvg::Document::loadFromData(contents);
                        if (document && !cached_path.empty()) {
                            common::create_directories(cache_dir);
                            bool written = false;
                            {
                                common::wo_std_file_stream cached(cached_path, true);
                                written = cached.valid() && cached.write(contents.data(), contents.size()) == contents.size();
                            }
                            if (!written) common::remove(cached_path);
                        }
                    }
                }
            }
            if (!document && !cached_path.empty() && common::exists(original_path)) {
                // A backup being present only says the shadow was prepared; the
                // original SVG cache is still authoritative when parsing fails.
                common::remove(cached_path);
            }
        }
        if (!document || !std::isfinite(document->width()) || !std::isfinite(document->height())
            || document->width() <= 0 || document->height() <= 0
            || static_cast<double>(document->width()) > std::numeric_limits<std::int32_t>::max()
            || static_cast<double>(document->height()) > std::numeric_limits<std::int32_t>::max()) {
            return std::nullopt;
        }
        auto icon = allocate_icon(vec2(document->width(), document->height()));
        if (!icon) return std::nullopt;
        lunasvg::Bitmap bitmap(icon->pixels.data(), icon->size.x, icon->size.y, icon->size.x * 4);
        document->render(bitmap, lunasvg::Matrix{ 1, 0, 0, 1, 0, 0 });
        bitmap.convertToRGBA();
        premultiply_icon(*icon);
        return icon;
    }

    std::optional<app_icon_image> applist_server::get_host_icon(apa_app_registry &registry, const std::string &cache_root) {
        auto *io = sys->get_io_system();
        const auto extension = common::lowercase_ucs2_string(path_extension(registry.icon_file_path));
        if (extension == u".mif") {
            std::string cache_dir = cache_root;
            if (!cache_dir.empty()) {
                if (auto *device = sys->get_device_manager()->get_current()) {
                    cache_dir = add_path(cache_dir, common::lowercase_string(device->firmware_code));
                }
            }
            if (auto icon = decode_mif_app_icon(io, registry, cache_dir)) return icon;
        } else if (extension == u".mbm") {
            auto file = io->open_file(registry.icon_file_path, READ_MODE | BIN_MODE);
            if (file) {
                ro_file_stream stream(file.get());
                if (auto icon = decode_mbm_app_icon(fbsserv, stream, sys->get_symbian_version_use())) return icon;
            }
        }

        auto pair = get_list_icon(registry);
        if (!pair || !pair->first) return std::nullopt;
        auto icon = allocate_icon(pair->first->header_.size_pixels);
        if (!icon) return std::nullopt;
        common::wo_buf_stream output(icon->pixels.data(), icon->pixels.size());
        if (!epoc::convert_to_rgba8888(fbsserv, pair->first, output)) return std::nullopt;
        if (pair->second && pair->second->header_.size_pixels == icon->size) {
            std::vector<std::uint8_t> mask(icon->pixels.size());
            common::wo_buf_stream mask_output(mask.data(), mask.size());
            if (epoc::convert_to_rgba8888(fbsserv, pair->second, mask_output, true)) {
                epoc::apply_icon_mask_alpha(icon->pixels.data(), mask.data(), icon->size.x, icon->size.y,
                    pair->second->current_display_mode());
            }
        }
        premultiply_icon(*icon);
        return icon;
    }

    static void append_u32(std::vector<std::uint8_t> &buf, const std::uint32_t at, const std::uint32_t value) {
        std::memcpy(buf.data() + at, &value, sizeof(value));
    }

    static bool make_raster_mif_entry(const std::uint8_t *rgba, const int w, const int h,
        std::vector<std::uint8_t> &entry) {
        if ((w <= 0) || (h <= 0)) {
            return false;
        }

        const std::size_t pixels = static_cast<std::size_t>(w) * h;
        const std::size_t color_bytes = pixels * 4;
        const std::size_t mask_bytes = pixels;
        const std::uint32_t color_off = 20;
        const std::uint32_t mask_off = color_off + 40 + static_cast<std::uint32_t>(color_bytes);
        const std::uint32_t trailer_off = mask_off + 40 + static_cast<std::uint32_t>(mask_bytes);
        const std::uint32_t mbm_size = trailer_off + 4 + 8;

        std::vector<std::uint8_t> mbm(mbm_size, 0);
        append_u32(mbm, 0, 0x10000037);
        append_u32(mbm, 4, 0x10000042);
        append_u32(mbm, 16, trailer_off);

        append_u32(mbm, color_off + 0, 40 + static_cast<std::uint32_t>(color_bytes));
        append_u32(mbm, color_off + 4, 40);
        append_u32(mbm, color_off + 8, static_cast<std::uint32_t>(w));
        append_u32(mbm, color_off + 12, static_cast<std::uint32_t>(h));
        append_u32(mbm, color_off + 16, static_cast<std::uint32_t>(w * 15));
        append_u32(mbm, color_off + 20, static_cast<std::uint32_t>(h * 15));
        append_u32(mbm, color_off + 24, 32);
        append_u32(mbm, color_off + 28, 1);

        append_u32(mbm, mask_off + 0, 40 + static_cast<std::uint32_t>(mask_bytes));
        append_u32(mbm, mask_off + 4, 40);
        append_u32(mbm, mask_off + 8, static_cast<std::uint32_t>(w));
        append_u32(mbm, mask_off + 12, static_cast<std::uint32_t>(h));
        append_u32(mbm, mask_off + 16, static_cast<std::uint32_t>(w * 15));
        append_u32(mbm, mask_off + 20, static_cast<std::uint32_t>(h * 15));
        append_u32(mbm, mask_off + 24, 8);

        std::uint8_t *color = mbm.data() + color_off + 40;
        std::uint8_t *mask = mbm.data() + mask_off + 40;
        for (std::size_t i = 0; i < pixels; i++) {
            const std::uint8_t *src = rgba + i * 4;
            color[i * 4 + 0] = src[2];
            color[i * 4 + 1] = src[1];
            color[i * 4 + 2] = src[0];
            color[i * 4 + 3] = 0xFF;
            mask[i] = src[3];
        }

        append_u32(mbm, trailer_off, 2);
        append_u32(mbm, trailer_off + 4, color_off);
        append_u32(mbm, trailer_off + 8, mask_off);

        entry.assign(32 + mbm_size, 0);
        append_u32(entry, 0, 0x34232343);
        append_u32(entry, 4, 1);
        append_u32(entry, 8, 32);
        append_u32(entry, 12, mbm_size);
        append_u32(entry, 16, 0);
        append_u32(entry, 20, 32);
        append_u32(entry, 24, 0);
        append_u32(entry, 28, 8);
        std::memcpy(entry.data() + 32, mbm.data(), mbm_size);
        return true;
    }

    bool applist_server::prepare_fast_menu_icon() {
        config::state *conf = kern->get_config();
        if (!conf) {
            return false;
        }

        std::string device_code = "rm-409";
        if (auto *device = sys->get_device_manager()->get_current()) {
            device_code = common::lowercase_string(device->firmware_code);
        }

        const std::string cache_dir = add_path(add_path(conf->storage, "cache/icons"), device_code);
        const std::string backup_path = add_path(cache_dir, "Menu.orig.mif");
        const std::string output_path = conf->storage + "/drives/z/" + device_code + "/resource/apps/Menu.mif";

        auto is_raster_mif = [](const std::string &path) {
            std::ifstream in(path, std::ios::binary);
            if (!in) {
                return false;
            }
            std::uint32_t index_off = 0;
            in.seekg(8, std::ios::beg);
            in.read(reinterpret_cast<char *>(&index_off), sizeof(index_off));
            if (!in || (index_off < 16) || (index_off > 4096)) {
                return false;
            }
            in.seekg(index_off, std::ios::beg);
            std::uint32_t entry_off = 0;
            in.read(reinterpret_cast<char *>(&entry_off), sizeof(entry_off));
            if (!in || (entry_off < index_off) || (entry_off > 1000000)) {
                return false;
            }
            in.seekg(entry_off + 16, std::ios::beg);
            std::uint32_t type = 1;
            in.read(reinterpret_cast<char *>(&type), sizeof(type));
            return in && (type == 0);
        };

        if (common::exists(backup_path) && is_raster_mif(output_path)) {
            return true;
        }

        io_system *io = sys->get_io_system();
        if (!common::exists(backup_path)) {
            std::u16string menu_path = common::utf8_to_ucs2("z:");
            menu_path.push_back(static_cast<char16_t>(92));
            menu_path += common::utf8_to_ucs2("resource/apps/Menu.mif");
            auto source = io->open_file(menu_path, READ_MODE | BIN_MODE);
            if (!source) {
                return false;
            }

            std::vector<std::uint8_t> original(static_cast<std::size_t>(source->size()));
            ro_file_stream stream(source.get());
            if (stream.read(original.data(), original.size()) != original.size()) {
                return false;
            }

            common::create_directories(cache_dir);
            std::ofstream backup(backup_path, std::ios::binary | std::ios::trunc);
            if (!backup) {
                return false;
            }
            backup.write(reinterpret_cast<const char *>(original.data()), static_cast<std::streamsize>(original.size()));
            if (!backup) {
                return false;
            }
        }

        common::ro_std_file_stream original_stream(backup_path, true);
        if (!original_stream.valid()) {
            return false;
        }

        loader::mif_file parser(&original_stream);
        if (!parser.do_parse()) {
            return false;
        }

        std::vector<std::vector<std::uint8_t>> entries;
        const std::size_t pair_count = parser.entry_count() / 2;
        for (std::size_t pair = 0; pair < pair_count; pair++) {
            const std::size_t source_index = pair * 2;
            int source_size = 0;
            if (!parser.read_mif_entry(source_index, nullptr, source_size) || (source_size <= 0)) {
                return false;
            }

            std::vector<std::uint8_t> source_entry(source_size);
            if (!parser.read_mif_entry(source_index, source_entry.data(), source_size)) {
                return false;
            }

            std::vector<std::uint8_t> raster_entry;
            bool rendered = false;
            common::wo_growable_buf_stream svg;
            if (loader::convert_mif_icon_to_svg(source_entry.data(), source_entry.size(), svg)) {
                const std::string svg_text = svg.content();
                std::unique_ptr<lunasvg::Document> document = lunasvg::Document::loadFromData(svg_text);
                if (document && (document->width() > 0) && (document->height() > 0)) {
                    const int w = 100;
                    const int h = 100;
                    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(w) * h * 4);
                    lunasvg::Bitmap bitmap(rgba.data(), w, h, w * 4);
                    const float sx = static_cast<float>(w) / static_cast<float>(document->width());
                    const float sy = static_cast<float>(h) / static_cast<float>(document->height());
                    document->render(bitmap, lunasvg::Matrix{ sx, 0, 0, sy, 0, 0 });
                    bitmap.convertToRGBA();
                    rendered = make_raster_mif_entry(rgba.data(), w, h, raster_entry);
                }
            }

            if (!rendered) {
                raster_entry = source_entry;
            }

            entries.push_back(raster_entry);
            entries.push_back(raster_entry);
        }

        if (entries.empty()) {
            return false;
        }

        const std::size_t index_off = 16;
        std::size_t entry_off = index_off + entries.size() * 8;
        std::vector<std::uint8_t> output(entry_off, 0);
        append_u32(output, 0, 0x34232342);
        append_u32(output, 4, 2);
        append_u32(output, 8, static_cast<std::uint32_t>(index_off));
        append_u32(output, 12, static_cast<std::uint32_t>(entries.size()));

        for (std::size_t i = 0; i < entries.size(); i++) {
            append_u32(output, index_off + i * 8, static_cast<std::uint32_t>(entry_off));
            append_u32(output, index_off + i * 8 + 4, static_cast<std::uint32_t>(entries[i].size()));
            output.resize(entry_off + entries[i].size());
            std::memcpy(output.data() + entry_off, entries[i].data(), entries[i].size());
            entry_off += entries[i].size();
        }

        common::create_directories(output_path.substr(0, output_path.find_last_of('/')));
        std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out.write(reinterpret_cast<const char *>(output.data()), static_cast<std::streamsize>(output.size()));
        return static_cast<bool>(out);
    }

    // Write a tiny raster MIF (one 32bpp colour bitmap + one 8bpp mask) into the
    // writable Z: overlay. The guest shell then copies a bitmap instead of
    // rasterising the original SVG entries for every icon on every screen switch.
    bool applist_server::prepare_fast_icon(apa_app_registry &registry) {
        const std::u16string path = registry.icon_file_path;
        if ((path.size() < 2) || (path[1] != u':') || (common::lowercase_ucs2_string(path_extension(path)) != u".mif")) {
            return false;
        }

        const std::u16string lower_path = common::lowercase_ucs2_string(path);
        if ((lower_path.find(u"\\resource\\skins\\") != std::u16string::npos)
            || (lower_path.find(u"\\menu.mif") != std::u16string::npos)) {
            return false;
        }

        config::state *conf = kern->get_config();
        if (!conf) {
            return false;
        }

        io_system *io = sys->get_io_system();

        std::u16string rel = path.substr(2);
        while (!rel.empty() && (rel.front() == u'\\' || rel.front() == u'/')) {
            rel.erase(rel.begin());
        }
        std::string rel_utf8 = common::ucs2_to_utf8(rel);
        for (char &c : rel_utf8) {
            if (c == '\\') {
                c = '/';
            }
        }

        const std::string cache_root = add_path(conf->storage, "cache/icons");
        std::string cache_dir = cache_root;
        if (auto *device = sys->get_device_manager()->get_current()) {
            cache_dir = add_path(cache_dir, common::lowercase_string(device->firmware_code));
        }

        const std::string backup_path = add_path(cache_dir,
            fmt::format("{:08X}.orig.mif", static_cast<std::uint32_t>(registry.mandatory_info.uid)));
        std::string z_root = conf->storage + "/drives/z";
        if (auto *device = sys->get_device_manager()->get_current()) {
            z_root = add_path(z_root, common::lowercase_string(device->firmware_code));
        }
        const std::string shadow_path = z_root + "/" + rel_utf8;

        auto shadow_is_raster_mif = [&shadow_path]() {
            std::ifstream in(shadow_path, std::ios::binary);
            if (!in) {
                return false;
            }
            in.seekg(48, std::ios::beg);
            std::uint32_t type = 1;
            in.read(reinterpret_cast<char *>(&type), sizeof(type));
            return in && (type == 0);
        };

        if (common::exists(backup_path) && shadow_is_raster_mif()) {
            return true;
        }

        if (!common::exists(backup_path)) {
            auto source = io->open_file(path, READ_MODE | BIN_MODE);
            if (!source) {
                return false;
            }

            std::vector<std::uint8_t> original(static_cast<std::size_t>(source->size()));
            ro_file_stream stream(source.get());
            if (stream.read(original.data(), original.size()) != original.size()) {
                return false;
            }

            common::create_directories(cache_dir);
            std::ofstream backup(backup_path, std::ios::binary | std::ios::trunc);
            if (!backup) {
                return false;
            }
            backup.write(reinterpret_cast<const char *>(original.data()), static_cast<std::streamsize>(original.size()));
            if (!backup) {
                return false;
            }
        }

        auto host = get_host_icon(registry, cache_root);
        if (!host || (host->size.x <= 0) || (host->size.y <= 0)) {
            return false;
        }

            const std::size_t w = static_cast<std::size_t>(host->size.x);
            const std::size_t h = static_cast<std::size_t>(host->size.y);
            const std::size_t color_bytes = w * h * 4;
            const std::size_t mask_bytes = w * h;
            const std::uint32_t color_off = 20;
            const std::uint32_t mask_off = color_off + 40 + static_cast<std::uint32_t>(color_bytes);
            const std::uint32_t trailer_off = mask_off + 40 + static_cast<std::uint32_t>(mask_bytes);
            const std::uint32_t mbm_size = trailer_off + 4 + 8;

            std::vector<std::uint8_t> mbm(mbm_size, 0);
            auto put32 = [&mbm](const std::size_t at, const std::uint32_t value) {
                std::memcpy(mbm.data() + at, &value, sizeof(value));
            };

            put32(0, 0x10000037);
            put32(4, 0x10000042);
            put32(8, 0);
            put32(12, 0);
            put32(16, trailer_off);

            put32(color_off + 0, 40 + static_cast<std::uint32_t>(color_bytes));
            put32(color_off + 4, 40);
            put32(color_off + 8, static_cast<std::uint32_t>(w));
            put32(color_off + 12, static_cast<std::uint32_t>(h));
            put32(color_off + 16, static_cast<std::uint32_t>(w * 15));
            put32(color_off + 20, static_cast<std::uint32_t>(h * 15));
            put32(color_off + 24, 32);
            put32(color_off + 28, 1);
            put32(color_off + 32, 0);
            put32(color_off + 36, 0);

            std::uint8_t *color = mbm.data() + color_off + 40;
            std::uint8_t *mask = mbm.data() + mask_off + 40;
            for (std::size_t i = 0; i < w * h; i++) {
                const std::uint8_t *src = host->pixels.data() + i * 4;
                const std::uint32_t a = src[3];
                const auto unpremultiply = [a](const std::uint8_t v) -> std::uint8_t {
                    return (a == 0) ? 0 : static_cast<std::uint8_t>(std::min<int>(255, (v * 255 + a / 2) / a));
                };
                color[i * 4 + 0] = unpremultiply(src[2]);
                color[i * 4 + 1] = unpremultiply(src[1]);
                color[i * 4 + 2] = unpremultiply(src[0]);
                color[i * 4 + 3] = 0xFF;
                mask[i] = static_cast<std::uint8_t>(a);
            }

            put32(mask_off + 0, 40 + static_cast<std::uint32_t>(mask_bytes));
            put32(mask_off + 4, 40);
            put32(mask_off + 8, static_cast<std::uint32_t>(w));
            put32(mask_off + 12, static_cast<std::uint32_t>(h));
            put32(mask_off + 16, static_cast<std::uint32_t>(w * 15));
            put32(mask_off + 20, static_cast<std::uint32_t>(h * 15));
            put32(mask_off + 24, 8);
            put32(mask_off + 28, 0);
            put32(mask_off + 32, 0);
            put32(mask_off + 36, 0);

            put32(trailer_off, 2);
            put32(trailer_off + 4, color_off);
            put32(trailer_off + 8, mask_off);

            const std::uint32_t entry_size = 32 + mbm_size;
            std::vector<std::uint8_t> mif(64 + mbm_size, 0);
            auto put_mif32 = [&mif](const std::size_t at, const std::uint32_t value) {
                std::memcpy(mif.data() + at, &value, sizeof(value));
            };
            put_mif32(0, 0x34232342);
            put_mif32(4, 2);
            put_mif32(8, 16);
            put_mif32(12, 2);
            put_mif32(16, 32);
            put_mif32(20, entry_size);
            put_mif32(24, 32);
            put_mif32(28, entry_size);
            put_mif32(32, 0x34232343);
            put_mif32(36, 1);
            put_mif32(40, 32);
            put_mif32(44, mbm_size);
            put_mif32(48, 0);
            put_mif32(52, 32);
            put_mif32(56, 0);
            put_mif32(60, 8);
            std::memcpy(mif.data() + 64, mbm.data(), mbm_size);

            common::create_directories(shadow_path.substr(0, shadow_path.find_last_of('/')));
            {
                std::ofstream out(shadow_path, std::ios::binary | std::ios::trunc);
                if (!out) {
                    LOG_ERROR(SERVICE_APPLIST, "TEMP fast shadow open failed: {}", shadow_path);
                    return false;
                }
                out.write(reinterpret_cast<const char *>(mif.data()), static_cast<std::streamsize>(mif.size()));
                if (!out) {
                    return false;
                }
            }

        return true;
    }

}
