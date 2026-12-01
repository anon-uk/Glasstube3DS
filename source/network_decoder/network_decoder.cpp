#include "headers.hpp"
#include "network_decoder.hpp"
#include "network_downloader.hpp"
#include "util/freeze_diag.hpp"
#include <numeric>

extern "C" void memcpy_asm(u8 *, u8 *, int);

static_assert(AVERROR_EOF == playback_diag::AVERROR_EOF_VALUE, "playback_diag AVERROR_EOF mirror out of sync");

/* --------------------------------------------------------- */
/*                  NetworkDecoderFFmpegIOData               */
/* --------------------------------------------------------- */
void NetworkDecoderFFmpegIOData::deinit_(int type, bool deinit_stream) {
	delete opaque[type];
	opaque[type] = NULL;
	if (io_context[type]) {
		av_freep(&io_context[type]->buffer);
	}
	av_freep(&io_context[type]);
	avformat_close_input(&format_context[type]);
	if (deinit_stream) {
		// the downloader may delete the stream as soon as its quit is published: drop every alias first (a combined
		// stream is also the other entry), so that it is closed and quit exactly once and never touched afterwards
		NetworkStream *stream = network_stream[type];
		network_stream[type] = NULL;
		if (network_stream[!type] == stream) {
			network_stream[!type] = NULL;
		}
		if (stream) {
			stream->close_local(); // SD file closed now, not when the downloader deletes the stream later
			stream->quit_request = true;
		}
	}
}
void NetworkDecoderFFmpegIOData::deinit(bool deinit_stream) {
	for (int type = 0; type < 2; type++) {
		deinit_(type, deinit_stream);
	}
}
static int read_network_stream(void *opaque, u8 *buf, int buf_size_) { // size or AVERROR_EOF
	NetworkDecoder *decoder = ((std::pair<NetworkDecoder *, NetworkStream *> *)opaque)->first;
	NetworkStream *stream = ((std::pair<NetworkDecoder *, NetworkStream *> *)opaque)->second;
	size_t buf_size = buf_size_;

	// Util_log_save("dec", "read " + std::to_string(stream->read_head) + " " + std::to_string(buf_size_) + " " +
	// std::to_string(stream->len));
	bool cpu_limited = false;
	const char *prev_phase = NULL;
retry:
	while (!stream->ready ||
	       !stream->is_data_available(stream->read_head, std::min<u64>(buf_size, stream->len - stream->read_head))) {
		if (stream->ready && stream->read_head >= stream->len) {
			logger.error("dec",
			             "read beyond eof : " + std::to_string(stream->read_head) + " " + std::to_string(stream->len));
			goto fail; // beyond the eof
		}
		if (!stream->disable_interrupt && decoder->interrupt) {
			logger.info("dec", "read interrupt");
			decoder->need_reinit = true;
			goto fail;
		}
		stream->network_waiting_status = "Reading stream";
		if (!cpu_limited) {
			cpu_limited = true;
			add_cpu_limit(ADDITIONAL_CPU_LIMIT);
			prev_phase = freeze_diag::current_phase();
			freeze_diag::phase("dec:read_wait"); // diagnostic: waiting for the downloader
		}
		usleep(20000);
		if (stream->error || stream->quit_request) {
			// show the error message only once per stream
			if (!stream->read_dead_tried) {
				stream->read_dead_tried = true,
				logger.error("dec", "read dead stream : " + std::string(stream->error ? "error" : "quitted"));
			}
			goto fail;
		}
	}
	if (cpu_limited) {
		cpu_limited = false;
		remove_cpu_limit(ADDITIONAL_CPU_LIMIT);
		freeze_diag::phase(prev_phase);
	}
	stream->network_waiting_status = NULL;

	{
		auto tmp = stream->get_data(stream->read_head, std::min<u64>(buf_size, stream->len - stream->read_head));
		size_t read_size = tmp.size();
		if (!read_size && !stream->local && !stream->error && !stream->quit_request &&
		    stream->read_head < stream->len) {
			// Glasstube: the block was evicted from the cache after is_data_available(); wait for it again instead
			// of reporting a false end of stream (which used to end playback or trigger a reload)
			goto retry;
		}
		stream->read_head += read_size;
		memcpy(buf, &tmp[0], read_size);
		if (!read_size) {
			return AVERROR_EOF;
		}
		return read_size;
	}

fail:
	if (cpu_limited) {
		cpu_limited = false;
		remove_cpu_limit(ADDITIONAL_CPU_LIMIT);
		freeze_diag::phase(prev_phase);
	}
	stream->network_waiting_status = NULL;
	return AVERROR_EOF;
}
static int64_t seek_network_stream(void *opaque, s64 offset, int whence) { // size or AVERROR_EOF
	NetworkDecoder *decoder = ((std::pair<NetworkDecoder *, NetworkStream *> *)opaque)->first;
	NetworkStream *stream = ((std::pair<NetworkDecoder *, NetworkStream *> *)opaque)->second;

	(void)decoder;

	while (!stream->ready) {
		stream->network_waiting_status = "Reading stream (init, seek)";
		usleep(20000);
		if (stream->error || stream->quit_request) {
			stream->network_waiting_status = NULL;
			return -1;
		}
	}
	stream->network_waiting_status = NULL;

	if (whence == AVSEEK_SIZE) {
		// Util_log_save("dec", "inquire size : " + std::to_string(stream->len));
		return stream->len;
	}

	u64 new_pos = 0;
	if (whence == SEEK_SET) {
		new_pos = offset;
	} else if (whence == SEEK_CUR) {
		new_pos = stream->read_head + offset;
	} else if (whence == SEEK_END) {
		new_pos = stream->len + offset;
	}

	// Util_log_save("dec", "seek " + std::to_string(new_pos) + " " + std::to_string(stream->len));

	if (new_pos > stream->len) {
		stream->evidence.note_seek_rejected(new_pos); // evidence for "root atom offset ...: partial file"
		return -1;
	}

	stream->read_head = new_pos;

	return stream->read_head;
}

void ffmpeg_log_callback(void *, int level, const char *fmt, va_list vargs) {
	char buf[256] = {0};
	vsnprintf(buf, 256, fmt, vargs);
	if (level <= AV_LOG_WARNING) {
		logger.info("ffmpeg", buf);
	}
}

#define NETWORK_BUFFER_SIZE 0x10000
Result_with_string NetworkDecoderFFmpegIOData::init_(int type, NetworkDecoder *parent_decoder) {
	Result_with_string result;
	int ffmpeg_result;

	network_stream[type]->read_head = 0;
	network_stream[type]->evidence.clear_seek_evidence(); // fresh demux pass: seek evidence starts over

	opaque[type] = new std::pair<NetworkDecoder *, NetworkStream *>(parent_decoder, network_stream[type]);
	unsigned char *buffer = (unsigned char *)av_malloc(NETWORK_BUFFER_SIZE);
	if (!buffer) {
		result.error_description = "network buffer allocation failed";
		result.code = DEF_ERR_OUT_OF_MEMORY;
		result.string = DEF_ERR_OUT_OF_MEMORY_STR;
		return result;
	}
	io_context[type] = avio_alloc_context(buffer, NETWORK_BUFFER_SIZE, 0, opaque[type], read_network_stream, NULL,
	                                      seek_network_stream);
	if (!io_context[type]) {
		av_free(buffer); // not owned by anything yet
		result.error_description = "IO context allocation failed";
		result.code = DEF_ERR_OUT_OF_MEMORY;
		result.string = DEF_ERR_OUT_OF_MEMORY_STR;
		return result;
	}
	format_context[type] = avformat_alloc_context();
	if (!format_context[type]) {
		result.error_description = "format context allocation failed";
		result.code = DEF_ERR_OUT_OF_MEMORY;
		result.string = DEF_ERR_OUT_OF_MEMORY_STR;
		return result;
	}
	format_context[type]->pb = io_context[type];
	ffmpeg_result = avformat_open_input(&format_context[type], "yay", NULL, NULL);
	if (ffmpeg_result != 0) {
		result.error_description = "avformat_open_input() failed " + std::to_string(ffmpeg_result);
		goto fail;
	}
	ffmpeg_result = avformat_find_stream_info(format_context[type], NULL);
	if (ffmpeg_result < 0) { // Glasstube: the result was never checked (the test was on the context pointer)
		result.error_description = "avformat_find_stream_info() failed " + std::to_string(ffmpeg_result);
		goto fail;
	}
	if (video_audio_separate) {
		if (format_context[type]->nb_streams != 1) {
			result.error_description = "nb_streams != 1 : " + std::to_string(format_context[type]->nb_streams);
			goto fail;
		} else if (format_context[type]->streams[0]->codecpar->codec_type !=
		           (type == VIDEO ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO)) {
			result.error_description =
			    "stream type wrong : " + std::to_string(format_context[type]->streams[0]->codecpar->codec_type);
			goto fail;
		}
		stream_index[type] = 0;
	} else {
		stream_index[VIDEO] = stream_index[AUDIO] = -1;
		for (size_t i = 0; i < format_context[BOTH]->nb_streams; i++) {
			if (format_context[BOTH]->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
				stream_index[VIDEO] = i;
			}
			if (format_context[BOTH]->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
				stream_index[AUDIO] = i;
			}
		}
	}
	return result;

fail:
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
	return result;
}
#define RETURN_WITH_PREFIX_ON_ERROR(exp, prefix)                                                                       \
	do {                                                                                                               \
		if ((result = exp).code != 0) {                                                                                \
			result.error_description = prefix + result.error_description;                                              \
			return result;                                                                                             \
		}                                                                                                              \
	} while (0)
