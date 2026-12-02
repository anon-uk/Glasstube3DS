#include "headers.hpp"
#include "network_decoder/network_downloader.hpp"
#include <cassert>
#include <cstdio>

bool var_is_new3ds = true;
double var_forward_buffer_ratio = 0.8;
TestLogger logger;

static constexpr u64 block = NetworkStream::BLOCK_SIZE;
static std::function<NetworkResult(const HttpRequest &)> reply;
static u64 elapsed_ms;
static NetworkStreamDownloader *stop_after_reply;

u64 svcGetSystemTick() {
	if (stop_after_reply) {
		stop_after_reply->request_thread_exit();
		stop_after_reply = nullptr;
	}
	elapsed_ms += 100;
	return elapsed_ms * (SYSCLOCK_ARM11 / 1000);
}

void NetworkSessionList::init() { inited = true; }
NetworkResult NetworkSessionList::perform(const HttpRequest &request) { return reply(request); }
std::string NetworkResult::get_header(std::string name) {
	auto entry = response_headers.find(name);
	return entry != response_headers.end() ? entry->second : "";
}

static NetworkResult response(int status, size_t size = 0, const std::string &range = "") {
	NetworkResult result;
	result.status_code = status;
	result.data.resize(size);
	if (!range.empty()) {
		result.response_headers["Content-Range"] = range;
	}
	return result;
}

static void prefetch_and_seek(bool new_3ds) {
	var_is_new3ds = new_3ds;
	const u64 run = (new_3ds ? 4 : 2) * block;
	const u64 seek_target = 16 * block;
	NetworkStreamDownloader downloader;
	auto *video = new NetworkStream("https://example.test/video?id=1", seek_target + run, false, nullptr);
	video->ready = true;
	for (u64 i = 0; i < 4; ++i) {
		video->set_data(i, std::vector<u8>(block));
	}
	downloader.add_stream(video);
	int calls = 0;
	reply = [&](const HttpRequest &request) {
		switch (++calls) {
		case 1:
			assert(request.url.find("&range=" + std::to_string(4 * block) + "-" +
			                        std::to_string(4 * block + run - 1)) != std::string::npos);
			assert(!request.should_abort()); // the reader is stationary and four blocks behind the prefetch
			return response(200, run);
		case 2: {
			assert(video->is_data_available(4 * block, run));
			video->read_head = seek_target;
			assert(request.should_abort());
			NetworkResult aborted;
			aborted.fail = true;
			return aborted;
		}
		case 3:
			assert(request.url.find("&range=" + std::to_string(seek_target) + "-") != std::string::npos);
			assert(!request.should_abort());
			stop_after_reply = &downloader;
			return response(200, run);
		default:
			std::abort();
		}
	};
	downloader.downloader_thread();
	assert(calls == 3 && !video->error && video->is_data_available(seek_target, run));
	downloader.delete_all();
}

static void startup_retry_does_not_block_audio() {
	NetworkStreamDownloader downloader;
	auto *video = new NetworkStream("https://example.test/video?id=1", 0, false, nullptr);
	auto *audio = new NetworkStream("https://example.test/audio?id=1", 1024, false, nullptr);
	downloader.add_stream(video);
	downloader.add_stream(audio);
	int calls = 0;
	reply = [&](const HttpRequest &request) {
		switch (++calls) {
		case 1:
			assert(request.headers.count("Range"));
			return response(206, 512, "bytes 0-511/1024"); // HTTP succeeded but delivered only half the requested data
		case 2:
			assert(!video->ready && !video->is_data_available(0, 1));
			assert(request.url.find("/audio?id=1&range=0-1023") != std::string::npos);
			return response(200, 1024);
		case 3:
			assert(audio->ready && audio->is_data_available(0, 1024));
			assert(request.headers.count("Range")); // failed response did not publish a length
			return response(503);
		case 4:
			assert(request.headers.count("Range"));
			stop_after_reply = &downloader;
			return response(206, 1024, "bytes 0-1023/1024");
		default:
			std::abort();
		}
	};
	downloader.downloader_thread();
	assert(calls == 4 && !video->error && video->ready && video->is_data_available(0, 1024));
	downloader.delete_all();
}

int main() {
	alarm(10); // fail a stalled scheduler instead of hanging the suite
	prefetch_and_seek(true);
	prefetch_and_seek(false);
	startup_retry_does_not_block_audio();
	std::puts("network downloader: all checks passed");
}
