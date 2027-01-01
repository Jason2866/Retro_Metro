// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#pragma once

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

// A state's file, read and written in large pieces. The card's driver takes
// memory as it is only from an aligned address; from anywhere else, and a
// computer's 1 or 2 MB are never aligned to the file, it copies 8 KB at a time or less.
class StateFile {
  public:
	StateFile(const char* path, bool write) : write_(write) {
#ifdef ESP_PLATFORM  // a line of the cache, so that the card reaches it in PSRAM
		buf_ = (uint8_t*)heap_caps_aligned_alloc(128, SIZE, MALLOC_CAP_SPIRAM);
#else
		buf_ = (uint8_t*)malloc(SIZE);
#endif
		if (buf_) fd_ = write ? open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644) : open(path, O_RDONLY);
	}
	~StateFile() {
		close();
		free(buf_);
	}
	StateFile(const StateFile&) = delete;
	StateFile& operator=(const StateFile&) = delete;

	bool is_open() const { return fd_ >= 0; }
	size_t tell() const { return base_ + at_; }
	// Whether a read found nothing more, and not because it failed
	bool at_end() const { return end_; }
	// Whether a read failed, at any place so far
	bool failed() const { return failed_; }

	bool put(const void* data, size_t n) {
		for (const uint8_t* p = (const uint8_t*)data; n;) {
			const size_t k = std::min(n, SIZE - at_);
			memcpy(buf_ + at_, p, k);
			p += k, n -= k, at_ += k;
			if (at_ == SIZE && !flush()) return false;
		}
		return true;
	}

	// How much there was, up to n
	size_t get(void* data, size_t n) {
		size_t done = 0;
		while (done < n) {
			if (at_ >= have_ && !fill()) break;
			const size_t k = std::min(n - done, have_ - at_);
			memcpy((uint8_t*)data + done, buf_ + at_, k);
			done += k, at_ += k;
		}
		return done;
	}

	void seek(size_t to) {  // only to read
		if (to >= base_ && to <= base_ + have_) {
			at_ = to - base_;
		} else {
			base_ = to, at_ = have_ = 0;
		}
	}

	bool close() {
		if (fd_ < 0) return false;
		bool ok = !write_ || flush();
		ok = ::close(fd_) == 0 && ok;
		fd_ = -1;
		return ok;
	}

  private:
	static constexpr size_t SIZE = 64 * 1024, SECTOR = 4096;

	bool flush() {
		for (size_t done = 0; done < at_;) {
			const ssize_t k = ::write(fd_, buf_ + done, at_ - done);
			if (k <= 0) return false;
			done += (size_t)k;
		}
		base_ += at_;
		at_ = 0;
		return true;
	}

	bool fill() {  // from the start of a sector on
		const size_t to = tell(), from = to / SECTOR * SECTOR;
		base_ = to, at_ = have_ = 0;
		const ssize_t k = lseek(fd_, (off_t)from, SEEK_SET) < 0 ? -1 : ::read(fd_, buf_, SIZE);
		if (k < 0) {
			failed_ = true;
			return false;
		}
		end_ = from + (size_t)k <= to;
		if (end_) return false;
		base_ = from, at_ = to - from, have_ = (size_t)k;
		return true;
	}

	uint8_t* buf_ = nullptr;
	int fd_ = -1;
	bool write_, end_ = false, failed_ = false;
	size_t base_ = 0, at_ = 0, have_ = 0;  // where in the file the buffer is, and where in the buffer we are
};

inline int ms_since(std::chrono::steady_clock::time_point from) {
	return (int)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}