Result_with_string NetworkDecoderFFmpegIOData::init(NetworkStream *video_stream, NetworkStream *audio_stream,
                                                    NetworkDecoder *parent_decoder) {
	Result_with_string result;

	video_audio_separate = video_stream != audio_stream;
	network_stream[VIDEO] = video_stream;
	network_stream[AUDIO] = audio_stream;
	this->parent_decoder = parent_decoder;

	// init io
	if (video_audio_separate) {
		RETURN_WITH_PREFIX_ON_ERROR(init_(VIDEO, parent_decoder), "[v] ");
		RETURN_WITH_PREFIX_ON_ERROR(init_(AUDIO, parent_decoder), "[a] ");
	} else {
		RETURN_WITH_PREFIX_ON_ERROR(init_(VIDEO, parent_decoder), "[v+a] ");
	}

	if (stream_index[VIDEO] == -1) {
		audio_only = true;
	}
	if (stream_index[AUDIO] == -1) {
		result.error_description = "audio stream not found";
		result.code = -1;
		return result;
	}

	return result;
}
Result_with_string NetworkDecoderFFmpegIOData::init(NetworkStream *both_stream, NetworkDecoder *parent_decoder) {
	return init(both_stream, both_stream, parent_decoder);
}
Result_with_string NetworkDecoderFFmpegIOData::reinit() {
	deinit(false);
	return init(network_stream[VIDEO], network_stream[AUDIO], parent_decoder);
}
Result_with_string NetworkDecoderFFmpegIOData::reinit_stream(int type, int64_t seek_timestamp) {
	Result_with_string result;
	int ffmpeg_result;
	AVPacket *test_packet = NULL;

	logger.info("debug", "avformat reinit #" + std::to_string(type) + "...");
	// Glasstube: the periodic demuxer reinit used to fail playback (REINIT_FAILED -> reload) on the first hiccup and
	// could leave a freed format context behind. Retry a few times with a short backoff unless the stream is gone or
	// the read was interrupted on purpose (seek / video change).
	for (int attempt = 0;; attempt++) {
		deinit_(type, false);
		result = init_(type, parent_decoder);
		if (result.code == 0) {
			break;
		}
		NetworkStream *s = network_stream[type];
		bool give_up = attempt >= 2 || !s || s->error || s->quit_request || parent_decoder->interrupt;
		logger.warning("debug", "avformat reinit attempt " + std::to_string(attempt + 1) +
		                            " failed : " + result.error_description);
		if (give_up) {
			deinit_(type, false); // never leave a half-open context for av_read_frame()
			result.error_description = (type == VIDEO ? "[v] " : "[a] ") + result.error_description;
			return result;
		}
		usleep(300000 << attempt);
	}

	ffmpeg_result = av_seek_frame(format_context[type], stream_index[type], seek_timestamp, 0);
	if (ffmpeg_result != 0) {
		result.error_description = "av_seek_frame() failed : " + std::to_string(ffmpeg_result);
		goto ffmpeg_fail;
	}

	// the dts of the first packet read from the new format_context should be equal to seek_timestamp
	test_packet = av_packet_alloc();
	ffmpeg_result = av_read_frame(format_context[type], test_packet);
	if (ffmpeg_result != 0) {
		result.error_description = "av_read_frame() failed : " + std::to_string(ffmpeg_result);
		goto ffmpeg_fail;
	}
	if (test_packet->dts != seek_timestamp) {
		logger.warning("debug",
		               "warning : " + std::to_string(seek_timestamp) + " -> " + std::to_string(test_packet->dts));
	} else {
		logger.info("debug", "ok");
	}
	goto end;

ffmpeg_fail:
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;

end:
	av_packet_free(&test_packet);
	return result;
}
double NetworkDecoderFFmpegIOData::get_duration() {
	return (double)format_context[video_audio_separate ? AUDIO : BOTH]->duration / AV_TIME_BASE;
}

/* ********************************************************* */
/*                  NetworkDecoderFilterData                 */
/* ********************************************************* */

