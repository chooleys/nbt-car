#include "wfd_rtsp.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace carlink {
namespace protocol {

namespace {

std::string trim(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return s.substr(b, e - b);
}

std::string to_lower(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) {
        s[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(s[i])));
    }
    return s;
}

int parse_cseq(const std::map<std::string, std::string>& headers) {
    std::map<std::string, std::string>::const_iterator it = headers.find("cseq");
    if (it == headers.end()) return 1;
    return std::atoi(it->second.c_str());
}

} // namespace

// ============================================================================
// WfdRtspSession
// ============================================================================
WfdRtspSession::WfdRtspSession(const DaemonConfig& cfg, const WfdCallbacks& cbs)
    : cfg_(cfg), cbs_(cbs), state_(WFD_IDLE), local_cseq_(100) {
    params_.rtp_udp_port  = 15550;
    params_.uibc_tcp_port = 15551;
    params_.width         = cfg.width  > 0 ? cfg.width  : 1280;
    params_.height        = cfg.height > 0 ? cfg.height : 480;
    params_.fps           = cfg.fps    > 0 ? cfg.fps    : 30;
    params_.uibc_enabled  = false;
}

void WfdRtspSession::on_connected() {
    rx_buf_.clear();
    state_ = WFD_IDLE;
    local_cseq_ = 100;
    pending_sink_method_.clear();
    params_.session_id.clear();
    params_.presentation_url.clear();
    params_.uibc_enabled = false;
    std::printf("[WFD-RTSP] Peer connected on :%u -> waiting for M1 OPTIONS\n", cfg_.rtsp_port);
}

void WfdRtspSession::on_disconnected() {
    if (state_ == WFD_M7_PLAYING || state_ == WFD_PAUSED) {
        if (cbs_.on_stream_teardown) cbs_.on_stream_teardown();
    }
    rx_buf_.clear();
    state_ = WFD_IDLE;
    std::printf("[WFD-RTSP] Peer disconnected\n");
}

void WfdRtspSession::on_bytes_received(const uint8_t* data, size_t len) {
    if (!data || len == 0) return;
    rx_buf_.append(reinterpret_cast<const char*>(data), len);
    parse_and_dispatch();
}

void WfdRtspSession::parse_and_dispatch() {
    while (!rx_buf_.empty()) {
        // Support RFC 2326 TCP Interleaved RTP ('$' <1B channel> <2B BE length> <payload>)
        // used by certain ColorOS / OPPO Car+ builds when UDP is blocked or bypassed.
        if (rx_buf_[0] == '$') {
            if (rx_buf_.size() < 4) return;
            uint8_t ch = static_cast<uint8_t>(rx_buf_[1]);
            uint16_t rtp_len = static_cast<uint16_t>(
                (static_cast<uint16_t>(static_cast<uint8_t>(rx_buf_[2])) << 8) |
                static_cast<uint8_t>(rx_buf_[3]));
            if (rx_buf_.size() < 4u + rtp_len) return;
            if (cbs_.on_interleaved_rtp && rtp_len > 0) {
                cbs_.on_interleaved_rtp(
                    ch, reinterpret_cast<const uint8_t*>(rx_buf_.data() + 4), rtp_len);
            }
            rx_buf_.erase(0, 4u + rtp_len);
            continue;
        }

        size_t hdr_end = rx_buf_.find("\r\n\r\n");
        if (hdr_end == std::string::npos) return;

        std::string hdr_block = rx_buf_.substr(0, hdr_end);
        std::istringstream iss(hdr_block);
        std::string first_line;
        if (!std::getline(iss, first_line)) return;
        first_line = trim(first_line);

        std::map<std::string, std::string> headers;
        std::string line;
        while (std::getline(iss, line)) {
            line = trim(line);
            size_t colon = line.find(':');
            if (colon != std::string::npos) {
                std::string k = to_lower(trim(line.substr(0, colon)));
                std::string v = trim(line.substr(colon + 1));
                headers[k] = v;
            }
        }

        size_t content_len = 0;
        std::map<std::string, std::string>::const_iterator cl_it = headers.find("content-length");
        if (cl_it != headers.end()) {
            content_len = static_cast<size_t>(std::atoi(cl_it->second.c_str()));
        }

        size_t total_len = hdr_end + 4 + content_len;
        if (rx_buf_.size() < total_len) return; // Wait for full RTSP body

        std::string body = rx_buf_.substr(hdr_end + 4, content_len);
        rx_buf_.erase(0, total_len);

        if (first_line.compare(0, 5, "RTSP/") == 0) {
            // Response to our Sink-initiated request (e.g. M6 SETUP / M7 PLAY)
            int code = 0;
            size_t sp = first_line.find(' ');
            if (sp != std::string::npos) {
                code = std::atoi(first_line.c_str() + sp + 1);
            }
            handle_response(code, headers, body);
        } else {
            // Request from OPPO Car+ Source (M1 OPTIONS, M3 GET_PARAMETER, M4/M5 SET_PARAMETER...)
            std::istringstream fl(first_line);
            std::string method, uri, proto;
            fl >> method >> uri >> proto;
            handle_request(method, uri, headers, body);
        }
    }
}

