#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "codec_fb.hpp"
#include "codec_tlv.hpp"
#include "message.hpp"

namespace spectra::ipc
{

// ─── Header serialization ────────────────────────────────────────────────────
// Encodes/decodes the fixed 40-byte message header.

void encode_header(const MessageHeader& hdr, std::vector<uint8_t>& out);

std::optional<MessageHeader> decode_header(std::span<const uint8_t> data);

// ─── Full message serialization ──────────────────────────────────────────────

std::vector<uint8_t> encode_message(const Message& msg);

std::optional<Message> decode_message(std::span<const uint8_t> data);

// ─── Payload encode/decode (FlatBuffers by default) ──────────────────────────
// encode_* always emits a 0x01-prefixed FlatBuffers payload.
// decode_* auto-detects format: FlatBuffers (0x01) or legacy TLV (read-only).

std::vector<uint8_t>        encode_hello(const HelloPayload& p);
std::optional<HelloPayload> decode_hello(std::span<const uint8_t> data);

std::vector<uint8_t>          encode_welcome(const WelcomePayload& p);
std::optional<WelcomePayload> decode_welcome(std::span<const uint8_t> data);

std::vector<uint8_t>         encode_resp_ok(const RespOkPayload& p);
std::optional<RespOkPayload> decode_resp_ok(std::span<const uint8_t> data);

std::vector<uint8_t>          encode_resp_err(const RespErrPayload& p);
std::optional<RespErrPayload> decode_resp_err(std::span<const uint8_t> data);

// Why a HELLO got no WELCOME, for the log: the backend's refusal with its
// reason (RESP_ERR, such as ERR_PROTOCOL_VERSION), or what came instead.
// @p answer is the message received after HELLO, nullopt when none came.
std::string handshake_failure(const std::optional<Message>& answer);

std::vector<uint8_t>                   encode_cmd_assign_figures(const CmdAssignFiguresPayload& p);
std::optional<CmdAssignFiguresPayload> decode_cmd_assign_figures(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_create_window(const ReqCreateWindowPayload& p);
std::optional<ReqCreateWindowPayload> decode_req_create_window(std::span<const uint8_t> data);

std::vector<uint8_t>                 encode_req_close_window(const ReqCloseWindowPayload& p);
std::optional<ReqCloseWindowPayload> decode_req_close_window(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_cmd_remove_figure(const CmdRemoveFigurePayload& p);
std::optional<CmdRemoveFigurePayload> decode_cmd_remove_figure(std::span<const uint8_t> data);

std::vector<uint8_t>               encode_cmd_set_active(const CmdSetActivePayload& p);
std::optional<CmdSetActivePayload> decode_cmd_set_active(std::span<const uint8_t> data);

std::vector<uint8_t>                 encode_cmd_close_window(const CmdCloseWindowPayload& p);
std::optional<CmdCloseWindowPayload> decode_cmd_close_window(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_detach_figure(const ReqDetachFigurePayload& p);
std::optional<ReqDetachFigurePayload> decode_req_detach_figure(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_state_snapshot(const StateSnapshotPayload& p);
std::optional<StateSnapshotPayload> decode_state_snapshot(std::span<const uint8_t> data);

std::vector<uint8_t>            encode_state_diff(const StateDiffPayload& p);
std::optional<StateDiffPayload> decode_state_diff(std::span<const uint8_t> data);

std::vector<uint8_t>                   encode_ack_state(const AckStatePayload& p);
std::optional<AckStatePayload>         decode_ack_state(std::span<const uint8_t> data);
std::vector<uint8_t>                   encode_state_document(const StateDocumentPayload& p);
std::optional<StateDocumentPayload>    decode_state_document(std::span<const uint8_t> data);
std::vector<uint8_t>                   encode_state_samples(const StateSamplesPayload& p);
std::optional<StateSamplesPayload>     decode_state_samples(std::span<const uint8_t> data);
std::vector<uint8_t>                   encode_state_document_end(const StateDocumentEndPayload& p);
std::optional<StateDocumentEndPayload> decode_state_document_end(std::span<const uint8_t> data);

std::vector<uint8_t>           encode_evt_input(const EvtInputPayload& p);
std::optional<EvtInputPayload> decode_evt_input(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_create_figure(const ReqCreateFigurePayload& p);
std::optional<ReqCreateFigurePayload> decode_req_create_figure(std::span<const uint8_t> data);

std::vector<uint8_t>                   encode_req_destroy_figure(const ReqDestroyFigurePayload& p);
std::optional<ReqDestroyFigurePayload> decode_req_destroy_figure(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_req_create_axes(const ReqCreateAxesPayload& p);
std::optional<ReqCreateAxesPayload> decode_req_create_axes(std::span<const uint8_t> data);

std::vector<uint8_t>               encode_req_add_series(const ReqAddSeriesPayload& p);
std::optional<ReqAddSeriesPayload> decode_req_add_series(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_remove_series(const ReqRemoveSeriesPayload& p);
std::optional<ReqRemoveSeriesPayload> decode_req_remove_series(std::span<const uint8_t> data);

std::vector<uint8_t>             encode_req_set_data(const ReqSetDataPayload& p);
std::optional<ReqSetDataPayload> decode_req_set_data(std::span<const uint8_t> data);

std::vector<uint8_t>          encode_req_show(const ReqShowPayload& p);
std::optional<ReqShowPayload> decode_req_show(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_req_append_data(const ReqAppendDataPayload& p);
std::optional<ReqAppendDataPayload> decode_req_append_data(std::span<const uint8_t> data);

std::vector<uint8_t>                 encode_req_close_figure(const ReqCloseFigurePayload& p);
std::optional<ReqCloseFigurePayload> decode_req_close_figure(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_export_figure(const ReqExportFigurePayload& p);
std::optional<ReqExportFigurePayload> decode_req_export_figure(std::span<const uint8_t> data);

std::vector<uint8_t>                   encode_req_set_properties(const ReqSetPropertiesPayload& p);
std::optional<ReqSetPropertiesPayload> decode_req_set_properties(std::span<const uint8_t> data);

std::vector<uint8_t>              encode_req_apply_ops(const ReqApplyOpsPayload& p);
std::optional<ReqApplyOpsPayload> decode_req_apply_ops(std::span<const uint8_t> data);

std::vector<uint8_t>           encode_state_ops(const StateOpsPayload& p);
std::optional<StateOpsPayload> decode_state_ops(std::span<const uint8_t> data);

std::vector<uint8_t> encode_req_set_color_values(const ReqSetColorValuesPayload& p);
std::optional<ReqSetColorValuesPayload> decode_req_set_color_values(std::span<const uint8_t> data);

std::vector<uint8_t>                   encode_req_set_data_origin(const ReqSetDataOriginPayload& p);
std::optional<ReqSetDataOriginPayload> decode_req_set_data_origin(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_req_set_samples(const ReqSetSamplesPayload& p);
std::optional<ReqSetSamplesPayload> decode_req_set_samples(std::span<const uint8_t> data);

std::vector<uint8_t>                 encode_req_get_document(const ReqGetDocumentPayload& p);
std::optional<ReqGetDocumentPayload> decode_req_get_document(std::span<const uint8_t> data);
std::vector<uint8_t>                 encode_resp_document(const RespDocumentPayload& p);
std::optional<RespDocumentPayload>   decode_resp_document(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_req_apply_style(const ReqApplyStylePayload& p);
std::optional<ReqApplyStylePayload> decode_req_apply_style(std::span<const uint8_t> data);

std::vector<uint8_t>                   encode_req_add_annotation(const ReqAddAnnotationPayload& p);
std::optional<ReqAddAnnotationPayload> decode_req_add_annotation(std::span<const uint8_t> data);

std::vector<uint8_t> encode_req_clear_annotations(const ReqClearAnnotationsPayload& p);
std::optional<ReqClearAnnotationsPayload> decode_req_clear_annotations(
    std::span<const uint8_t> data);

std::vector<uint8_t>             encode_req_add_knob(const ReqAddKnobPayload& p);
std::optional<ReqAddKnobPayload> decode_req_add_knob(std::span<const uint8_t> data);

std::vector<uint8_t>               encode_req_reconnect(const ReqReconnectPayload& p);
std::optional<ReqReconnectPayload> decode_req_reconnect(std::span<const uint8_t> data);

std::optional<ReqAnimStartPayload> decode_req_anim_start(std::span<const uint8_t> data);

std::vector<uint8_t> encode_resp_figure_created(const RespFigureCreatedPayload& p);
std::optional<RespFigureCreatedPayload> decode_resp_figure_created(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_resp_axes_created(const RespAxesCreatedPayload& p);
std::optional<RespAxesCreatedPayload> decode_resp_axes_created(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_resp_series_added(const RespSeriesAddedPayload& p);
std::optional<RespSeriesAddedPayload> decode_resp_series_added(std::span<const uint8_t> data);

std::vector<uint8_t>                 encode_resp_figure_list(const RespFigureListPayload& p);
std::optional<RespFigureListPayload> decode_resp_figure_list(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_evt_window_closed(const EvtWindowClosedPayload& p);
std::optional<EvtWindowClosedPayload> decode_evt_window_closed(std::span<const uint8_t> data);

std::vector<uint8_t> encode_evt_figure_destroyed(const EvtFigureDestroyedPayload& p);
std::optional<EvtFigureDestroyedPayload> decode_evt_figure_destroyed(std::span<const uint8_t> data);

std::vector<uint8_t>                  encode_req_declare_topic(const ReqDeclareTopicPayload& p);
std::optional<ReqDeclareTopicPayload> decode_req_declare_topic(std::span<const uint8_t> data);

std::vector<uint8_t> encode_req_publish_topic_samples(const ReqPublishTopicSamplesPayload& p);
std::optional<ReqPublishTopicSamplesPayload> decode_req_publish_topic_samples(
    std::span<const uint8_t> data);

std::vector<uint8_t> encode_req_subscribe_topic(const ReqSubscribeTopicPayload& p);
std::optional<ReqSubscribeTopicPayload> decode_req_subscribe_topic(std::span<const uint8_t> data);

std::vector<uint8_t> encode_req_unsubscribe_topic(const ReqUnsubscribeTopicPayload& p);
std::optional<ReqUnsubscribeTopicPayload> decode_req_unsubscribe_topic(
    std::span<const uint8_t> data);

std::vector<uint8_t>                encode_req_list_topics(const ReqListTopicsPayload& p);
std::optional<ReqListTopicsPayload> decode_req_list_topics(std::span<const uint8_t> data);

std::vector<uint8_t>                encode_resp_topic_list(const RespTopicListPayload& p);
std::optional<RespTopicListPayload> decode_resp_topic_list(std::span<const uint8_t> data);

std::vector<uint8_t> encode_resp_subscribe_topic(const RespSubscribeTopicPayload& p);
std::optional<RespSubscribeTopicPayload> decode_resp_subscribe_topic(std::span<const uint8_t> data);

std::vector<uint8_t> encode_evt_topic_list_changed(const EvtTopicListChangedPayload& p);
std::optional<EvtTopicListChangedPayload> decode_evt_topic_list_changed(
    std::span<const uint8_t> data);

}   // namespace spectra::ipc
