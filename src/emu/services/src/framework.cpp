/*
 * Copyright (c) 2019 EKA2L1 Team
 * 
 * This file is part of EKA2L1 project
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

#include <common/log.h>
#include <config/config.h>
#include <kernel/state_archive.h>
#include <system/epoc.h>

#include <services/framework.h>
#include <services/utils.h>

#include <iterator>

namespace eka2l1::service {
    normal_object_container::~normal_object_container() {
        clear();
    }

    void normal_object_container::clear() {
        const std::lock_guard<std::recursive_mutex> guard(obj_lock);
        objs.clear();
        retained_.clear();
        snapshots_.clear();
    }

    bool normal_object_container::held_by_snapshot(const uid id) const {
        return std::any_of(snapshots_.begin(), snapshots_.end(), [id](const auto &weak) {
            const auto ids = weak.lock();
            return ids && std::binary_search(ids->begin(), ids->end(), id);
        });
    }

    void normal_object_container::purge_retained() {
        snapshots_.erase(std::remove_if(snapshots_.begin(), snapshots_.end(), [](const auto &weak) {
            return weak.expired();
        }), snapshots_.end());

        retained_.erase(std::remove_if(retained_.begin(), retained_.end(), [this](const auto &kept) {
            return !held_by_snapshot(kept->id);
        }), retained_.end());
    }

    void normal_object_container::snapshot_state(kernel::state_archive &ar) {
        const std::lock_guard<std::recursive_mutex> guard(obj_lock);

        std::shared_ptr<const id_list> ids;
        std::vector<ref_count_object_heap_ptr> dropped;

        if (!ar.loading()) {
            id_list current;

            for (const auto &obj : objs) {
                current.push_back(obj->id);
            }

            ids = std::make_shared<const id_list>(std::move(current));
            purge_retained();
            snapshots_.push_back(ids);
        }

        ar(ids);

        if (ar.loading()) {
            std::vector<ref_count_object_heap_ptr> pool = std::move(objs);
            objs.clear();

            for (auto &obj : pool) {
                if (!std::binary_search(ids->begin(), ids->end(), obj->id)) {
                    obj->on_discard();
                }
            }

            std::move(retained_.begin(), retained_.end(), std::back_inserter(pool));
            retained_.clear();

            for (auto &obj : pool) {
                if (std::binary_search(ids->begin(), ids->end(), obj->id)) {
                    objs.push_back(std::move(obj));
                } else if (held_by_snapshot(obj->id)) {
                    retained_.push_back(std::move(obj));
                } else {
                    dropped.push_back(std::move(obj));
                }
            }

            std::sort(objs.begin(), objs.end(), [](const auto &lhs, const auto &rhs) {
                return lhs->id < rhs->id;
            });
        }

        // The id counter keeps going: another snapshot may hold the later ids
        for (auto &obj : objs) {
            ar(obj->count, obj->name);
            obj->snapshot_state(ar);
        }
    }

    bool normal_object_container::remove(epoc::ref_count_object *obj) {
        const std::lock_guard<std::recursive_mutex> guard(obj_lock);

        auto res = std::lower_bound(objs.begin(), objs.end(), obj,
            [](const ref_count_object_heap_ptr &lhs, const epoc::ref_count_object *rhs) {
                return lhs->id < rhs->id;
            });

        if (res == objs.end() || (res->get()->id != obj->id)) {
            return false;
        }

        // For sure, reset. Move first, let remove happens the we remove ours
        // For recursive purpose
        ref_count_object_heap_ptr moved = std::move(*res);

        objs.erase(res);

        if (!snapshots_.empty()) {
            purge_retained();

            if (held_by_snapshot(moved->id)) {
                moved->on_retire();
                retained_.push_back(std::move(moved));
            }
        }

        moved.reset();

        return true;
    }

    typical_server::typical_server(system *sys, const std::string name)
        : server(sys->get_kernel_system(), sys, nullptr, name, true, false) {
    }

    typical_server::~typical_server() {
        sessions.clear();
    }

    void typical_server::disconnect_impl(service::session *ss) {
        if (!ss) {
            return;
        }

        sessions.erase(ss->unique_id());
    }

    void typical_server::disconnect(service::ipc_context &ctx) {
        disconnect_impl(ctx.msg->msg_session);
        ctx.complete(0);
    }

    std::optional<epoc::version> typical_server::get_version(service::ipc_context *ctx) {
        kernel_system *kern = ctx->sys->get_kernel_system();
        std::optional<epoc::version> ver = get_server_version(kern, ctx);
        return ver;
    }

    void typical_server::snapshot_state(kernel::state_archive &ar) {
        server::snapshot_state(ar);
        obj_con.snapshot_state(ar);

        std::vector<kernel::uid> ids;

        for (const auto &[id, ss] : sessions) {
            ids.push_back(id);
        }

        std::sort(ids.begin(), ids.end());

        for (const kernel::uid id : ids) {
            sessions[id]->snapshot_state(ar);
        }
    }

    void typical_server::snapshot_shape(std::vector<std::uint64_t> &shape) const {
        server::snapshot_shape(shape);

        const std::size_t begin = shape.size();

        for (const auto &[id, ss] : sessions) {
            shape.push_back(id);
        }

        std::sort(shape.begin() + begin, shape.end());
    }

    void typical_session::snapshot_state(kernel::state_archive &ar) {
        obj_table_.snapshot_state(ar);
        ar(ver_);
    }

    void typical_server::process_accepted_msg() {
        ipc_msg_ptr process_msg = nullptr;
        receive(process_msg);

        if (!process_msg) {
            return;
        }

        ipc_context context;
        context.sys = sys;
        context.msg = process_msg;

        auto func = ipc_funcs.find(process_msg->function);

        if (func != ipc_funcs.end()) {
            func->second.wrapper(context);
            return;
        }

        auto ss_ite = sessions.find(process_msg->msg_session->unique_id());

        if (ss_ite == sessions.end()) {
            LOG_TRACE(SERVICE_TRACK, "Can't find responsible server-side session to client session with ID {}",
                process_msg->msg_session->unique_id());

            return;
        }

        config::state *conf = sys->get_config();
        if (conf->log_ipc) {
            LOG_INFO(SERVICE_TRACK, "Calling service: {}, id: {}", raw_name(), process_msg->function);
        }

        ss_ite->second->fetch(&context);
    }
}