void NetworkDecoderFilterData::deinit() {
	avfilter_graph_free(&audio_filter_graph);
	av_frame_free(&output_frame);
	audio_filter_src = audio_filter_sink = NULL;
}
Result_with_string NetworkDecoderFilterData::init(AVCodecContext *audio_context) {
	Result_with_string result;
	int ffmpeg_result = 0;

	first_frame = true;
	initial_timestamp = -1;
	received_frame_num = 0;
	input_time_base = av_q2d(audio_context->time_base);

	volume = volume_request;
	tempo = tempo_request;
	pitch = pitch_request;
	memcpy(equalizer_values, (void *)equalizer_values_request, sizeof(equalizer_values));

	{
		av_log_set_level(AV_LOG_ERROR);
		av_log_set_callback(ffmpeg_log_callback);

		output_frame = av_frame_alloc();
		if (!output_frame) {
			result.error_description = "av_frame_alloc() failed";
			goto fail;
		}

		audio_filter_graph = avfilter_graph_alloc();
		if (!audio_filter_graph) {
			result.error_description = "avfilter_graph_alloc() failed ";
			goto fail;
		}
		const AVFilter *abuffer = avfilter_get_by_name("abuffer");
		const AVFilter *atempo = avfilter_get_by_name("atempo");
		const AVFilter *asetrate = avfilter_get_by_name("asetrate");
		const AVFilter *asuperequalizer = avfilter_get_by_name("superequalizer");
		const AVFilter *aecho = avfilter_get_by_name("aecho");
		const AVFilter *volume_filter = avfilter_get_by_name("volume");
		const AVFilter *aformat = avfilter_get_by_name("aformat");
		const AVFilter *abuffersink = avfilter_get_by_name("abuffersink");

#define ERROR_IF_NULL(val)                                                                                             \
	if (!val) {                                                                                                        \
		result.error_description = "filter " + std::string(#val) + " not found";                                       \
		goto fail;                                                                                                     \
	}
		ERROR_IF_NULL(abuffer);
		ERROR_IF_NULL(atempo);
		ERROR_IF_NULL(asetrate);
		ERROR_IF_NULL(asuperequalizer);
		ERROR_IF_NULL(aecho);
		ERROR_IF_NULL(volume_filter);
		ERROR_IF_NULL(aformat);
		ERROR_IF_NULL(abuffersink);

		std::vector<AVFilterContext *> filter_sequence;
		char option_buffer[256] = {0};
		// abuffer (source)
		snprintf(option_buffer, 256, "time_base=%d/%d:sample_rate=%d:sample_fmt=%s:channel_layout=0x%" PRIx64,
		         audio_context->time_base.num, audio_context->time_base.den, audio_context->sample_rate,
		         av_get_sample_fmt_name(audio_context->sample_fmt), audio_context->channel_layout);
		ffmpeg_result =
		    avfilter_graph_create_filter(&audio_filter_src, abuffer, NULL, option_buffer, NULL, audio_filter_graph);
		if (ffmpeg_result < 0) {
			result.error_description = "abuffer creation failed";
			goto fail;
		}
		filter_sequence.push_back(audio_filter_src);
		double atempo_value = tempo;
		// asetrate (simultaneous tempo/pitch shift)
		if (std::abs(1.0 - pitch) >= 0.01) {
			atempo_value /= pitch;
			AVFilterContext *audio_pitch_filter;
			snprintf(option_buffer, 256, "sample_rate=%f", audio_context->sample_rate * pitch);
			ffmpeg_result = avfilter_graph_create_filter(&audio_pitch_filter, asetrate, NULL, option_buffer, NULL,
			                                             audio_filter_graph);
			if (ffmpeg_result < 0) {
				result.error_description = "asetrate creation failed";
				goto fail;
			}
			filter_sequence.push_back(audio_pitch_filter);
		}

		// atempo (tempo filter)
		// atempo does not support a tempo lower than 0.5, so chain multiple atempo filters in that case
		while (std::abs(1.0 - atempo_value) >= 0.01) {
			double cur_tempo = std::max(0.5, atempo_value);
			atempo_value /= cur_tempo;
			AVFilterContext *audio_tempo_filter;
			snprintf(option_buffer, 256, "tempo=%f", cur_tempo);
			ffmpeg_result = avfilter_graph_create_filter(&audio_tempo_filter, atempo, NULL, option_buffer, NULL,
			                                             audio_filter_graph);
			if (ffmpeg_result < 0) {
				result.error_description = "atempo creation failed";
				goto fail;
			}
			filter_sequence.push_back(audio_tempo_filter);
		}
		// aecho (echo filter)
		/*
		snprintf(option_buffer, 256, "");
		Util_log_save("decoder", std::string("aecho : ") + option_buffer);
		ffmpeg_result = avfilter_graph_create_filter(&audio_echo_filter, aecho, NULL, option_buffer, NULL,
		audio_filter_graph); if (ffmpeg_result < 0) { result.error_description = "aecho creation failed"; goto fail;
		}*/

		// volume
		if (std::abs(1.0 - volume) >= 0.01) {
			AVFilterContext *audio_volume_filter;
			snprintf(option_buffer, 256, "volume=%f", volume);
			ffmpeg_result = avfilter_graph_create_filter(&audio_volume_filter, volume_filter, NULL, option_buffer, NULL,
			                                             audio_filter_graph);
			if (ffmpeg_result < 0) {
				result.error_description = "volume creation failed";
				goto fail;
			}
			filter_sequence.push_back(audio_volume_filter);
		}
		// superequalizer
		bool use_equalizer = false;
		for (int i = 0; i < 18; i++) {
			if (std::abs(1.0 - equalizer_values[i]) >= 0.01) {
				use_equalizer = true;
			}
		}
		if (use_equalizer) {
			AVFilterContext *superequalizer_filter;
			char *head = option_buffer;
			for (int i = 0; i < 18; i++) {
				if (i) {
					if (head < option_buffer + 256 - 1) {
						*head++ = ':';
					}
				}
				size_t remaining = option_buffer + 256 - head;
				int n = snprintf(head, remaining, "%db=%.3f", i + 1, equalizer_values[i]);
				// If error or output truncated, stop writing
				if (n < 0 || (size_t)n >= remaining) {
					// Make sure buffer is null terminated
					if (option_buffer[255] != '\0') {
						option_buffer[255] = '\0';
					}
					break;
				}
				head += n;
			}
			ffmpeg_result = avfilter_graph_create_filter(&superequalizer_filter, asuperequalizer, NULL, option_buffer,
			                                             NULL, audio_filter_graph);
			if (ffmpeg_result < 0) {
				result.error_description = "asuperequalizer creation failed";
				goto fail;
			}
			filter_sequence.push_back(superequalizer_filter);
		}

		// aformat
		AVFilterContext *audio_format_filter;
		// Glasstube: output at the decoder's own rate and layout. swr_context and NDSP are configured from the
		// decoder (sample_rate / channels); the old fixed 44100 Hz stereo made 48 kHz streams play ~8.8% fast and
		// fed mono streams as stereo.
		output_sample_rate = audio_context->sample_rate > 0 ? audio_context->sample_rate : 44100;
		uint64_t out_layout = av_get_default_channel_layout(audio_context->channels > 0 ? audio_context->channels : 2);
		snprintf(option_buffer, 256, "sample_fmts=%s:sample_rates=%d:channel_layouts=0x%" PRIx64,
		         av_get_sample_fmt_name(audio_context->sample_fmt), output_sample_rate, out_layout);
		ffmpeg_result =
		    avfilter_graph_create_filter(&audio_format_filter, aformat, NULL, option_buffer, NULL, audio_filter_graph);
		if (ffmpeg_result < 0) {
			result.error_description = "aformat creation failed";
			goto fail;
		}
		filter_sequence.push_back(audio_format_filter);
		// abuffersink (sink)
		ffmpeg_result =
		    avfilter_graph_create_filter(&audio_filter_sink, abuffersink, NULL, NULL, NULL, audio_filter_graph);
		if (ffmpeg_result < 0) {
			result.error_description = "abuffersink creation failed";
			goto fail;
		}
		filter_sequence.push_back(audio_filter_sink);

		// linking & configuring
		for (size_t i = 0; i + 1 < filter_sequence.size() && ffmpeg_result >= 0; i++) {
			ffmpeg_result = avfilter_link(filter_sequence[i], 0, filter_sequence[i + 1], 0);
		}
		if (ffmpeg_result < 0) {
			result.error_description = "filter graph linking failed";
			goto fail;
		}
		ffmpeg_result = avfilter_graph_config(audio_filter_graph, NULL);
		if (ffmpeg_result < 0) {
			result.error_description = "avfilter_graph_config() failed : " + std::to_string(ffmpeg_result);
			goto fail;
		}
	}
	return result;

fail:
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
	return result;
}
Result_with_string NetworkDecoderFilterData::push_audio_frame(AVFrame *input) {
	Result_with_string result;
	if (!audio_filter_src) {
		result.code = DEF_ERR_OTHER;
		result.string = DEF_ERR_OTHER_STR;
		result.error_description = "audio filter not initialised";
		return result;
	}
	if (first_frame) {
		first_frame = false, initial_timestamp = input->pts * input_time_base;
	}
	int ffmpeg_result = av_buffersrc_write_frame(audio_filter_src, input);
	if (ffmpeg_result < 0) {
		result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
		result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
		result.error_description = "av_buffersrc_write_frame() failed : " + std::to_string(ffmpeg_result);
	}
	return result;
}
// Glasstube: one filtered frame into output_frame; DEF_ERR_NEED_MORE_INPUT when the graph has nothing (more) to give.
// atempo can emit zero or several frames per input frame, so callers loop until NEED_MORE_INPUT.
Result_with_string NetworkDecoderFilterData::pull_audio_frame(double *out_pts) {
	Result_with_string result;
	av_frame_unref(output_frame);
	int ffmpeg_result = av_buffersink_get_frame(audio_filter_sink, output_frame);
	if (ffmpeg_result == AVERROR(EAGAIN) || ffmpeg_result == AVERROR_EOF) {
		result.code = DEF_ERR_NEED_MORE_INPUT;
		return result;
	}
	if (ffmpeg_result < 0) {
		result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
		result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
		result.error_description = "av_buffersink_get_frame() failed : " + std::to_string(ffmpeg_result);
		return result;
	}
	*out_pts = initial_timestamp + (double)received_frame_num / output_sample_rate * tempo;
	received_frame_num += output_frame->nb_samples;
	return result;
}
Result_with_string NetworkDecoderFilterData::process_audio_frame(AVFrame *input, double *out_pts) {
	Result_with_string result = push_audio_frame(input);
	if (result.code != 0) {
		return result;
	}
	return pull_audio_frame(out_pts);
}

/* ********************************************************* */
/*                       NetworkDecoder                      */
/* ********************************************************* */

void NetworkDecoder::deinit() {
	ready = false;
	// ensure the UI thread will see ready == false after locking the mutex durning deiniting
	critical_op_lock.lock();
	critical_op_lock.unlock();

	for (int type = 0; type < 2; type++) {
		for (auto i : packet_buffer[type]) {
			av_packet_free(&i);
		}
		packet_buffer[type].clear();
	}
	// for HW decoder
	for (auto i : video_mvd_tmp_frames.deinit()) {
		free(i);
	}
	linearFree_concurrent(mvd_frame);
	mvd_frame = NULL;
	buffered_pts_list.clear();
	// for SW decoder
	for (auto i : video_tmp_frames.deinit()) {
		av_frame_free(&i);
	}
	free(sw_video_output_tmp);
	sw_video_output_tmp = NULL;

	// its members should be freed by NetworkMultipleDecoder, not here
	// just to prevent use-after-free, we set the pointer to NULL
	io = NULL;

	// deinit decoder
	for (int type = 0; type < 2; type++) {
		avcodec_free_context(&decoder_context[type]);
	}
	swr_free(&swr_context);
}

Result_with_string NetworkDecoder::init_output_buffer(bool is_mvd) {
	Result_with_string result;
	int width, height;

	// init output buffer
	width = decoder_context[VIDEO]->width;
	height = decoder_context[VIDEO]->height;
	if (width % 16) {
		width += 16 - width % 16;
	}
	if (height % 16) {
		height += 16 - height % 16;
	}
	const size_t MAX_RAW_BUFFER_SIZE = var_is_new3ds ? NEW_MAX_RAW_BUFFER_SIZE : OLD_MAX_RAW_BUFFER_SIZE;
	if (is_mvd) {
		int buffer_size = MAX_RAW_BUFFER_SIZE / (width * height * 2);
		if (buffer_size <= 10) {
			logger.warning("decoder", "mvd buffer size too low:" + std::to_string(buffer_size));
		}

		std::vector<u8 *> init(buffer_size);
		for (auto &i : init) {
			i = (u8 *)malloc(width * height * 2);
			if (!i) {
				result.error_description = "malloc() failed while preallocating ";
				goto fail;
			}
		}
		video_mvd_tmp_frames.init(init);

		mvd_frame = (u8 *)linearAlloc_concurrent(width * height * 2);
		if (!mvd_frame) {
			result.error_description = "malloc() failed while preallocating ";
			goto fail;
		}
	} else {
		int buffer_size = MAX_RAW_BUFFER_SIZE / (width * height * 1.5);
		if (buffer_size <= 10) {
			logger.warning("decoder", "buffer size too low:" + std::to_string(buffer_size));
		}

		std::vector<AVFrame *> init(buffer_size);
		for (auto &i : init) {
			i = av_frame_alloc();
			if (!i) {
				result.error_description = "av_frame_alloc() failed while preallocating ";
				goto fail;
			}
		}
		video_tmp_frames.init(init);

		sw_video_output_tmp = (u8 *)malloc(width * height * 1.5);
		if (!sw_video_output_tmp) {
			result.error_description = "malloc() failed while preallocating ";
			goto fail;
		}
	}

	return result;
fail:
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
	return result;
}
Result_with_string NetworkDecoder::init_decoder(int type) {
	Result_with_string result;
	int ffmpeg_result;

	// initialize decoder
	codec[type] = avcodec_find_decoder(get_stream(type)->codecpar->codec_id);
	if (!codec[type]) {
		result.error_description = "avcodec_find_decoder() failed";
		goto fail;
	}

	decoder_context[type] = avcodec_alloc_context3(codec[type]);
	if (!decoder_context[type]) {
		result.error_description = "avcodec_alloc_context3() failed";
		goto fail;
	}

	ffmpeg_result = avcodec_parameters_to_context(decoder_context[type], get_stream(type)->codecpar);
	if (ffmpeg_result != 0) {
		result.error_description = "avcodec_parameters_to_context() failed " + std::to_string(ffmpeg_result);
		goto fail;
	}

	if ((is_av_separate() ? (type == VIDEO) : (type == BOTH))) {
		decoder_context[type]->lowres = 0;
		decoder_context[type]->flags = AV_CODEC_FLAG_OUTPUT_CORRUPT;

		if (!var_is_new3ds) {
			decoder_context[type]->skip_frame = AVDISCARD_NONREF;
			decoder_context[type]->skip_loop_filter = AVDISCARD_ALL;
		}

		if (codec[type]->capabilities & AV_CODEC_CAP_FRAME_THREADS) {
			decoder_context[type]->thread_type = FF_THREAD_FRAME;
		} else if (codec[type]->capabilities & AV_CODEC_CAP_SLICE_THREADS) {
			decoder_context[type]->thread_type = FF_THREAD_SLICE;
		} else {
			decoder_context[type]->thread_type = 0;
		}

		if (decoder_context[type]->thread_type == FF_THREAD_FRAME) {
			Util_fake_pthread_set_enabled_core(frame_cores_enabled);
			decoder_context[type]->thread_count =
			    std::accumulate(std::begin(frame_cores_enabled), std::end(frame_cores_enabled), 0);
		} else if (decoder_context[type]->thread_type == FF_THREAD_SLICE) {
			Util_fake_pthread_set_enabled_core(slice_cores_enabled);
			decoder_context[type]->thread_count =
			    std::accumulate(std::begin(slice_cores_enabled), std::end(slice_cores_enabled), 0);
		} else {
			decoder_context[type]->thread_count = 1;
		}
	}
	ffmpeg_result = avcodec_open2(decoder_context[type], codec[type], NULL);
	if (ffmpeg_result != 0) {
		result.error_description = "avcodec_open2() failed " + std::to_string(ffmpeg_result);
		goto fail;
	}

	if (type == AUDIO) {
		swr_context = swr_alloc();
		if (!swr_context) {
			result.error_description = "swr_alloc() failed ";
			goto fail;
		}
		if (!swr_alloc_set_opts(swr_context, av_get_default_channel_layout(decoder_context[AUDIO]->channels),
		                        AV_SAMPLE_FMT_S16, decoder_context[AUDIO]->sample_rate,
		                        av_get_default_channel_layout(decoder_context[AUDIO]->channels),
		                        decoder_context[AUDIO]->sample_fmt, decoder_context[AUDIO]->sample_rate, 0, NULL)) {
			result.error_description = "swr_alloc_set_opts() failed ";
			goto fail;
		}

		ffmpeg_result = swr_init(swr_context);
		if (ffmpeg_result != 0) {
			result.error_description = "swr_init() failed " + std::to_string(ffmpeg_result);
			goto fail;
		}
	}
	return result;

fail:
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
	return result;
}

Result_with_string NetworkDecoder::init(bool request_hw_decoder) {
	Result_with_string result;

	hw_decoder_enabled = request_hw_decoder;
	interrupt = false;
	last_read_result[0] = last_read_result[1] = 0;
	last_reinit_failed[0] = last_reinit_failed[1] = false;
	clear_last_failure();

	// init decoder
	if (!is_audio_only()) {
		RETURN_WITH_PREFIX_ON_ERROR(init_decoder(VIDEO), "[v] ");
	}
	RETURN_WITH_PREFIX_ON_ERROR(init_decoder(AUDIO), "[a] ");

	// init buffers based on decoder info
	if (!is_audio_only()) {
		result = init_output_buffer(request_hw_decoder);
		if (result.code != 0) {
			result.error_description = "[out buf] " + result.error_description;
			return result;
		}
	}

	mvd_first = true;
	ready = true;
	return result;
}
void NetworkDecoder::clear_buffer() {
	for (int type = 0; type < 2; type++) {
		for (auto i : packet_buffer[type]) {
			av_packet_free(&i);
		}
		packet_buffer[type].clear();
	}
	video_mvd_tmp_frames.clear();
	video_tmp_frames.clear();
	buffered_pts_list.clear();
}

NetworkDecoder::VideoFormatInfo NetworkDecoder::get_video_info() {
	VideoFormatInfo res;
	if (is_audio_only()) {
		res.width = res.height = res.framerate = res.duration = 0;
		res.format_name = "N/A";
	} else {
		res.width = decoder_context[VIDEO]->width;
		res.height = decoder_context[VIDEO]->height;
		res.framerate = av_q2d(get_stream(VIDEO)->avg_frame_rate);
		res.format_name = codec[VIDEO]->long_name;
		res.duration = (double)io->format_context[is_av_separate() ? VIDEO : BOTH]->duration / AV_TIME_BASE;
	}
	return res;
}
NetworkDecoder::AudioFormatInfo NetworkDecoder::get_audio_info() {
	AudioFormatInfo res;
	res.bitrate = decoder_context[AUDIO]->bit_rate;
	res.sample_rate = decoder_context[AUDIO]->sample_rate;
	res.ch = decoder_context[AUDIO]->channels;
	res.format_name = codec[AUDIO]->long_name;
	res.duration = (double)io->format_context[is_av_separate() ? AUDIO : BOTH]->duration / AV_TIME_BASE;
	return res;
}
std::vector<std::pair<double, std::vector<double>>> NetworkDecoder::get_buffering_progress_bars(int bar_len) {
	std::vector<std::pair<double, std::vector<double>>> res;
	critical_op_lock.lock();
	if (ready) {
		if (is_av_separate()) {
			if (io->network_stream[VIDEO] && !io->network_stream[VIDEO]->quit_request) {
				res.push_back({(double)io->network_stream[VIDEO]->read_head / io->network_stream[VIDEO]->len,
				               io->network_stream[VIDEO]->get_buffering_progress_bar(bar_len)});
			} else {
				res.push_back({0, {}});
			}
			if (io->network_stream[AUDIO] && !io->network_stream[AUDIO]->quit_request) {
				res.push_back({(double)io->network_stream[AUDIO]->read_head / io->network_stream[AUDIO]->len,
				               io->network_stream[AUDIO]->get_buffering_progress_bar(bar_len)});
			} else {
				res.push_back({0, {}});
			}
		} else {
			if (io->network_stream[BOTH] && !io->network_stream[BOTH]->quit_request) {
				res.push_back({(double)io->network_stream[BOTH]->read_head / io->network_stream[BOTH]->len,
				               io->network_stream[BOTH]->get_buffering_progress_bar(bar_len)});
			} else {
				res.push_back({0, {}});
			}
		}
	}
	critical_op_lock.unlock();
	return res;
}

Result_with_string NetworkDecoder::read_packet(int type) {
	Result_with_string result;
	int ffmpeg_result;

	AVPacket *tmp_packet = av_packet_alloc();
	if (!tmp_packet) {
		result.code = DEF_ERR_OUT_OF_MEMORY;
		result.string = DEF_ERR_OUT_OF_MEMORY_STR;
		result.error_description = "av_packet_alloc() failed";
		return result;
	}

	if (!io->format_context[type]) { // a failed reinit left no demuxer: report it instead of crashing in FFmpeg
		av_packet_free(&tmp_packet);
		last_read_result[type] = AVERROR_EXTERNAL;
		last_reinit_failed[type] = true;
		result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
		result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
		result.error_description = "no format context";
		return result;
	}
	ffmpeg_result = av_read_frame(io->format_context[type], tmp_packet);
	last_read_result[type] = ffmpeg_result;
	last_reinit_failed[type] = false;
	if (ffmpeg_result != 0) {
		result.error_description = "av_read_frame() failed";
		goto ffmpeg_fail;
	}
	my_assert(tmp_packet->buf);

	if (--io->packets_until_next_reinit <= 0) {
		for (int i = 0; i < 2; i++) {
			avformat_reinit_request[i] = true;
		}
		io->packets_until_next_reinit = DECODER_REINIT_INTERVAL_PACKETS;
	}
	if (is_av_separate() && avformat_reinit_request[type] && tmp_packet->flags & AV_PKT_FLAG_KEY) {
		result = io->reinit_stream(type, tmp_packet->dts);
		avformat_reinit_request[type] = false;
	}
	if (!is_av_separate() && avformat_reinit_request[VIDEO] && tmp_packet->stream_index == io->stream_index[VIDEO] &&
	    tmp_packet->flags & AV_PKT_FLAG_KEY) {
		result = io->reinit_stream(VIDEO, tmp_packet->dts);
		avformat_reinit_request[VIDEO] = avformat_reinit_request[AUDIO] = false;
	}
	if (result.code != 0) {
		goto reinit_fail;
	}
	{
		int packet_type =
		    is_av_separate() ? type : (tmp_packet->stream_index == io->stream_index[VIDEO] ? VIDEO : AUDIO);
		packet_buffer[packet_type].push_back(tmp_packet);
		return result;
	}

ffmpeg_fail:
	av_packet_free(&tmp_packet);
	result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
	result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
	return result;
reinit_fail:
	av_packet_free(&tmp_packet); // was leaked
	last_reinit_failed[type] = true;
	logger.error("debug", "avformat reinit fail : " + result.error_description);
	return result;
}
NetworkDecoder::PacketType NetworkDecoder::next_decode_type() {
	if (is_av_separate()) {
		for (int type = 0; type < 2; type++) {
			if (!packet_buffer[type].size()) {
				read_packet(type);
			}
		}
	} else {
		while ((!is_audio_only() && !packet_buffer[VIDEO].size()) || !packet_buffer[AUDIO].size()) {
			Result_with_string result = read_packet(BOTH);
			if (result.code != 0) {
				break;
			}
		}
	}

	// The decision itself lives in playback_diag::decide_next_packet() so that it can be
	// exercised by the host tests (tests/host). Here we only snapshot the live state.
	playback_diag::DecisionInput in;
	in.av_separate = is_av_separate();
	in.audio_only = is_audio_only();
	in.interrupt = interrupt;
	in.packets_video = !packet_buffer[VIDEO].empty();
	in.packets_audio = !packet_buffer[AUDIO].empty();
	in.decoded_video_pending = !(video_tmp_frames.empty() && video_mvd_tmp_frames.empty());
	for (int type = 0; type < 2; type++) {
		in.read_result[type] = last_read_result[type];
		in.reinit_failed[type] = last_reinit_failed[type];
		NetworkStream *stream = io->network_stream[type];
		if (stream) {
			playback_diag::StreamState &o = in.stream[type];
			o.present = true;
			o.ready = stream->ready;
			o.error = stream->error;
			o.quit = stream->quit_request;
			o.read_head = stream->read_head;
			o.len = stream->len;
			stream->evidence.snapshot(&o); // consistent copy under the stream's evidence lock
		}
	}
	if (in.packets_video && in.packets_audio) {
		in.video_dts = packet_buffer[VIDEO][0]->dts * av_q2d(get_stream(VIDEO)->time_base);
		in.audio_dts = packet_buffer[AUDIO][0]->dts * av_q2d(get_stream(AUDIO)->time_base);
	}

	playback_diag::FailureRecord record;
	switch (playback_diag::decide_next_packet(in, &record)) {
	case playback_diag::Decision::VIDEO:
		return PacketType::VIDEO;
	case playback_diag::Decision::AUDIO:
		return PacketType::AUDIO;
	case playback_diag::Decision::END_OF_STREAM:
		return PacketType::EoF;
	case playback_diag::Decision::INTERRUPTED:
		return PacketType::INTERRUPTED;
	case playback_diag::Decision::ERROR:
		last_failure = record; // captured before any teardown
		return PacketType::ERROR;
	case playback_diag::Decision::NONE:
		break;
	}
	return PacketType::None;
}
Result_with_string NetworkDecoder::mvd_decode(int *width, int *height) {
	Result_with_string result;

	*width = decoder_context[VIDEO]->width;
	*height = decoder_context[VIDEO]->height;
	if (*width % 16 != 0) {
		*width += 16 - *width % 16;
	}
	if (*height % 16 != 0) {
		*height += 16 - *height % 16;
	}

	MVDSTD_Config config;
	mvdstdGenerateDefaultConfig(&config, *width, *height, *width, *height, NULL, NULL, NULL);

	int offset = 0;
	int source_offset = 0;

	AVPacket *packet_read = packet_buffer[VIDEO][0];
	if (!packet_read->data || packet_read->size <= 0) {
		av_packet_free(&packet_read);
		packet_buffer[VIDEO].pop_front();
		while (!packet_buffer[VIDEO].size() && read_packet(is_av_separate() ? VIDEO : BOTH).code == 0)
			;
		result.code = DEF_ERR_NEED_MORE_INPUT;
		return result;
	}

	// Validate H.264 AVCC extradata (SPS/PPS) lengths before allocating mvd_packet so mvd_first never overflows it.
	int sps_len = 0, pps_len = 0, pps_off = 0;
	bool has_sps = false, has_pps = false;
	if (mvd_first && decoder_context[VIDEO]->extradata && decoder_context[VIDEO]->extradata_size >= 8) {
		const u8 *extra = decoder_context[VIDEO]->extradata;
		int extra_size = decoder_context[VIDEO]->extradata_size;
		sps_len = extra[7];
		if (sps_len > 0 && 8 + sps_len <= extra_size) {
			has_sps = true;
			if (11 + sps_len <= extra_size) {
				pps_len = extra[10 + sps_len];
				pps_off = 11 + sps_len;
				if (pps_len > 0 && pps_off + pps_len <= extra_size) {
					has_pps = true;
				}
			}
		}
	}
	size_t mvd_buf_size = (size_t)packet_read->size;
	if (has_sps && (size_t)(3 + sps_len) > mvd_buf_size) {
		mvd_buf_size = (size_t)(3 + sps_len);
	}
	if (has_pps && (size_t)(3 + pps_len) > mvd_buf_size) {
		mvd_buf_size = (size_t)(3 + pps_len);
	}

	u8 *mvd_packet = (u8 *)linearAlloc_concurrent(mvd_buf_size);
	if (!mvd_packet) { // Glasstube: was used without a check
		result.code = DEF_ERR_OUT_OF_LINEAR_MEMORY;
		result.string = DEF_ERR_OUT_OF_LINEAR_MEMORY_STR;
		result.error_description = "mvd packet buffer";
		return result;
	}
	if (mvd_first) {
		// set extra data
		const u8 *extra = decoder_context[VIDEO]->extradata;
		if (has_sps) {
			offset = 0;
			memset(mvd_packet, 0x0, 0x2);
			offset += 2;
			memset(mvd_packet + offset, 0x1, 0x1);
			offset += 1;
			memcpy(mvd_packet + offset, extra + 8, sps_len);
			offset += sps_len;

			result.code = mvdstdProcessVideoFrame(mvd_packet, offset, 0, NULL);
			if (!MVD_CHECKNALUPROC_SUCCESS(result.code)) {
				logger.caution("mvd", "0 : mvdstdProcessVideoFrame() : " + std::to_string(result.code));
			}
		}
		if (has_pps) {
			offset = 0;
			memset(mvd_packet, 0x0, 0x2);
			offset += 2;
			memset(mvd_packet + offset, 0x1, 0x1);
			offset += 1;
			memcpy(mvd_packet + offset, extra + pps_off, pps_len);
			offset += pps_len;

			result.code = mvdstdProcessVideoFrame(mvd_packet, offset, 0, NULL);
			if (!MVD_CHECKNALUPROC_SUCCESS(result.code)) {
				logger.caution("mvd", "1 : mvdstdProcessVideoFrame() : " + std::to_string(result.code));
			}
		}
	}

	offset = 0;
	source_offset = 0;

	while (source_offset + 4 < packet_read->size) {
		// get nal size
		int size;
		memcpy(&size, packet_read->data + source_offset, 4); // may be unaligned
		size = __builtin_bswap32(size);
		source_offset += 4;
		if (size < 0 || size > packet_read->size - source_offset) { // Glasstube: corrupt length, drop the rest
			logger.caution("mvd", "bad nal size " + std::to_string(size));
			break;
		}
		if (size == 0) {
			continue;
		}

		// set nal prefix 0x0 0x0 0x1
		memset(mvd_packet + offset, 0x0, 0x2);
		offset += 2;
		memset(mvd_packet + offset, 0x1, 0x1);
		offset += 1;

		// copy raw nal data
		memcpy(mvd_packet + offset, (packet_read->data + source_offset), size);
		offset += size;
		source_offset += size;
	}

	config.physaddr_outdata0 = osConvertVirtToPhys(mvd_frame);

	if (offset > 0) {
		result.code = mvdstdProcessVideoFrame(mvd_packet, offset, 0, NULL);

		if (mvd_first) {
			// Do I need to send same nal data at first frame?
			result.code = mvdstdProcessVideoFrame(mvd_packet, offset, 0, NULL);
			if (!MVD_CHECKNALUPROC_SUCCESS(result.code)) {
				logger.caution("mvd", "1 : mvdstdProcessVideoFrame() : " + std::to_string(result.code));
			}
		}

		if (MVD_CHECKNALUPROC_SUCCESS(result.code)) {
			double cur_pos;
			double time_base = av_q2d(get_stream(VIDEO)->time_base);
			if (packet_read->pts != AV_NOPTS_VALUE) {
				cur_pos = packet_read->pts * time_base;
			} else {
				cur_pos = packet_read->dts * time_base;
			}

			buffered_pts_list_lock.lock();
			buffered_pts_list.insert(cur_pos + timestamp_offset);
			buffered_pts_list_lock.unlock();
		}
		if (result.code == MVD_STATUS_FRAMEREADY) {
			result.code = 0;
			mvdstdRenderVideoFrame(&config, true);

			if (!mvd_first) { // when changing video, it somehow outputs a frame of previous video, so ignore the first one
				memcpy_asm(video_mvd_tmp_frames.get_next_pushed(), mvd_frame, (*width * *height * 2) / 32 * 32);
				video_mvd_tmp_frames.push();
			}
		} else {
			logger.caution("", "mvdstdProcessVideoFrame()...", result.code);
		}
	} else {
		result.code = DEF_ERR_NEED_MORE_INPUT;
	}

	mvd_first = false;
	linearFree_concurrent(mvd_packet);
	mvd_packet = NULL;
	av_packet_free(&packet_read);
	packet_buffer[VIDEO].pop_front();
	// refill the packet buffer
	while (!packet_buffer[VIDEO].size() && read_packet(is_av_separate() ? VIDEO : BOTH).code == 0)
		;

	return result;
}
Result_with_string NetworkDecoder::decode_video(int *width, int *height, bool *key_frame) {
	Result_with_string result;
	int ffmpeg_result = 0;

	if (packet_buffer[VIDEO].empty()) {
		result.code = DEF_ERR_NEED_MORE_INPUT;
		return result;
	}

	AVPacket *packet_read = packet_buffer[VIDEO][0];
	*key_frame = (packet_read->flags & AV_PKT_FLAG_KEY);

	if (hw_decoder_enabled) {
		if (video_mvd_tmp_frames.full()) {
			result.code = DEF_ERR_NEED_MORE_OUTPUT;
			return result;
		}
		auto tmp = mvd_decode(width, height);
		return tmp;
	}

	if (video_tmp_frames.full()) {
		result.code = DEF_ERR_NEED_MORE_OUTPUT;
		return result;
	}

	*width = 0;
	*height = 0;

	AVFrame *cur_frame = video_tmp_frames.get_next_pushed();

	// Glasstube: EAGAIN from send means the decoder has a frame to hand out first; take it and send this packet again
	// on the next call instead of dropping it (a dropped packet corrupts every frame until the next keyframe)
	bool packet_consumed = true;
	ffmpeg_result = avcodec_send_packet(decoder_context[VIDEO], packet_read);
	if (ffmpeg_result == AVERROR(EAGAIN)) {
		packet_consumed = false;
		ffmpeg_result = 0;
	}
	if (ffmpeg_result == 0) {
		ffmpeg_result = avcodec_receive_frame(decoder_context[VIDEO], cur_frame);
		if (!packet_consumed && ffmpeg_result != 0) {
			packet_consumed = true; // nothing to receive either: do not loop on this packet forever
		}
		if (ffmpeg_result == 0) {
			*width = cur_frame->width;
			*height = cur_frame->height;

			double time_base = av_q2d(get_stream(VIDEO)->time_base);
			double cur_pos;
			if (cur_frame->pts != AV_NOPTS_VALUE) {
				cur_pos = cur_frame->pts * time_base;
			} else {
				cur_pos = cur_frame->pkt_dts * time_base;
			}
			cur_pos += timestamp_offset;

			buffered_pts_list_lock.lock();
			buffered_pts_list.insert(cur_pos);
			buffered_pts_list_lock.unlock();

			video_tmp_frames.push();
		} else if (ffmpeg_result == AVERROR(EAGAIN)) {
			result.code = DEF_ERR_NEED_MORE_INPUT;
		} else {
			result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
			result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
			result.error_description = "avcodec_receive_frame() failed " + std::to_string(ffmpeg_result);
		}
	} else if (ffmpeg_result == AVERROR_INVALIDDATA) {
		logger.caution("dec", "video packet skipped (invalid data)");
		result.code = DEF_ERR_NEED_MORE_INPUT;
	} else {
		result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
		result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
		result.error_description = "avcodec_send_packet() failed " + std::to_string(ffmpeg_result);
	}

	if (packet_consumed) {
		av_packet_free(&packet_read);
		packet_buffer[VIDEO].pop_front();
		// refill the packet buffer
		while (!packet_buffer[VIDEO].size() && read_packet(is_av_separate() ? VIDEO : BOTH).code == 0)
			;
	}

	return result;
}
Result_with_string NetworkDecoder::decode_audio(int *size, u8 **data, double *cur_pos) {
	double ts_offset = 0;
	AVPacket *packet = take_audio_packet(&ts_offset);
	if (!packet) {
		Result_with_string result;
		*size = 0;
		result.code = DEF_ERR_NEED_MORE_INPUT;
		return result;
	}
	return decode_audio_packet(packet, ts_offset, size, data, cur_pos);
}

// Glasstube: the demux half of decode_audio(), run on the decode thread; the packet is decoded by
// decode_audio_packet() (the player's audio worker), which may run on another core
AVPacket *NetworkDecoder::take_audio_packet(double *ts_offset) {
	if (packet_buffer[AUDIO].empty()) {
		return NULL;
	}
	if (ts_offset) {
		*ts_offset = timestamp_offset;
	}
	AVPacket *packet = packet_buffer[AUDIO][0];
	packet_buffer[AUDIO].pop_front();
	while (!packet_buffer[AUDIO].size() && read_packet(is_av_separate() ? AUDIO : BOTH).code == 0)
		;
	return packet;
}

// Glasstube: follows the FFmpeg send/receive contract fully. Every frame the codec has is received, every frame the
// filter graph (atempo / EQ) emits is pulled and the converted PCM of all of them is returned as one buffer. Before,
// one frame was taken per packet: EAGAIN was logged as an FFmpeg error and extra filter output piled up in the sink.
// Returns DEF_ERR_NEED_MORE_INPUT (not an error) when the packet produced no audio yet; a corrupt packet is skipped.
Result_with_string NetworkDecoder::decode_audio_packet(AVPacket *packet_read, double ts_offset, int *size, u8 **data,
                                                       double *cur_pos) {
	Result_with_string result;
	*size = 0;
	const int channels = decoder_context[AUDIO]->channels > 0 ? decoder_context[AUDIO]->channels : 2;
	u8 *out = NULL;
	size_t out_len = 0, out_cap = 0;
	bool have_pts = false;
	double first_pts = 0;

	auto fail = [&](Result_with_string r) {
		result = r;
		free(out);
		out = NULL;
		out_len = 0;
	};
	auto ffmpeg_fail = [&](const std::string &what, int code) {
		Result_with_string r;
		r.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
		r.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
		r.error_description = what + " " + std::to_string(code);
		fail(r);
	};
	// pulls every frame the filter graph currently has and appends its PCM; false on a hard error
	auto pull_filtered = [&]() -> bool {
		while (true) {
			double pts = 0;
			Result_with_string r = filter.pull_audio_frame(&pts);
			if (r.code == DEF_ERR_NEED_MORE_INPUT) {
				return true;
			}
			if (r.code != 0) {
				fail(r);
				return false;
			}
			AVFrame *f = filter.output_frame;
			if (f->nb_samples <= 0) {
				continue;
			}
			size_t need = out_len + (size_t)f->nb_samples * 2 * channels;
			if (need > out_cap) {
				size_t cap = std::max(need, out_cap * 2);
				u8 *grown = (u8 *)realloc(out, cap);
				if (!grown) {
					Result_with_string m;
					m.code = DEF_ERR_OUT_OF_MEMORY;
					m.string = DEF_ERR_OUT_OF_MEMORY_STR;
					m.error_description = "audio output buffer";
					fail(m);
					return false;
				}
				out = grown, out_cap = cap;
			}
			u8 *dst = out + out_len;
			int converted = swr_convert(swr_context, &dst, f->nb_samples, (const u8 **)f->data, f->nb_samples);
			if (converted < 0) {
				ffmpeg_fail("swr_convert() failed", converted);
				return false;
			}
			if (!have_pts) {
				have_pts = true, first_pts = pts;
			}
			out_len += (size_t)converted * 2 * channels;
		}
	};
	// receives every decoded frame and runs it through the filter; false on a hard error
	auto drain_decoder = [&](AVFrame *frame) -> bool {
		while (true) {
			int r = avcodec_receive_frame(decoder_context[AUDIO], frame);
			if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) {
				return true;
			}
			if (r < 0) {
				ffmpeg_fail("avcodec_receive_frame() failed", r);
				return false;
			}
			Result_with_string pushed = filter.push_audio_frame(frame);
			av_frame_unref(frame);
			if (pushed.code != 0) {
				fail(pushed);
				return false;
			}
			if (!pull_filtered()) {
				return false;
			}
		}
	};

	AVFrame *frame = av_frame_alloc();
	if (!frame) {
		ffmpeg_fail("av_frame_alloc() failed", 0);
	} else {
		int sent = avcodec_send_packet(decoder_context[AUDIO], packet_read);
		if (sent == AVERROR(EAGAIN)) { // decoder output full: drain it, then the packet is accepted
			if (drain_decoder(frame)) {
				sent = avcodec_send_packet(decoder_context[AUDIO], packet_read);
			} else {
				sent = 0; // error already recorded
			}
		}
		if (result.code == 0) {
			if (sent == AVERROR_INVALIDDATA) {
				// one damaged AAC packet: skip it (a few ms of silence) instead of reporting a decoder failure
				logger.caution("dec", "audio packet skipped (invalid data)");
			} else if (sent < 0) {
				ffmpeg_fail("avcodec_send_packet() failed", sent);
			} else {
				drain_decoder(frame);
			}
		}
	}

	if (result.code == 0) {
		if (out_len) {
			*data = out;
			// Util_speaker_add_buffer() takes bytes PER CHANNEL (2 * samples): it copies size * channels bytes and
			// queues size / 2 samples. Returning the total (out_len) made it read past the buffer and play every
			// audio chunk as half sound, half garbage memory.
			*size = (int)(out_len / channels);
			*cur_pos = first_pts + ts_offset;
			out = NULL;
		} else {
			result.code = DEF_ERR_NEED_MORE_INPUT; // nothing to play from this packet yet
		}
	}
	free(out);
	av_packet_free(&packet_read);
	av_frame_free(&frame);
	return result;
}