std::string WfdRtspSession::build_wfd_video_formats() const {
    // Verified OPPO ColorOS / ICCOA CarLink WFD H.264 capability profile
    return "28 00 01 01 FFFFFFFF FFFFFFFF FFFFFFFF 00 0000 0000 00 none none";
}

std::string WfdRtspSession::build_get_param_body(const std::string& req_body) const {
    (void)req_body;
    // ColorOS requires wfd_car_display_mode & ovm_control_capability in M3 response
    // even when not explicitly listed in the Source's M3 query body.
    uint32_t dpi = cfg_.dpi > 0 ? cfg_.dpi : 240;
    std::ostringstream out;
    out << "wfd_car_display_mode: mode=0;display=" << params_.width << ":" << params_.height
        << ";dpi=" << dpi << ";fps=" << params_.fps << "\r\n"
        << "wfd_video_formats: " << build_wfd_video_formats() << "\r\n"
        << "wfd_audio_codecs: AAC 0000000F 00\r\n"
        << "wfd_client_rtp_ports: RTP/AVP/TCP;unicast 19000 0 mode=play\r\n"
        << "wfd_uibc_capability: input_category_list=GENERIC;generic_cap_list=Keyboard, Mouse, SingleTouch;hidc_cap_list=none;port=none;uibc_encrypted=false\r\n"
        << "ovm_control_capability: supported\r\n"
        << "wfd_standby_resume_capability: supported\r\n";
    return out.str();
}

void WfdRtspSession::send_reply(int cseq, const std::string& extra_headers, const std::string& body) {
    if (!cbs_.send_rtsp) return;
    std::ostringstream oss;
    oss << "RTSP/1.0 200 OK\r\n"
        << "CSeq: " << cseq << "\r\n";
    if (!extra_headers.empty()) {
        oss << extra_headers;
    }
    if (!body.empty()) {
        oss << "Content-Type: text/parameters\r\n"
            << "Content-Length: " << body.size() << "\r\n\r\n"
            << body;
    } else {
        oss << "\r\n";
    }
    cbs_.send_rtsp(oss.str());
}

