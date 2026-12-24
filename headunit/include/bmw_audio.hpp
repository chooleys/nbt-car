#pragma once

#include <stddef.h>
#include <stdint.h>
#include <functional>
#include <string>

namespace carlink {
namespace media {

/**
 * Native BMW NBT EVO (ID5/ID6, QNX 6.5.0/6.5.1) Audio & Car Microphone Engine:
 *
 * 1. Entertainment / Browser Stereo Audio Output:
 *    - Dynamically loads /opt/mm/lib/liba2i_client.so and opens BMW's Entertainment A2I input
 *      "/input_stereo_0" (44100 Hz, 16-bit S16LE stereo, 1024B buffers, cookie 0x05555555 / 0x0ABABABA),
 *      routing it through single-flight `/opt/mm/bin/audioconn -b 0x1d0` (BON_BROWSER_ENT).
 *    - Falls back automatically to "/input_stereo_3" / "/input_stereo_4" with `audioconn -b 0xb8`
 *      if "/input_stereo_0" is busy.
 *    - Once `audioconn -b 0x1d0` (or `0xb8`) is active, the car's physical dashboard volume knob and
 *      steering-wheel +/- buttons natively control the BMW amplifier master volume!
 *
 * 2. Stateful Multi-Rate Resampler & -12 dB Navigation / Voice-Assistant Ducking Mixer:
 *    - Accepts CarLife+ MEDIA PCM (44.1k / 48k / 32k / 24k / 16k, mono or stereo) and CarLife+ TTS PCM
 *      (16k / 24k / 44.1k / 48k, mono or stereo), resampling both cleanly to 44100 Hz stereo.
 *    - Automatically ducks background music by -12 dB (0.25x) with smooth attack/hold/release whenever
 *      navigation prompts or Xiaobu/Breeno voice assistant replies play on TTS.
 *
 * 3. Persistent BMW Roof Microphone Uplink ("/output_mono_AirPlayUL", 16 kHz mono S16LE):
 *    - Opens A2I uplink once and keeps it alive for the daemon lifetime (preventing QNX A2I 2nd-open reset),
 *      activates Nuance_ATP_Audio_Service.DSCPSpeechHandsfreeAudio ("Carplay_Siri_1mic") ONLY while VR
 *      capture is requested, applies +9 dB soft-limited voice boost, and re-focuses `0x1d0` afterwards.
 */
class BmwAudioEngine {
public:
    using MicPcmCallback = std::function<void(const uint8_t* pcm_s16le, size_t byte_len)>;

    BmwAudioEngine();
    ~BmwAudioEngine();

    bool init();
    void shutdown();

    // Session lifecycle (called when CarLife+ streaming starts / disconnects)
    void on_session_started();
    void on_session_ended();

    // CarLife+ CL_CH_MEDIA (0x30001..0x30006)
    void configure_media(uint32_t sample_rate, uint32_t channels, uint32_t bits);
    void stop_media(bool pause_only);
    void feed_media_pcm(const uint8_t* pcm_s16le, size_t byte_len);

    // CarLife+ CL_CH_TTS (0x40001..0x40003: Navigation & Voice Assistant speech)
    void configure_tts(uint32_t sample_rate, uint32_t channels, uint32_t bits);
    void stop_tts();
    void feed_tts_pcm(const uint8_t* pcm_s16le, size_t byte_len);

    // CarLife+ CL_CH_VR (0x58001: 16kHz 16-bit mono roof microphone uplink)
    void set_mic_callback(MicPcmCallback cb);
    bool start_vr_mic_capture(const char* reason);
    void stop_vr_mic_capture(const char* reason);
    bool is_vr_mic_active() const;

    // True when CarLife+ currently owns the car's A2I Entertainment route (0x1d0 / 0xb8)
    // False when audio stays on native BMW Bluetooth A2DP/AVRCP (preserving cluster song list)
    bool is_a2i_route_active() const;

    // Ground-truth playback state: true while audible CarLife+ MEDIA PCM is actively streaming
    bool is_media_playing() const;

    // Periodic 1s timer tick (checks VR mic auto-timeout & idle audio route health)
    void on_timer_tick();

    // Read-only diagnostic probe for liba2i_client.so & /opt/mm/bin/audioconn
    static bool probe_audio(std::string* out_report);

private:
    struct Impl;
    Impl* impl_;
};

} // namespace media
} // namespace carlink
