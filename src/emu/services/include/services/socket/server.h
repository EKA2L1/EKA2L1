/*
 * Copyright (c) 2020 EKA2L1 Team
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

#pragma once

#include <deque>

#include <services/socket/common.h>
#include <services/socket/connection.h>
#include <services/socket/host.h>
#include <services/socket/netdb.h>
#include <services/socket/protocol.h>

#include <common/container.h>
#include <kernel/server.h>
#include <services/framework.h>

#include <utils/des.h>

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace eka2l1 {
    namespace epoc::socket {
        class socket_connection_proxy : public socket_subsession {
        private:
            connection *conn_;
            bool progress_reported_;
            std::shared_ptr<connection_state> state_;
            std::weak_ptr<connection_state> observed_state_;
            std::shared_ptr<connection_reference> reference_;
            std::vector<connection_info> snapshot_;
            conn_progress progress_{};
            std::optional<std::string> start_preferences_;
            std::unique_ptr<service::ipc_context> progress_request_;

            std::unique_ptr<service::ipc_context> interface_request_;
            std::shared_ptr<interface_observer> interface_observer_;
            std::deque<interface_notification> interface_events_;

            void request_interface_notification(service::ipc_context *ctx);
            void complete_interface_notification();

            void cancel_progress();
            void cancel_interface_notification();
            void set_progress(std::int32_t stage);
            void bind_state(const std::shared_ptr<connection_state> &state, bool monitor = false);
            void attach(service::ipc_context *ctx);
            void stop(service::ipc_context *ctx);
            void start(service::ipc_context *ctx, bool with_preferences);
            void enumerate(service::ipc_context *ctx);
            void get_info(service::ipc_context *ctx);
            void get_int_setting(service::ipc_context *ctx);
            void get_des_setting(service::ipc_context *ctx);
            void name(service::ipc_context *ctx);
            void control(service::ipc_context *ctx);

        public:
            explicit socket_connection_proxy(socket_client_session *parent, connection *conn);
            ~socket_connection_proxy() override;

            connection *get_connection() const {
                return conn_;
            }

            void dispatch(service::ipc_context *ctx) override;
            void progress_notify(service::ipc_context *ctx);
            std::int32_t clone_from(const std::u16string &name, const security_info &caller);

            socket_subsession_type type() const override {
                return socket_subsession_type_connection;
            }
        };

        class socket_host_resolver : public socket_subsession {
            std::unique_ptr<host_resolver> resolver_;
            connection *conn_;

        protected:
            void get_host_name(service::ipc_context *ctx);
            void set_host_name(service::ipc_context *ctx);
            void get_by_name(service::ipc_context *ctx);
            void get_by_address(service::ipc_context *ctx);
            void next(service::ipc_context *ctx);
            void close(service::ipc_context *ctx);
            void cancel(service::ipc_context *ctx);

        public:
            explicit socket_host_resolver(socket_client_session *parent, std::unique_ptr<host_resolver> &resolver,
                connection *conn = nullptr);

            void dispatch(service::ipc_context *ctx) override;

            socket_subsession_type type() const override {
                return socket_subsession_type_host_resolver;
            }
        };

        class socket_socket : public socket_subsession {
            std::unique_ptr<socket> sock_;

        protected:
            void get_option(service::ipc_context *ctx);
            void set_option(service::ipc_context *ctx);
            void bind(service::ipc_context *ctx);
            void write(service::ipc_context *ctx);
            void read(service::ipc_context *ctx);
            void ioctl(service::ipc_context *ctx);
            void close(service::ipc_context *ctx);
            void connect(service::ipc_context *ctx);
            void send(service::ipc_context *ctx, const bool has_return_length, const bool has_addr);
            void recv(service::ipc_context *ctx, const bool has_return_length, const bool one_or_more, const bool has_addr);
            void send_old(service::ipc_context *ctx, const bool has_addr);
            void recv_old(service::ipc_context *ctx, const bool one_or_more, const bool has_addr);
            void cancel_send(service::ipc_context *ctx);
            void cancel_recv(service::ipc_context *ctx);
            void cancel_accept(service::ipc_context *ctx);
            void cancel_all(service::ipc_context *ctx);
            void local_name(service::ipc_context *ctx);
            void remote_name(service::ipc_context *ctx);
            void listen(service::ipc_context *ctx);
            void accept(service::ipc_context *ctx);
            void shutdown(service::ipc_context *ctx);

        public:
            explicit socket_socket(socket_client_session *parent, std::unique_ptr<socket> &sock);

            void dispatch(service::ipc_context *ctx) override;

            socket_subsession_type type() const override {
                return socket_subsession_type_socket;
            }
        };
        
        class socket_net_database : public socket_subsession {
            std::unique_ptr<net_database> net_db_;

        protected:
            void query(service::ipc_context *ctx);
            void cancel(service::ipc_context *ctx);
            void close(service::ipc_context *ctx);

        public:
            explicit socket_net_database(socket_client_session *parent, std::unique_ptr<net_database> &net_db);

            void dispatch(service::ipc_context *ctx) override;

            socket_subsession_type type() const override {
                return socket_subsession_type_net_database;
            }
        };
    }

    enum socket_opcode {
        socket_pr_find = 0x02,
        socket_pr_start = 0x03,
        socket_so_create = 0x06,
        socket_so_create_null = 0x07,
        socket_so_send = 0x08,
        socket_so_send_no_len = 0x09,
        socket_so_recv = 0x0A,
        socket_so_recv_no_len = 0x0B,
        socket_so_recv_one_or_more = 0x0C,
        socket_so_read = 0x0D,
        socket_so_write = 0xE,
        socket_so_send_to = 0x0F,
        socket_so_send_to_no_len = 0x10,
        socket_so_recv_from = 0x11,
        socket_so_recv_from_no_len = 0x12,
        socket_so_connect = 0x13,
        socket_so_bind = 0x14,
        socket_so_accept = 0x15,
        socket_so_listen = 0x16,
        socket_so_set_opt = 0x17,
        socket_so_get_opt = 0x18,
        socket_so_ioctl = 0x19,
        socket_so_local_name = 0x1B,
        socket_so_remote_name = 0x1C,
        socket_so_close = 0x1D,
        socket_so_shutdown = 0x1E,
        socket_so_cancel_recv = 0x20,
        socket_so_cancel_send = 0x21,
        socket_so_cancel_connect = 0x22,
        socket_so_cancel_accept = 0x23,
        socket_so_cancel_all = 0x24,
        socket_hr_open = 0x28,
        socket_hr_get_by_name = 0x29,
        socket_hr_next = 0x2A,
        socket_hr_get_by_address = 0x2B,
        socket_hr_get_host_name = 0x2C,
        socket_hr_set_host_name = 0x2D,
        socket_hr_cancel = 0x2E,
        socket_hr_close = 0x2F,
        socket_sr_get_by_number = 0x32,
        socket_ndb_open = 0x37,
        socket_ndb_query = 0x38,
        socket_ndb_add = 0x39,
        socket_ndb_remove = 0x3A,
        socket_ndb_cancel = 0x3B,
        socket_ndb_close = 0x3C,
        socket_so_open_with_connection = 0x3D,
        socket_hr_open_with_connection = 0x3E,
        socket_cn_open_with_cn_type = 0x3F,
        socket_cn_open_with_name = 0x40,
        socket_cn_close = 0x41,
        socket_cn_name = 0x42,
        socket_cn_start_default = 0x43,
        socket_cn_start = 0x44,
        socket_cn_stop = 0x45,
        socket_cn_progress = 0x46,
        socket_cn_progress_notification = 0x47,
        socket_cn_cancel_progress_notification = 0x48,
        socket_cn_last_progress_error = 0x49,
        socket_cn_get_int_setting = 0x4C,
        socket_cn_get_des_setting = 0x4F,
        socket_cn_get_long_des_setting = 0x50,
        socket_cn_enumerate_connections = 0x51,
        socket_cn_get_connection_info = 0x52,
        socket_cn_control = 0x53,
        socket_cn_attach = 0x54,
        socket_cn_all_interface_notification = 0x55,
        socket_cn_cancel_all_interface_notification = 0x56,
        socket_so_open_with_subconnection = 0x71,
        socket_ss_request_optimal_dealer = 0x3EE,
        socket_cm_api_ext_interface_send_receive = 0x3F0
    };

    enum socket_opcode_reform {
        socket_reform_so_create = 0x20,
        socket_reform_so_send = 0x21,
        socket_reform_so_send_no_len = 0x22,
        socket_reform_so_recv = 0x23,
        socket_reform_so_recv_no_len = 0x24,
        socket_reform_so_recv_one_or_more = 0x25,
        socket_reform_so_read = 0x27,
        socket_reform_so_write = 0x28,
        socket_reform_so_send_to = 0x29,
        socket_reform_so_send_to_no_len = 0x2A,
        socket_reform_so_recv_from = 0x2B,
        socket_reform_so_recv_from_no_len = 0x2C,
        socket_reform_so_connect = 0x2D,
        socket_reform_so_bind = 0x2E,
        socket_reform_so_accept = 0x2F,
        socket_reform_so_listen = 0x30,
        socket_reform_so_set_opt = 0x31,
        socket_reform_so_get_opt = 0x32,
        socket_reform_so_ioctl = 0x33,
        socket_reform_so_shutdown = 0x35,
        socket_reform_hr_open = 0x37,
        socket_reform_hr_get_by_name = 0x38,
        socket_reform_hr_next = 0x39,
        socket_reform_hr_get_by_addr = 0x3A,
        socket_reform_hr_get_host_name = 0x3B,
        socket_reform_hr_set_host_name = 0x3C,
        socket_reform_sr_get_by_number = 0x3F,
        socket_reform_ndb_open = 0x42,
        socket_reform_ndb_query = 0x43,
        socket_reform_ndb_add = 0x44,
        socket_reform_ndb_remove = 0x45,
        socket_reform_so_open_with_conn = 0x46,
        socket_reform_hr_open_with_connection = 0x47,
        socket_reform_cn_open_with_cn_type = 0x48,
        socket_reform_cn_open_with_name = 0x49,
        socket_reform_cn_start = 0x4A,
        socket_reform_cn_set_start_preferences = 0x4B,
        socket_reform_cn_get_int_setting = 0x4D,
        socket_reform_cn_get_des_setting = 0x50,
        socket_reform_cn_close = 0x97,
        socket_reform_cn_name = 0x98,
        socket_reform_cn_control = 0x10,
        socket_reform_cn_get_long_des_setting = 0x51,
        socket_reform_cn_stop = 0x4C,
        socket_reform_cn_attach = 0x52,
        socket_reform_cn_progress = 0x99,
        socket_reform_cn_progress_notification = 0x9A,
        socket_reform_cn_cancel_progress_notification = 0x9B,
        socket_reform_cn_last_progress_error = 0x9C,
        socket_reform_cn_enumerate_connections = 0x9F,
        socket_reform_cn_get_connection_info = 0xA0,
        socket_reform_cn_all_interface_notification = 0xA1,
        socket_reform_cn_cancel_all_interface_notification = 0xA2,
        socket_reform_pr_find = 0x82,
        socket_reform_pr_start = 0x83,
        socket_reform_so_create_null = 0x85,
        socket_reform_so_local_name = 0x86,
        socket_reform_so_remote_name = 0x87,
        socket_reform_so_cancel_recv = 0x8A,
        socket_reform_so_cancel_send = 0x8B,
        socket_reform_so_cancel_connect = 0x8C,
        socket_reform_so_cancel_accept = 0x8D,
        socket_reform_so_cancel_all = 0x8E,
        socket_reform_so_info = 0x8F,
        socket_reform_so_close = 0x88,
        socket_reform_so_cancel_ioctl = 0x89,
        socket_reform_hr_cancel = 0x91,
        socket_reform_hr_close = 0x92,
        socket_reform_ndb_cancel = 0x95,
        socket_reform_ndb_close = 0x96,
        socket_reform_so_open_with_subconn = 0xBC,
        socket_reform_ss_request_optimal_dealer = 0xBE
    };

    enum socket_opcode_old {
        socket_old_num_pr = 0x00,
        socket_old_pr_info = 0x01,
        socket_old_pr_find = 0x02,
        socket_old_pr_start = 0x03,
        socket_old_so_create = 0x06,
        socket_old_so_create_null = 0x07,
        socket_old_so_send = 0x08,
        socket_old_so_recv = 0x09,
        socket_old_so_recv_one_or_more = 0x0A,
        socket_old_so_read = 0x0B,
        socket_old_so_write = 0x0C,
        socket_old_so_sendto = 0x0D,
        socket_old_so_recvfrom = 0x0E,
        socket_old_so_connect = 0x0F,
        socket_old_so_bind = 0x10,
        socket_old_so_accept = 0x11,
        socket_old_so_listen = 0x12,
        socket_old_so_set_opt = 0x13,
        socket_old_so_get_opt = 0x14,
        socket_old_so_ioctl = 0x15,
        socket_old_so_local_name = 0x17,
        socket_old_so_remote_name = 0x18,
        socket_old_so_close = 0x19,
        socket_old_so_shutdown = 0x1A,
        socket_old_so_cancel_ioctl = 0x1B,
        socket_old_so_cancel_recv = 0x1C,
        socket_old_so_cancel_send = 0x1D,
        socket_old_so_cancel_connect = 0x1E,
        socket_old_so_cancel_accept = 0x1F,
        socket_old_so_cancel_all = 0x20,
        socket_old_hr_open = 0x24,
        socket_old_hr_get_by_name = 0x25,
        socket_old_hr_next = 0x26,
        socket_old_hr_get_by_address = 0x27,
        socket_old_hr_get_host_name = 0x28,
        socket_old_hr_set_host_name = 0x29,
        socket_old_hr_cancel = 0x2A,
        socket_old_hr_close = 0x2B,
        socket_old_ndb_open = 0x33,
        socket_old_ndb_query = 0x34,
        socket_old_ndb_add = 0x35,
        socket_old_ndb_remove = 0x36,
        socket_old_ndb_cancel = 0x37,
        socket_old_ndb_close = 0x38
    };

    struct protocol_description {
        epoc::buf_static<char16_t, 32> name_;
        std::uint32_t addr_fam_;
        std::uint32_t sock_type_;
        std::uint32_t protocol_;
        epoc::version ver_;
        epoc::socket::byte_order bord_;
        std::uint32_t service_info_;
        std::uint32_t naming_services_;
        std::uint32_t service_sec_;
        std::uint32_t message_size_;
    };

    struct socket_open_info {
        std::uint32_t addr_family_;
        std::uint32_t socket_type_;
        std::uint32_t protocol_;
        std::uint32_t handle_;
        std::int32_t reserved_;
    };

    struct socket_old_rw_req_info {
        address size_return_;
        std::uint32_t flags_;
        address sock_addr_;
    };

    std::string get_socket_server_name_by_epocver(const epocver ver);

    class socket_server : public service::typical_server {
        std::vector<std::unique_ptr<epoc::socket::protocol>> protocols_;
        std::vector<std::unique_ptr<epoc::socket::connect_agent>> agents_;
        epoc::socket::connection_registry connections_;

    public:
        explicit socket_server(eka2l1::system *sys);
        void connect(service::ipc_context &context) override;

        epoc::socket::protocol *find_protocol(const std::uint32_t addr_family, const std::uint32_t protocol_id);
        epoc::socket::protocol *find_protocol_by_name(const std::u16string &name);
        epoc::socket::connect_agent *get_connect_agent(const std::u16string &name);

        bool add_protocol(std::unique_ptr<epoc::socket::protocol> &pr);
        bool add_agent(std::unique_ptr<epoc::socket::connect_agent> &ag);

        epoc::socket::connection_registry &connections() { return connections_; }
    };

    using socket_subsession_instance = std::unique_ptr<epoc::socket::socket_subsession>;

    struct socket_client_session : public service::typical_session {
    private:
        friend class epoc::socket::socket_host_resolver;
        friend class epoc::socket::socket_socket;
        friend class epoc::socket::socket_net_database;
        friend class epoc::socket::socket_connection_proxy;

        common::identity_container<socket_subsession_instance> subsessions_;

    public:
        explicit socket_client_session(service::typical_server *serv, const kernel::uid ss_id, epoc::version client_version);
        bool is_oldarch();

        void fetch(service::ipc_context *ctx) override;

        void hr_create(service::ipc_context *ctx, const bool with_conn);
        void so_create(service::ipc_context *ctx);
        void so_create_with_conn_or_subconn(service::ipc_context *ctx);
        void so_create_null(service::ipc_context *ctx);
        void pr_find(service::ipc_context *ctx);
        void pr_start(service::ipc_context *ctx);
        void sr_get_by_number(eka2l1::service::ipc_context *ctx);
        void cn_open(eka2l1::service::ipc_context *ctx, bool with_name = false);
        void cn_get_long_des_setting(eka2l1::service::ipc_context *ctx);
        void ndb_create(service::ipc_context *ctx);
        void ss_request_optimal_dealer(eka2l1::service::ipc_context *ctx);
    };
}