void WfdRtspSession::handle_request(const std::string& method,
                                    const std::string& uri,
                                    const std::map<std::string, std::string>& headers,
                                    const std::string& body) {
    (void)uri;
    int cseq = parse_cseq(headers);

    if (method == "OPTIONS") {
        std::printf("[WFD-RTSP] <- M1 OPTIONS (CSeq=%d)\n", cseq);
        send_reply(cseq,
                   "Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER\r\n",
                   "");
        if (state_ == WFD_IDLE && cbs_.send_rtsp) {
            std::ostringstream m2;
            m2 << "OPTIONS * RTSP/1.0\r\n"
               << "CSeq: " << (++local_cseq_) << "\r\n"
               << "Require: org.wfa.wfd1.0\r\n\r\n";
            pending_sink_method_ = "OPTIONS";
            cbs_.send_rtsp(m2.str());
        }
        state_ = WFD_M1_OPTIONS_DONE;
        return;
    }

    if (method == "GET_PARAMETER") {
        if (body.empty()) {
            // M16 Keepalive ping from Source
            send_reply(cseq, "", "");
            return;
        }
        std::printf("[WFD-RTSP] <- M3 GET_PARAMETER (CSeq=%d)\n", cseq);
        std::string reply_body = build_get_param_body(body);
        send_reply(cseq, "", reply_body);
        state_ = WFD_M3_CAPS_SENT;
        return;
    }

    if (method == "SET_PARAMETER") {
        std::printf("[WFD-RTSP] <- M4/M5 SET_PARAMETER (CSeq=%d)\n", cseq);
        bool trigger_setup    = false;
        bool trigger_pause    = false;
        bool trigger_teardown = false;

        std::istringstream iss(body);
        std::string line;
        while (std::getline(iss, line)) {
            line = trim(line);
            size_t colon = line.find(':');
            if (colon == std::string::npos) continue;
            std::string k = to_lower(trim(line.substr(0, colon)));
            std::string v = trim(line.substr(colon + 1));

            if (k == "wfd_presentation_url") {
                // Format: "<url0> none" -> take first token
                size_t sp = v.find(' ');
                params_.presentation_url = (sp == std::string::npos) ? v : v.substr(0, sp);
            } else if (k == "wfd_uibc_setting") {
                params_.uibc_enabled = (to_lower(v) == "enable");
            } else if (k == "wfd_trigger_method") {
                std::string tv = to_lower(v);
                if (tv == "setup") trigger_setup = true;
                else if (tv == "pause") trigger_pause = true;
                else if (tv == "teardown") trigger_teardown = true;
            }
        }

        send_reply(cseq, "", "");
        state_ = WFD_M4_PARAMS_SET;

        if (trigger_setup) {
            send_sink_setup();
        } else if (trigger_pause) {
            state_ = WFD_PAUSED;
            if (cbs_.on_stream_pause) cbs_.on_stream_pause();
        } else if (trigger_teardown) {
            state_ = WFD_IDLE;
            if (cbs_.on_stream_teardown) cbs_.on_stream_teardown();
        }
        return;
    }

    // Source-driven SETUP / PLAY / PAUSE / TEARDOWN compatibility
    if (method == "SETUP") {
        params_.session_id = "CARLINK001";
        std::ostringstream hdr;
        hdr << "Session: " << params_.session_id << ";timeout=60\r\n"
            << "Transport: RTP/AVP/UDP;unicast;client_port=" << params_.rtp_udp_port << "\r\n";
        send_reply(cseq, hdr.str(), "");
        state_ = WFD_M6_SETUP_DONE;
        std::printf("[WFD-RTSP] <- Source-driven SETUP OK (RTP UDP :%u)\n", params_.rtp_udp_port);
        return;
    }

    if (method == "PLAY") {
        send_reply(cseq, "Session: " + params_.session_id + "\r\n", "");
        state_ = WFD_M7_PLAYING;
        std::printf("[WFD-RTSP] <- PLAY OK -> STREAMING (%ux%u@%ufps)\n",
                    params_.width, params_.height, params_.fps);
        if (cbs_.on_stream_play) cbs_.on_stream_play(params_);
        return;
    }

    if (method == "PAUSE") {
        send_reply(cseq, "", "");
        state_ = WFD_PAUSED;
        if (cbs_.on_stream_pause) cbs_.on_stream_pause();
        return;
    }

    if (method == "TEARDOWN") {
        send_reply(cseq, "", "");
        state_ = WFD_IDLE;
        if (cbs_.on_stream_teardown) cbs_.on_stream_teardown();
        return;
    }
}

void WfdRtspSession::send_sink_setup() {
    if (!cbs_.send_rtsp) return;
    std::string url = params_.presentation_url.empty()
                          ? "rtsp://localhost/wfd1.0/streamid=0"
                          : params_.presentation_url;
    std::ostringstream oss;
    oss << "SETUP " << url << " RTSP/1.0\r\n"
        << "CSeq: " << (++local_cseq_) << "\r\n"
        << "Transport: RTP/AVP/TCP;unicast;client_port=" << params_.rtp_udp_port << "\r\n\r\n";
    pending_sink_method_ = "SETUP";
    std::printf("[WFD-RTSP] -> M6 SETUP (%s, rtp_tcp_port=%u)\n", url.c_str(), params_.rtp_udp_port);
    cbs_.send_rtsp(oss.str());
}

