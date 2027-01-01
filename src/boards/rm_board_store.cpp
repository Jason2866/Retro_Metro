// SPDX-FileCopyrightText: 2026 Retro_Metro contributors
//
// SPDX-License-Identifier: MIT

#include "hal/rm_hal_board_store.h"

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <nvs.h>
#include <stdlib.h>
#include <string.h>

namespace {

struct Job {
	const char* key;
	const char* write;  // NULL: read
	char* text;
	bool ok;
	SemaphoreHandle_t done;
};

void work(Job* j) {
	nvs_handle_t h;
	if (nvs_open("retro_metro", j->write ? NVS_READWRITE : NVS_READONLY, &h) != ESP_OK) return;
	if (j->write) {
		j->ok = nvs_set_blob(h, j->key, j->write, strlen(j->write) + 1) == ESP_OK && nvs_commit(h) == ESP_OK;
	} else {
		size_t n = 0;
		if (nvs_get_blob(h, j->key, nullptr, &n) == ESP_OK && n && (j->text = (char*)malloc(n))) {
			j->ok = nvs_get_blob(h, j->key, j->text, &n) == ESP_OK && !j->text[n - 1];
			if (!j->ok) free(j->text);
		}
	}
	nvs_close(h);
}

// PSRAM can't be reached while the flash is being written, and the launcher and the
// network have their stacks there: this one's is in internal RAM.
bool run(Job* j) {
	j->done = xSemaphoreCreateBinary();
	if (!j->done) return false;
	const bool started = xTaskCreate([](void* p) {
		Job* const job = (Job*)p;
		work(job);
		xSemaphoreGive(job->done);
		vTaskDelete(nullptr);
	}, "rm_store", 4096, j, uxTaskPriorityGet(nullptr) + 1, nullptr) == pdPASS;
	if (started) xSemaphoreTake(j->done, portMAX_DELAY);
	vSemaphoreDelete(j->done);
	return started && j->ok;
}

}  // namespace

char* hal_board_store_read(const char* key) {
	Job j = {key, nullptr, nullptr, false, nullptr};
	return run(&j) ? j.text : nullptr;
}

bool hal_board_store_write(const char* key, const char* text) {
	Job j = {key, text, nullptr, false, nullptr};
	return run(&j);
}
