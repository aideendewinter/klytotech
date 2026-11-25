/* Klytotech assets — audio importer (WAV/OGG/FLAC/MP3 via miniaudio's
 * decoders).
 *
 * Short sounds are decoded at cook time to interleaved int16 PCM at the
 * source rate and channel count (the mixer resamples). Long sounds (music,
 * ambience) keep their encoded bytes and are decoded while streaming, so
 * memory stays small. The split is the `stream_after_seconds` setting
 * (default 10), or force it with `stream #true` / `stream #false`. */
#include "assets_internal.h"

#include "kly/fs.h"
#include "kly/log.h"

#include <miniaudio.h>

static int16_t to_s16(float x) {
    float s = x * 32767.0f;
    if (s >= 32767.0f) return 32767;
    if (s <= -32768.0f) return -32768;
    return (int16_t)(s < 0.0f ? s - 0.5f : s + 0.5f);
}

bool cook_audio(const CookInput *in, CookOutput *out) {
    size_t size;
    char *data = kly_fs_read(in->source_path, &size);
    if (!data) {
        COOK_ERROR(out, "audio: can't read %s", in->source_path);
        return false;
    }
    ma_decoder_config cfg = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_decoder dec;
    if (ma_decoder_init_memory(data, size, &cfg, &dec) != MA_SUCCESS) {
        COOK_ERROR(out, "audio %s: unrecognised or corrupt file", in->source_path);
        kly_free(data);
        return false;
    }
    KlyCookedAudioInfo info = { dec.outputSampleRate, dec.outputChannels, 0, KLY_AUDIO_PCM_S16, { 0 } };
    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&dec, &length) != MA_SUCCESS) length = 0;

    const KlyKdlValue *force = in->settings ? kly_kdl_get_prop(in->settings, "stream") : NULL;
    const KlyKdlNode *force_node = in->settings ? kly_kdl_child(in->settings, "stream") : NULL;
    if (!force && force_node) force = kly_kdl_get_arg(force_node, 0);
    double after = setting_float(in->settings, "stream_after_seconds", 10.0);
    bool stream = force && force->type == KLY_KDL_BOOL
                      ? force->b
                      : length > 0 && (double)length > after * (double)info.sample_rate;

    KlyVec(int16_t) pcm = { 0 };
    if (!stream) {
        float buf[4096];
        uint32_t chunk = (uint32_t)(KLY_ARRAY_COUNT(buf) / info.channels);
        for (;;) {
            ma_uint64 got = 0;
            ma_result r = ma_decoder_read_pcm_frames(&dec, buf, chunk, &got);
            uint32_t at = pcm.len;
            kly_vec_resize(&pcm, at + (uint32_t)got * info.channels);
            for (ma_uint64 i = 0; i < got * info.channels; ++i) pcm.data[at + i] = to_s16(buf[i]);
            info.frame_count += got;
            if (r != MA_SUCCESS || got < chunk) break;
        }
    } else {
        info.encoding = KLY_AUDIO_ENCODED;
        info.frame_count = length;
    }
    ma_decoder_uninit(&dec);

    CookWriter w;
    cw_init(&w, KLY_COOKED_AUDIO, in->guid, in->key);
    cw_section(&w, KLY_FOURCC('A', 'U', 'D', 'I'), 1, &info, sizeof info);
    if (stream) cw_section(&w, KLY_FOURCC('D', 'A', 'T', 'A'), 1, data, size);
    else cw_section(&w, KLY_FOURCC('D', 'A', 'T', 'A'), 1, pcm.data, sizeof(int16_t) * pcm.len);
    cw_finish(&w, out);
    cw_free(&w);
    kly_vec_free(&pcm);
    kly_free(data);
    return true;
}