void WfdRtspSession::send_sink_play() {
    if (!cbs_.send_rtsp) return;
    std::string url = params_.presentation_url.empty()
                          ? "rtsp://localhost/wfd1.0/streamid=0"
                          : params_.presentation_url;
    std::ostringstream oss;
    oss << "PLAY " << url << " RTSP/1.0\r\n"
        << "CSeq: " << (++local_cseq_) << "\r\n"
        << "Session: " << params_.session_id << "\r\n\r\n";
    pending_sink_method_ = "PLAY";
    std::printf("[WFD-RTSP] -> M7 PLAY (Session=%s)\n", params_.session_id.c_str());
    cbs_.send_rtsp(oss.str());
}

void WfdRtspSession::handle_response(int status_code,
                                     const std::map<std::string, std::string>& headers,
                                     const std::string& body) {
    (void)body;
    if (status_code != 200) {
        std::fprintf(stderr, "[WFD-RTSP] Sink request '%s' failed with RTSP %d\n",
                     pending_sink_method_.c_str(), status_code);
        return;
    }

    if (pending_sink_method_ == "SETUP") {
        std::map<std::string, std::string>::const_iterator it = headers.find("session");
        if (it != headers.end()) {
            size_t semi = it->second.find(';');
            params_.session_id = (semi == std::string::npos) ? it->second : it->second.substr(0, semi);
        } else {
            params_.session_id = "CARLINK001";
        }
        state_ = WFD_M6_SETUP_DONE;
        send_sink_play();
    } else if (pending_sink_method_ == "PLAY") {
        pending_sink_method_.clear();
        state_ = WFD_M7_PLAYING;
        std::printf("[WFD-RTSP] <- M7 PLAY 200 OK -> STREAMING ACTIVE!\n");
        if (cbs_.on_stream_play) cbs_.on_stream_play(params_);
    } else if (pending_sink_method_ == "PAUSE") {
        pending_sink_method_.clear();
        state_ = WFD_PAUSED;
        if (cbs_.on_stream_pause) cbs_.on_stream_pause();
    }
}

bool WfdRtspSession::request_pause() {
    if (state_ != WFD_M7_PLAYING || !cbs_.send_rtsp || params_.session_id.empty()) return false;
    std::string url = params_.presentation_url.empty()
                          ? "rtsp://localhost/wfd1.0/streamid=0"
                          : params_.presentation_url;
    std::ostringstream oss;
    oss << "PAUSE " << url << " RTSP/1.0\r\n"
        << "CSeq: " << (++local_cseq_) << "\r\n"
        << "Session: " << params_.session_id << "\r\n\r\n";
    pending_sink_method_ = "PAUSE";
    return cbs_.send_rtsp(oss.str());
}

bool WfdRtspSession::request_resume() {
    if (state_ != WFD_PAUSED || !cbs_.send_rtsp || params_.session_id.empty()) return false;
    send_sink_play();
    return true;
}

// ============================================================================
// UIBC Packet Encoder (WFD Spec 4.11)
// ============================================================================
std::vector<uint8_t> UibcEncoder::encode_generic_key(uint16_t key_code_1, bool pressed) {
    // 4B UIBC header + 1B type(3=KeyDown,4=KeyUp) + 2B body_len(5) + 1B rsv + 2B key1 + 2B key2 = 12 bytes
    std::vector<uint8_t> pkt(12, 0x00);
    pkt[0] = 0x00; // Version=0, T=0, Reserved=0
    pkt[1] = 0x00; // Input Category = 0 (GENERIC)
    pkt[2] = 0x00; // Total UIBC packet length hi
    pkt[3] = 12;   // Total UIBC packet length lo
    pkt[4] = pressed ? 0x03 : 0x04;
    pkt[5] = 0x00; // Generic IE length hi
    pkt[6] = 0x05; // Generic IE length lo
    pkt[7] = 0x00; // Reserved
    pkt[8] = static_cast<uint8_t>((key_code_1 >> 8) & 0xFFU);
    pkt[9] = static_cast<uint8_t>(key_code_1 & 0xFFU);
    pkt[10] = 0x00;
    pkt[11] = 0x00;
    return pkt;
}