Result_with_string NetworkDecoder::get_decoded_video_frame(int width, int height, u8 **data, double *cur_pos) {
	Result_with_string result;

	if (hw_decoder_enabled) {
		if (video_mvd_tmp_frames.empty()) {
			result.code = DEF_ERR_NEED_MORE_INPUT;
			return result;
		}
		*data = video_mvd_tmp_frames.get_next_poped(); // it's valid until the next pop() is called
		video_mvd_tmp_frames.pop();
	} else {
		if (video_tmp_frames.empty()) {
			result.code = DEF_ERR_NEED_MORE_INPUT;
			return result;
		}
		AVFrame *cur_frame = video_tmp_frames.get_next_poped();
		video_tmp_frames.pop();

		int cpy_size[2] = {
		    0,
		    0,
		};

		cpy_size[0] = (width * height);
		cpy_size[1] = cpy_size[0] / 4;
		cpy_size[0] -= cpy_size[0] % 32;
		cpy_size[1] -= cpy_size[1] % 32;

		memcpy_asm(sw_video_output_tmp, cur_frame->data[0], cpy_size[0]);
		memcpy_asm(sw_video_output_tmp + (width * height), cur_frame->data[1], cpy_size[1]);
		memcpy_asm(sw_video_output_tmp + (width * height) + (width * height / 4), cur_frame->data[2], cpy_size[1]);

		*data = sw_video_output_tmp;

		av_frame_unref(cur_frame);
	}

	buffered_pts_list_lock.lock();
	my_assert(buffered_pts_list.size());
	*cur_pos = *buffered_pts_list.begin();
	buffered_pts_list.erase(buffered_pts_list.begin());
	buffered_pts_list_lock.unlock();

	return result;
}

