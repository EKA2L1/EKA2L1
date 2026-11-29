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

#include <services/context.h>
#include <services/etel/phone.h>
#include <services/etel/subsess.h>
#include <utils/err.h>

#include <common/cvt.h>
#include <config/config.h>

#include <system/devices.h>
#include <system/epoc.h>

namespace eka2l1 {
    etel_phone_subsession::etel_phone_subsession(etel_session *session, etel_phone *phone, const etel_legacy_level lvl)
        : etel_subsession(session, lvl)
        , phone_(phone) {
    }

    etel_phone_subsession::~etel_phone_subsession() {
        mode_change_nof_.complete(epoc::error_cancel);
        network_selection_change_nof_.complete(epoc::error_cancel);
        stop_in_dtmf_string_nof_.complete(epoc::error_cancel);
        network_registration_status_change_nof_.complete(epoc::error_cancel);
        signal_strength_change_nof_.complete(epoc::error_cancel);
        current_network_change_nof_.complete(epoc::error_cancel);
        current_network_no_location_change_nof_.complete(epoc::error_cancel);
        nitz_info_change_nof_.complete(epoc::error_cancel);
        indicator_change_nof_.complete(epoc::error_cancel);
        battery_info_change_nof_.complete(epoc::error_cancel);
    }

    void etel_phone_subsession::get_status(service::ipc_context *ctx) {
        ctx->write_data_to_descriptor_argument<epoc::etel_phone_status>(0, phone_->status_);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::init(service::ipc_context *ctx) {
        if (!phone_->init()) {
            ctx->complete(epoc::error_general);
            return;
        }

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::enumerate_lines(service::ipc_context *ctx) {
        const std::uint32_t total_line = static_cast<std::uint32_t>(phone_->lines_.size());
        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, total_line);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_line_info(service::ipc_context *ctx) {
        struct line_info_package {
            std::int32_t index_;
            epoc::etel_line_info_from_phone info_;
        };

        std::optional<line_info_package> info_to_fill = ctx->get_argument_data_from_descriptor<line_info_package>(0);

        if (!info_to_fill) {
            ctx->complete(epoc::error_argument);
            return;
        }

        if ((info_to_fill->index_ < 0) || (info_to_fill->index_ >= phone_->lines_.size())) {
            ctx->complete(epoc::error_not_found);
            return;
        }

        etel_line *line = phone_->lines_[info_to_fill->index_];

        info_to_fill->info_.name_.assign(nullptr, common::utf8_to_ucs2(line->name_));
        info_to_fill->info_.caps_ = line->caps_;
        info_to_fill->info_.sts_ = line->info_.sts_;

        ctx->write_data_to_descriptor_argument<line_info_package>(0, info_to_fill.value());
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_identity_caps(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get identity caps hardcoded");

        const std::uint32_t caps = epoc::etel_mobile_phone_identity_cap_get_manufacturer
            | epoc::etel_mobile_phone_identity_cap_get_model
            | epoc::etel_mobile_phone_identity_cap_get_revision
            | epoc::etel_mobile_phone_identity_cap_get_serialnumber
            | epoc::etel_mobile_phone_identity_cap_get_subscriber_id;

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, caps);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_indicator_caps(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get indicator caps hardcoded");

        const std::uint32_t action_caps = epoc::etel_mobile_phone_indicator_cap_get;
        const std::uint32_t indicator_caps = epoc::etel_mobile_phone_indicator_charger_connected
            | epoc::etel_mobile_phone_indicator_network_avail
            | epoc::etel_mobile_phone_indicator_call_in_progress;

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, action_caps);
        ctx->write_data_to_descriptor_argument<std::uint32_t>(1, indicator_caps);

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_indicator(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get indicator hardcoded");
        const std::uint32_t indicator = epoc::etel_mobile_phone_indicator_network_avail;

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, indicator);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_network_caps(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get network caps hardcoded");

        const std::uint32_t network_caps = epoc::etel_mobile_phone_network_cap_get_current_mode
            | epoc::etel_mobile_phone_network_cap_get_current_network
            | epoc::etel_mobile_phone_network_cap_get_home_network;

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, network_caps);

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_current_mode(service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get current network mode hardcoded");

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0,
            static_cast<std::uint32_t>(phone_->network_info_.mode_));
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_mode_change(service::ipc_context *ctx) {
        if (!mode_change_nof_.empty()) {
            ctx->complete(epoc::error_in_use);
            return;
        }
        if (!ctx->get_descriptor_argument_ptr(0)
            || ctx->get_argument_max_data_size(0) < sizeof(std::uint32_t)) {
            ctx->complete(epoc::error_bad_descriptor);
            return;
        }
        mode_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::notify_mode_change_cancel(service::ipc_context *ctx) {
        mode_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_network_registration_status(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get network registration status hardcoded");
        const std::uint32_t network_registration_status = epoc::etel_mobile_phone_registered_on_home_network;

        ctx->write_data_to_descriptor_argument<std::uint32_t>(0, network_registration_status);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_home_network(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get home network hardcoded");
        std::optional<epoc::etel_phone_network_info> network_info = ctx->get_argument_data_from_descriptor<epoc::etel_phone_network_info>(0);

        network_info->mode_ = phone_->network_info_.mode_;
        network_info->status_ = phone_->network_info_.status_;
        network_info->band_info_ = phone_->network_info_.band_info_;

        ctx->write_data_to_descriptor_argument<epoc::etel_phone_network_info>(0, network_info.value(), nullptr, true);
        ctx->complete(epoc::error_none);
    }

    static const std::u16string EXAMPLE_VALID_IMI_CODE = u"540806859904945";
    static const std::u16string EXAMPLE_VALID_REVISION = u"1.0.0";

    void etel_phone_subsession::get_phone_id(eka2l1::service::ipc_context *ctx) {
        epoc::etel_phone_id_v0 phoneid;

        device_manager *dmngr = ctx->sys->get_device_manager();
        device *dcrr = dmngr->get_current();
        config::state *conf_state = ctx->sys->get_config();

        // TODO: What lmao
        phoneid.manu_.assign(nullptr, common::utf8_to_ucs2(dcrr->manufacturer));
        phoneid.model_id_.assign(nullptr, common::utf8_to_ucs2(dcrr->model));

        phoneid.revision_id_.assign(nullptr, EXAMPLE_VALID_REVISION);
        phoneid.serial_num_.assign(nullptr, common::utf8_to_ucs2(conf_state->imei));

        // RBasicGsmPhone takes the bare TGsmPhoneId; RMobilePhone's V1 adds the extension header.
        if (ctx->msg->function == epoc::etel_old_gsm_phone_get_phone_id) {
            ctx->write_data_to_descriptor_argument<epoc::etel_phone_id_v0>(0, phoneid);
        } else {
            epoc::etel_phone_id_v1 phoneid_new;
            phoneid_new.detail_ = phoneid;

            ctx->write_data_to_descriptor_argument<epoc::etel_phone_id_v1>(0, phoneid_new);
        }

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_subscriber_id(eka2l1::service::ipc_context *ctx) {
        config::state *conf_state = ctx->sys->get_config();

        // The client passes a bare TBuf<KIMSISize> (TMobilePhoneSubscriberId), not a versioned package.
        epoc::buf_static<char16_t, 15> imsi_buf;
        imsi_buf.assign(nullptr, common::utf8_to_ucs2(conf_state->imei));

        ctx->write_data_to_descriptor_argument(0, imsi_buf);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_current_network(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get current network hardcoded");
        std::optional<epoc::etel_phone_network_info> network_info = ctx->get_argument_data_from_descriptor<epoc::etel_phone_network_info>(0);
        if (!network_info.has_value()) {
            ctx->complete(epoc::error_argument);
            return;
        }

        network_info->mode_ = phone_->network_info_.mode_;
        network_info->status_ = phone_->network_info_.status_;
        network_info->band_info_ = phone_->network_info_.band_info_;

        ctx->write_data_to_descriptor_argument<epoc::etel_phone_network_info>(0, network_info.value(), nullptr, true);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_current_network_transition(eka2l1::service::ipc_context *ctx) {
        if (ctx->get_argument_data_size(0) != sizeof(epoc::etel_phone_network_info_v1)
            || ctx->get_argument_data_size(2) != sizeof(epoc::etel_phone_location_area)) {
            ctx->complete(epoc::error_argument);
            return;
        }
        auto network = ctx->get_argument_data_from_descriptor<epoc::etel_phone_network_info_v1>(0);
        auto location = ctx->get_argument_data_from_descriptor<epoc::etel_phone_location_area>(2);
        if (!network || !location) {
            ctx->complete(epoc::error_bad_descriptor);
            return;
        }
        network->mode_ = phone_->network_info_.mode_;
        network->status_ = phone_->network_info_.status_;
        network->band_info_ = phone_->network_info_.band_info_;
        location->area_known_ = false;
        location->location_area_code_ = 0;
        location->cell_id_ = 0;
        if (!ctx->write_data_to_descriptor_argument(0, *network)
            || !ctx->write_data_to_descriptor_argument(2, *location)) {
            ctx->complete(epoc::error_bad_descriptor);
            return;
        }
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_current_network_info_old(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get current network hardcoded");
        std::optional<epoc::etel_old_phone_network_info> network_info = ctx->get_argument_data_from_descriptor<epoc::etel_old_phone_network_info>(0);

        network_info->status_ = phone_->network_info_.status_;

        ctx->write_data_to_descriptor_argument<epoc::etel_old_phone_network_info>(0, network_info.value(), nullptr, true);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_signal_strength(eka2l1::service::ipc_context *ctx) {
        std::int32_t *signal_strength_ptr = reinterpret_cast<std::int32_t *>(ctx->get_descriptor_argument_ptr(0));
        std::int32_t *bar_ptr = reinterpret_cast<std::int32_t *>(ctx->get_descriptor_argument_ptr(2));

        *signal_strength_ptr = 50;
        *bar_ptr = 7;
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_network_registration_status_change(eka2l1::service::ipc_context *ctx) {
        network_registration_status_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::notify_network_registration_status_change_cancel(eka2l1::service::ipc_context *ctx) {
        network_registration_status_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_signal_strength_change(eka2l1::service::ipc_context *ctx) {
        signal_strength_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::notify_signal_strength_change_cancel(eka2l1::service::ipc_context *ctx) {
        signal_strength_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_current_network_change(eka2l1::service::ipc_context *ctx) {
        current_network_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::notify_current_network_change_cancel(eka2l1::service::ipc_context *ctx) {
        current_network_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_nitz_info(eka2l1::service::ipc_context *ctx) {
        // Nothing here broadcasts a network time frame. A TSY reports that by failing
        // the fetch, not by handing back an empty snapshot.
        ctx->complete(epoc::error_not_found);
    }

    void etel_phone_subsession::notify_nitz_info_change(eka2l1::service::ipc_context *ctx) {
        nitz_info_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::notify_nitz_info_change_cancel(eka2l1::service::ipc_context *ctx) {
        nitz_info_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_indicator_change(eka2l1::service::ipc_context *ctx) {
        indicator_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }

    void etel_phone_subsession::cancel_indicator_change(eka2l1::service::ipc_context *ctx) {
        indicator_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_current_network_cancel(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get current network cancel stubbed");

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_network_registration_status_cancel(eka2l1::service::ipc_context *ctx) {
        LOG_TRACE(SERVICE_ETEL, "Get network registration status cancel stubbed");

        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::get_battery_info(eka2l1::service::ipc_context *ctx) {
        std::optional<epoc::etel_battery_info_v1> battery_info = ctx->get_argument_data_from_descriptor<epoc::etel_battery_info_v1>(0);
        if (!battery_info.has_value()) {
            ctx->complete(epoc::error_argument);
            return;
        }
        battery_info->charge_level_ = 10;
        battery_info->battery_status_ = epoc::etel_battery_status_powered_by_battery;

        ctx->write_data_to_descriptor_argument<epoc::etel_battery_info_v1>(0, battery_info.value(), nullptr, true);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::notify_battery_info(eka2l1::service::ipc_context *ctx) {
        battery_info_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
    }
    
    void etel_phone_subsession::notify_battery_info_cancel(eka2l1::service::ipc_context *ctx) {
        battery_info_change_nof_.complete(epoc::error_cancel);
        ctx->complete(epoc::error_none);
    }

    void etel_phone_subsession::dispatch(service::ipc_context *ctx) {
        if (legacy_level_ == ETEL_LEGACY_LEVEL_LEGACY) {
            switch (ctx->msg->function) {
            case epoc::etel_old_phone_get_status:
                get_status(ctx);
                break;

            case epoc::etel_old_phone_enumerate_lines:
                enumerate_lines(ctx);
                break;

            case epoc::etel_old_phone_get_line_info:
                get_line_info(ctx);
                break;

            case epoc::etel_old_gsm_phone_get_phone_id:
                get_phone_id(ctx);
                break;

            case epoc::etel_old_gsm_phone_get_current_network_info:
                get_current_network_info_old(ctx);
                break;

            case epoc::etel_old_gsm_adv_phone_get_subscriber_id:
                get_subscriber_id(ctx);
                break;

            default:
                dispatch_unhandled(ctx);
                break;
            }
        } else if (legacy_level_ == ETEL_LEGACY_LEVEL_TRANSITION) {
            switch (ctx->msg->function) {
            case epoc::etel_old_phone_init:
                init(ctx);
                break;

            case epoc::etel_old_phone_get_status:
                get_status(ctx);
                break;

            case epoc::etel_old_phone_enumerate_lines:
                enumerate_lines(ctx);
                break;

            case epoc::etel_old_phone_get_line_info:
                get_line_info(ctx);
                break;

            case epoc::etel_mobile_phone_transition_get_phone_id:
                get_phone_id(ctx);
                break;

            case epoc::etel_mobile_phone_transition_get_subscriber_id:
                get_subscriber_id(ctx);
                break;

            case epoc::etel_mobile_phone_transition_get_current_network:
                get_current_network_transition(ctx);
                break;

            case epoc::etel_mobile_phone_transition_get_identity_caps:
                get_identity_caps(ctx);
                break;

            // Symbian 7.0 still ships the etelbgsm/etelagsm clients (Gsmbas.dll, Gsmadv.dll).
            case epoc::etel_old_gsm_phone_get_phone_id:
                get_phone_id(ctx);
                break;

            case epoc::etel_old_gsm_adv_phone_get_subscriber_id:
                get_subscriber_id(ctx);
                break;

            default:
                dispatch_unhandled(ctx);
                break;
            }
        } else {
            switch (ctx->msg->function) {
            case epoc::etel_phone_init:
                init(ctx);
                break;

            case epoc::etel_phone_get_status:
                get_status(ctx);
                break;

            case epoc::etel_phone_enumerate_lines:
                enumerate_lines(ctx);
                break;

            case epoc::etel_phone_get_line_info:
                get_line_info(ctx);
                break;

            case epoc::etel_mobile_phone_get_identity_caps:
                get_identity_caps(ctx);
                break;

            case epoc::etel_mobile_phone_get_indicator_caps:
                get_indicator_caps(ctx);
                break;

            case epoc::etel_mobile_phone_get_indicator:
                get_indicator(ctx);
                break;

            case epoc::etel_mobile_phone_get_network_caps:
                get_network_caps(ctx);
                break;

            case epoc::etel_mobile_phone_get_current_mode:
                get_current_mode(ctx);
                break;

            case 88: // EETelPhoneSetEmergencyClient
                // The HLE phone has no separate emergency heap to reserve.
                ctx->complete(epoc::error_none);
                break;

            case epoc::etel_mobile_phone_get_network_selection_setting: {
                auto setting = ctx->get_argument_data_from_descriptor<epoc::etel_phone_network_selection_v1>(0);
                if (!setting) {
                    ctx->complete(epoc::error_argument);
                    break;
                }
                setting->method_ = 1; // ENetworkSelectionAutomatic
                setting->band_class_ = 0;
                setting->operation_mode_ = 0;
                ctx->write_data_to_descriptor_argument(0, *setting, nullptr, true);
                ctx->complete(epoc::error_none);
                break;
            }

            case epoc::etel_mobile_phone_notify_network_selection_setting_change:
                network_selection_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
                break;

            case epoc::etel_mobile_phone_notify_network_selection_setting_change_cancel:
                network_selection_change_nof_.complete(epoc::error_cancel);
                ctx->complete(epoc::error_none);
                break;

            case epoc::etel_mobile_phone_notify_stop_in_dtmf_string:
                stop_in_dtmf_string_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
                break;

            case epoc::etel_mobile_phone_notify_stop_in_dtmf_string_cancel:
                stop_in_dtmf_string_nof_.complete(epoc::error_cancel);
                ctx->complete(epoc::error_none);
                break;

            case epoc::etel_mobile_phone_notify_mode_change:
                notify_mode_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_mode_change_cancel:
                notify_mode_change_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_get_network_registration_status:
                get_network_registration_status(ctx);
                break;

            case epoc::etel_mobile_phone_get_signal_strength:
                get_signal_strength(ctx);
                break;

            case epoc::etel_mobile_phone_notify_network_registration_status_change:
                notify_network_registration_status_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_network_registration_status_change_cancel:
                notify_network_registration_status_change_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_notify_signal_strength_change:
                notify_signal_strength_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_signal_strength_change_cancel:
                notify_signal_strength_change_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_get_network_registration_status_cancel:
                get_network_registration_status_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_get_home_network:
                get_home_network(ctx);
                break;

            case epoc::etel_mobile_phone_get_subscriber_id:
                get_subscriber_id(ctx);
                break;

            case epoc::etel_mobile_phone_get_phone_id:
                get_phone_id(ctx);
                break;

            // The no-location variant is the same fetch without the location-area slot,
            // which is never filled in here anyway.
            case epoc::etel_mobile_phone_get_current_network:
            case epoc::etel_mobile_phone_get_current_network_no_location:
                get_current_network(ctx);
                break;

            case epoc::etel_mobile_phone_get_nitz_info:
                get_nitz_info(ctx);
                break;

            case epoc::etel_mobile_phone_notify_nitz_info_change:
                notify_nitz_info_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_nitz_info_change_cancel:
                notify_nitz_info_change_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_notify_current_network_change:
                notify_current_network_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_current_network_change_cancel:
                notify_current_network_change_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_notify_current_network_no_location_change:
                current_network_no_location_change_nof_ = epoc::notify_info(ctx->msg->request_sts, ctx->msg->own_thr);
                break;

            case epoc::etel_mobile_phone_notify_current_network_no_location_change_cancel:
                current_network_no_location_change_nof_.complete(epoc::error_cancel);
                ctx->complete(epoc::error_none);
                break;

            case epoc::etel_mobile_phone_get_current_network_cancel:
                get_current_network_cancel(ctx);
                break;

            case epoc::etel_mobile_phone_notify_indicator_changes:
                notify_indicator_change(ctx);
                break;

            case epoc::etel_mobile_phone_notify_indicator_changes_cancel:
                cancel_indicator_change(ctx);
                break;

            case epoc::etel_mobile_phone_get_battery_info:
                get_battery_info(ctx);
                break;

            case epoc::etel_mobile_phone_notify_battery_info_change:
                notify_battery_info(ctx);
                break;

            case epoc::etel_mobile_phone_notify_battery_info_change_cancel:
                notify_battery_info_cancel(ctx);
                break;

            default:
                dispatch_unhandled(ctx);
                break;
            }
        }
    }

    etel_phone::etel_phone(const epoc::etel_phone_info &info)
        : info_(info)
        , network_info_{} {
        // Initialize default mode
        status_.detect_ = epoc::etel_modem_detect_not_present;
        status_.mode_ = epoc::etel_phone_mode_idle;
    }

    etel_phone::~etel_phone() {
    }

    bool etel_phone::init() {
        status_.detect_ = epoc::etel_modem_detect_present;

        network_info_.mode_ = epoc::etel_mobile_phone_network_mode_gsm;
        network_info_.status_ = epoc::etel_mobile_phone_network_status_available;
        network_info_.band_info_ = epoc::etel_mobile_phone_band_unknown;
        return true;
    }
}
