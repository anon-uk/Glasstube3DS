#include "headers.hpp"

#define BUFFER_SIZE 180

ndspWaveBuf util_ndsp_buffer[24][BUFFER_SIZE];
double util_ndsp_buffer_timestamp[24][BUFFER_SIZE]; // {pts, sample rate}
static u32 util_ndsp_buffer_capacity[24][BUFFER_SIZE]; // bytes held by data_vaddr (Glasstube: reused, not freed per add)

void Util_speaker_init(int play_ch, int music_ch, int sample_rate) {
	float mix[12] = {
	    1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	};

	ndspChnReset(play_ch);
	ndspChnWaveBufClear(play_ch);
	ndspChnSetMix(play_ch, mix);
	if (music_ch == 2) {
		ndspChnSetFormat(play_ch, NDSP_FORMAT_STEREO_PCM16);
		ndspSetOutputMode(NDSP_OUTPUT_STEREO);
	} else {
		ndspChnSetFormat(play_ch, NDSP_FORMAT_MONO_PCM16);
		ndspSetOutputMode(NDSP_OUTPUT_MONO);
	}

	ndspChnSetInterp(play_ch, NDSP_INTERP_LINEAR);
	ndspChnSetRate(play_ch, sample_rate);
	memset(util_ndsp_buffer[play_ch], 0, sizeof(util_ndsp_buffer[play_ch]));
	for (int i = 0; i < BUFFER_SIZE; i++) {
		util_ndsp_buffer[play_ch][i].data_vaddr = NULL;
		util_ndsp_buffer_capacity[play_ch][i] = 0;
	}
}

Result_with_string Util_speaker_add_buffer(int play_ch, int music_ch, u8 *buffer, int size, double pts) {
	Result_with_string result;
	int free_queue = -1;

	for (int i = 0; i < BUFFER_SIZE; i++) {
		if (util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_FREE ||
		    util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_DONE) {
			free_queue = i;
			break;
		}
	}

	if (free_queue == -1) {
		result.code = DEF_ERR_OTHER;
		result.string = "[Error] Queues are full ";
		return result;
	}

	// Glasstube: the slot keeps its linear buffer and only grows it (was a linearAlloc + linearFree per buffer)
	u32 bytes = (u32)size * music_ch;
	if (!util_ndsp_buffer[play_ch][free_queue].data_vaddr || util_ndsp_buffer_capacity[play_ch][free_queue] < bytes) {
		linearFree_concurrent((void *)util_ndsp_buffer[play_ch][free_queue].data_vaddr);
		util_ndsp_buffer_capacity[play_ch][free_queue] = 0;
		u32 cap = bytes < 0x4000 ? 0x4000 : bytes;
		util_ndsp_buffer[play_ch][free_queue].data_vaddr = (u8 *)linearAlloc_concurrent(cap);
		if (util_ndsp_buffer[play_ch][free_queue].data_vaddr == NULL) {
			result.code = DEF_ERR_OUT_OF_LINEAR_MEMORY;
			result.string = DEF_ERR_OUT_OF_LINEAR_MEMORY_STR;
			return result;
		}
		util_ndsp_buffer_capacity[play_ch][free_queue] = cap;
	}

	memcpy((void *)util_ndsp_buffer[play_ch][free_queue].data_vaddr, buffer, bytes);
	// the DSP reads this memory by DMA: write the CPU cache back first (ndspChnWaveBufAdd does not)
	DSP_FlushDataCache((const void *)util_ndsp_buffer[play_ch][free_queue].data_vaddr, bytes);

	util_ndsp_buffer[play_ch][free_queue].nsamples = size / 2;
	// timestamp before the buffer is queued: the clock may read it as soon as the DSP starts playing it
	util_ndsp_buffer_timestamp[play_ch][free_queue] = pts;
	ndspChnWaveBufAdd(play_ch, &util_ndsp_buffer[play_ch][free_queue]);
	return result;
}

double Util_speaker_get_current_timestamp(int play_ch, int sample_rate) {
	if (!Util_speaker_is_playing(play_ch)) {
		return -1;
	}
	double queued_min = INFINITY;
	for (int i = 0; i < BUFFER_SIZE; i++) {
		if (util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_PLAYING) {
			return util_ndsp_buffer_timestamp[play_ch][i] + (double)ndspChnGetSamplePos(play_ch) / sample_rate;
		}
		if (util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_QUEUED) {
			queued_min = std::min(queued_min, util_ndsp_buffer_timestamp[play_ch][i]);
		}
	}
	if (queued_min != INFINITY) {
		return queued_min;
	}
	// weired...
	if (!Util_speaker_is_playing(play_ch)) {
		return -1;
	}
	// really weired...
	logger.error("speaker", "unexpected behavior in get_current_timestamp");
	return -1;
}

void Util_speaker_clear_buffer(int play_ch) {
	ndspChnWaveBufClear(play_ch);
	while (Util_speaker_is_playing(play_ch)) {
		usleep(10000);
	}
	for (int i = 0; i < BUFFER_SIZE; i++) {
		util_ndsp_buffer[play_ch][i].status = NDSP_WBUF_FREE;
		util_ndsp_buffer_timestamp[play_ch][i] = 0.0;
	}
}

void Util_speaker_pause(int play_ch) { ndspChnSetPaused(play_ch, true); }

void Util_speaker_resume(int play_ch) { ndspChnSetPaused(play_ch, false); }

bool Util_speaker_is_paused(int play_ch) { return ndspChnIsPaused(play_ch); }

bool Util_speaker_is_playing(int play_ch) { return ndspChnIsPlaying(play_ch); }

void Util_speaker_exit(int play_ch) {
	ndspChnWaveBufClear(play_ch);
	ndspChnSetPaused(play_ch, false);
	for (int i = 0; i < BUFFER_SIZE; i++) {
		linearFree_concurrent((void *)util_ndsp_buffer[play_ch][i].data_vaddr);
		util_ndsp_buffer[play_ch][i].data_vaddr = NULL;
		util_ndsp_buffer_capacity[play_ch][i] = 0;
	}
}

#ifdef DEF_FPS_DIAG
// DIAGNOSTIC ONLY (ECO_AUDIO_DIAGNOSIS.md): samples per channel still ahead of the DSP (QUEUED buffers plus the rest of
// the PLAYING one). Read-only; the same unlocked status reads as the rest of this file. Host-tested verbatim
// (tests/host/test_fps_audio.cpp).
u32 Util_speaker_queued_samples(int play_ch) {
	u32 total = 0;
	for (int i = 0; i < BUFFER_SIZE; i++) {
		const ndspWaveBuf &buf = util_ndsp_buffer[play_ch][i];
		if (buf.status == NDSP_WBUF_QUEUED) {
			total += buf.nsamples;
		} else if (buf.status == NDSP_WBUF_PLAYING) {
			u32 pos = ndspChnGetSamplePos(play_ch);
			total += pos < buf.nsamples ? buf.nsamples - pos : 0;
		}
	}
	return total;
}
#endif

bool Util_speaker_is_buffer_empty(int play_ch) {
	for (int i = 0; i < BUFFER_SIZE; i++) {
		if (util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_QUEUED ||
		    util_ndsp_buffer[play_ch][i].status == NDSP_WBUF_PLAYING) {
			return false;
		}
	}
	return true;
}