std::vector<uint8_t> UibcEncoder::encode_generic_touch(uint8_t event_type,
                                                       uint8_t pointer_id,
                                                       uint16_t x,
                                                       uint16_t y) {
    // 4B UIBC header + 1B type(0=Down,1=Up,2=Move) + 2B len(6) + 1B num_ptrs(1) + 1B ptr_id + 2B X + 2B Y = 13 bytes
    std::vector<uint8_t> pkt(13, 0x00);
    pkt[0] = 0x00;
    pkt[1] = 0x00; // GENERIC
    pkt[2] = 0x00;
    pkt[3] = 13;
    pkt[4] = event_type;
    pkt[5] = 0x00;
    pkt[6] = 0x06;
    pkt[7] = 0x01; // 1 pointer
    pkt[8] = pointer_id;
    pkt[9]  = static_cast<uint8_t>((x >> 8) & 0xFFU);
    pkt[10] = static_cast<uint8_t>(x & 0xFFU);
    pkt[11] = static_cast<uint8_t>((y >> 8) & 0xFFU);
    pkt[12] = static_cast<uint8_t>(y & 0xFFU);
    return pkt;
}

uint16_t UibcEncoder::map_bmw_key_to_uibc(int32_t bmw_key_code) {
    // Map BMW iDrive ZBE / MFL keys to standard Android/X11-compatible UIBC keycodes
    switch (bmw_key_code) {
        case KEY_IDRIVE_PUSH:   return 0x000D; // ENTER / DPAD_CENTER
        case KEY_IDRIVE_BACK:   return 0x001B; // ESC / BACK
        case KEY_IDRIVE_OPTION: return 0x0052; // MENU / OPTION
        case KEY_MFL_VOICE:     return 0x00E7; // VOICE_ASSIST (OPPO Breeno / 小布)
        case KEY_MFL_NEXT:      return 0x0057; // MEDIA_NEXT
        case KEY_MFL_PREV:      return 0x0058; // MEDIA_PREVIOUS
        default:                return 0x0000;
    }
}

int32_t UibcEncoder::map_bmw_key_to_android(int32_t bmw_key_code) {
    switch (bmw_key_code) {
        case KEY_IDRIVE_PUSH:   return 23;   // KEYCODE_DPAD_CENTER
        case KEY_IDRIVE_BACK:   return 4;    // KEYCODE_BACK
        case KEY_IDRIVE_OPTION: return 8103; // OPPO Car+ MAIN / HOME
        case KEY_MFL_VOICE:     return 231;  // KEYCODE_VOICE_ASSIST
        case KEY_MFL_NEXT:      return 87;   // KEYCODE_MEDIA_NEXT
        case KEY_MFL_PREV:      return 88;   // KEYCODE_MEDIA_PREVIOUS
        default:                return 0;
    }
}

std::vector<uint8_t> UibcEncoder::encode_coloros_key_json(int32_t android_keycode, int32_t action) {
    char buf[128];
    int n = std::snprintf(buf, sizeof(buf),
                          "{\"type\":2,\"action\":%d,\"keycode\":%d,\"metaState\":0}",
                          action, android_keycode);
    if (n <= 0) return std::vector<uint8_t>();
    return std::vector<uint8_t>(buf, buf + n);
}

std::vector<uint8_t> UibcEncoder::encode_coloros_touch_json(uint8_t action,
                                                            uint32_t width,
                                                            uint32_t height,
                                                            uint32_t x,
                                                            uint32_t y) {
    if (width == 0) width = 1280;
    if (height == 0) height = 720;
    if (x >= width) x = width - 1;
    if (y >= height) y = height - 1;
    char buf[192];
    int n = std::snprintf(
        buf, sizeof(buf),
        "{\"type\":1,\"action\":%u,\"width\":%u,\"height\":%u,\"count\":1,\"trackID0\":0,\"x0\":%u,\"y0\":%u}",
        static_cast<unsigned>(action), width, height, x, y);
    if (n <= 0) return std::vector<uint8_t>();
    return std::vector<uint8_t>(buf, buf + n);
}

} // namespace protocol
} // namespace carlink
