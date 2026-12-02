#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace stream_request {

// Prefetch can start far ahead of the reader. Compare backward movement to where the reader
// was when the request was selected, and forward movement to the end of the requested range.
inline bool range_is_obsolete(uint64_t initial_head, uint64_t head, uint64_t end, uint64_t grace) {
	return (head < initial_head && initial_head - head > grace) || (head >= end && head - end >= grace);
}

// The total is used as a signed FFmpeg offset. Zero means unavailable or invalid.
inline uint64_t content_range_total(const std::string &header) {
	size_t slash = header.find('/');
	if (slash == std::string::npos || slash + 1 == header.size()) {
		return 0;
	}
	const char *first = header.c_str() + slash + 1;
	if (*first < '0' || *first > '9') {
		return 0;
	}
	char *end;
	errno = 0;
	long long total = std::strtoll(first, &end, 10);
	return errno == 0 && !*end ? total : 0;
}

// One retry budget per stream's current missing block. A seek to a different missing
// block can be serviced immediately, and the other stream keeps downloading during backoff.
class Retry {
  public:
	bool can_request(uint64_t block, uint64_t now_ms) {
		if (block != block_) {
			succeeded();
			block_ = block;
		}
		return now_ms >= retry_at_ms_;
	}
	bool failed(uint64_t now_ms) {
		constexpr int max_retries = 3;
		if (attempts_ == max_retries) {
			return false;
		}
		retry_at_ms_ = now_ms + (300 << attempts_++);
		return true;
	}
	void succeeded() {
		attempts_ = 0;
		retry_at_ms_ = 0;
	}

  private:
	uint64_t block_ = 0;
	uint64_t retry_at_ms_ = 0;
	int attempts_ = 0;
};

} // namespace stream_request