Result_with_string NetworkDecoder::seek(s64 microseconds) {
	Result_with_string result;

	clear_buffer();
	// explicit seek: a previously rejected seek no longer describes the upcoming read sequence
	// (length-mismatch evidence stays: it is a property of the stream, not of the read position)
	for (int type = 0; type < 2; type++) {
		if (io->network_stream[type]) {
			io->network_stream[type]->evidence.clear_seek_evidence();
		}
	}

	s64 min_ts = std::max<s64>(0, microseconds - 1000000);
	s64 max_ts = microseconds + 500000;

	if (is_av_separate()) {
		int ffmpeg_result = avformat_seek_file(io->format_context[VIDEO], -1, min_ts, microseconds, max_ts,
		                                       AVSEEK_FLAG_FRAME); // AVSEEK_FLAG_FRAME <- ?
		// retry with a wider range backward; Glasstube: up to 10 s (was 3 s; YouTube DASH keyframes are often 5 s apart)
		for (int i : {2, 3, 5, 7, 10}) {
			if (ffmpeg_result >= 0) {
				break;
			}
			min_ts = std::max<s64>(0, microseconds - i * 1000000);
			ffmpeg_result =
			    avformat_seek_file(io->format_context[VIDEO], -1, min_ts, microseconds, max_ts, AVSEEK_FLAG_FRAME);
			if (ffmpeg_result >= 0) {
				logger.info("seek", "succeeded at " + std::to_string(ffmpeg_result));
			}
		}
		if (ffmpeg_result < 0) {
			result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
			result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
			result.error_description = "avformat_seek_file() for video failed " + std::to_string(ffmpeg_result);
			return result;
		}
		avcodec_flush_buffers(decoder_context[VIDEO]);
		// refill the next packets
		result = read_packet(VIDEO);
		if (result.code != 0) {
			return result;
		}

		// decode and discard video frames until we reach the target timestamp
		int width, height;
		bool key_frame;
		while (true) {
			result = decode_video(&width, &height, &key_frame);
			if (result.code == DEF_ERR_NEED_MORE_INPUT) {
				result = read_packet(VIDEO);
				if (result.code != 0) {
					break;
				}
				continue;
			} else if (result.code == DEF_ERR_NEED_MORE_OUTPUT) {
				// buffer is full
				u8 *buf;
				double pos;
				get_decoded_video_frame(width, height, &buf, &pos);
				continue;
			} else if (result.code != 0) {
				break;
			}

			// check timestamp
			double cur_pos;
			buffered_pts_list_lock.lock();
			if (!buffered_pts_list.empty()) {
				cur_pos = *std::prev(buffered_pts_list.end());
			} else {
				cur_pos = -1;
			}
			buffered_pts_list_lock.unlock();

			if (cur_pos != -1 && cur_pos * 1000000 >= microseconds - 1000) {
				break;
			}

			u8 *buf;
			double pos;
			get_decoded_video_frame(width, height, &buf, &pos);
		}

		// once successfully sought on video, perform an exact seek on audio
		double time_base = av_q2d(get_stream(VIDEO)->time_base);

		buffered_pts_list_lock.lock();
		double video_current_pts = 0;
		if (!buffered_pts_list.empty()) {
			video_current_pts = *buffered_pts_list.begin(); // The next frame to be shown
		} else {
			// fallback if something went wrong and we have no frames (eof?)
			if (!packet_buffer[VIDEO].empty()) {
				if (packet_buffer[VIDEO][0]->pts != AV_NOPTS_VALUE) {
					video_current_pts = packet_buffer[VIDEO][0]->pts * time_base;
				} else {
					video_current_pts = packet_buffer[VIDEO][0]->dts * time_base;
				}
			} else {
				video_current_pts = microseconds / 1000000.0;
			}
		}
		buffered_pts_list_lock.unlock();

		microseconds = video_current_pts * 1000000;

		s64 audio_seek_min = std::max<s64>(0, microseconds - 2000000);
		s64 audio_seek_max = microseconds + 2000000;
		ffmpeg_result = avformat_seek_file(io->format_context[AUDIO], -1, audio_seek_min, microseconds, audio_seek_max,
		                                   AVSEEK_FLAG_FRAME);
		if (ffmpeg_result < 0) {
			result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
			result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
			result.error_description = "avformat_seek_file() for audio failed " + std::to_string(ffmpeg_result);
			return result;
		}
		avcodec_flush_buffers(decoder_context[AUDIO]);
		result = read_packet(AUDIO);
		if (result.code != 0) {
			return result;
		}

		// Discard audio packets until close to target
		double audio_time_base = av_q2d(get_stream(AUDIO)->time_base);
		while (!packet_buffer[AUDIO].empty()) {
			AVPacket *pkt = packet_buffer[AUDIO].front();
			double pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
			pts *= audio_time_base;

			if (pts * 1000000 < microseconds - 50000) { // Keep if within 50ms of target
				av_packet_free(&pkt);
				packet_buffer[AUDIO].pop_front();
				if (packet_buffer[AUDIO].empty()) {
					read_packet(AUDIO);
				}
			} else {
				break;
			}
		}
		return result;
	} else {
		int ffmpeg_result = avformat_seek_file(io->format_context[BOTH], -1, min_ts, microseconds, max_ts,
		                                       AVSEEK_FLAG_FRAME); // AVSEEK_FLAG_FRAME <- ?
		// retry with a wider range backward; Glasstube: up to 10 s (was 3 s; YouTube DASH keyframes are often 5 s apart)
		for (int i : {2, 3, 5, 7, 10}) {
			if (ffmpeg_result >= 0) {
				break;
			}
			min_ts = std::max<s64>(0, microseconds - i * 1000000);
			ffmpeg_result =
			    avformat_seek_file(io->format_context[BOTH], -1, min_ts, microseconds, max_ts, AVSEEK_FLAG_FRAME);
			if (ffmpeg_result >= 0) {
				logger.info("seek", "succeeded at " + std::to_string(ffmpeg_result));
			}
		}
		if (ffmpeg_result < 0) {
			result.code = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS;
			result.string = DEF_ERR_FFMPEG_RETURNED_NOT_SUCCESS_STR;
			result.error_description = "avformat_seek_file() failed " + std::to_string(ffmpeg_result);
			return result;
		}
		if (!is_audio_only()) {
			avcodec_flush_buffers(decoder_context[VIDEO]);
		}
		avcodec_flush_buffers(decoder_context[AUDIO]);
		while ((!is_audio_only() && !packet_buffer[VIDEO].size()) || !packet_buffer[AUDIO].size()) {
			result = read_packet(BOTH);
			if (result.code != 0) {
				return result;
			}
		}
	}

	// now, try to decode frames until the current position reaches the required timestamp
	if (!is_audio_only()) {
		int width, height;
		bool key_frame;
		while (true) {
			result = decode_video(&width, &height, &key_frame);
			if (result.code == DEF_ERR_NEED_MORE_INPUT) {
				result = read_packet(is_av_separate() ? VIDEO : BOTH);
				if (result.code != 0) {
					break;
				}
				continue;
			} else if (result.code == DEF_ERR_NEED_MORE_OUTPUT) {
				// buffer is full, but we haven't reached the target timestamp yet
				// so pop the frame and discard it
				u8 *buf;
				double pos;
				get_decoded_video_frame(width, height, &buf, &pos);
				continue;
			} else if (result.code != 0) {
				break;
			}

			// check if the decoded frame is close enough to the target timestamp
			double time_base = av_q2d(get_stream(VIDEO)->time_base);
			double cur_pos;
			buffered_pts_list_lock.lock();
			// the last inserted one is the current frame
			if (!buffered_pts_list.empty()) {
				cur_pos = *std::prev(buffered_pts_list.end());
			} else {
				cur_pos = -1;
			}
			buffered_pts_list_lock.unlock();

			if (cur_pos != -1 && cur_pos * 1000000 >= microseconds - 1000) {
				break;
			}

			// discard the frame
			u8 *buf;
			double pos;
			get_decoded_video_frame(width, height, &buf, &pos);
		}
	}

	// Retrying with Packet-based discard for Audio to avoid losing decoded data
	if (!is_av_separate()) {
		double time_base = av_q2d(get_stream(AUDIO)->time_base);
		while (!packet_buffer[AUDIO].empty()) {
			AVPacket *pkt = packet_buffer[AUDIO].front();
			double pts = (pkt->pts != AV_NOPTS_VALUE) ? pkt->pts : pkt->dts;
			pts *= time_base;

			// If packet ends before target?
			// We don't know duration exactly without decoding or checking next.
			// But if pts is significantly before target, drop it.
			// Be conservative.
			if (pts * 1000000 < microseconds - 100000) { // 100ms grace period
				av_packet_free(&pkt);
				packet_buffer[AUDIO].pop_front();
			} else {
				break;
			}
		}
	}

	return result;
}