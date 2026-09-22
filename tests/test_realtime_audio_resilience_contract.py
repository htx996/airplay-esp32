import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class RealtimeAudioResilienceContractTests(unittest.TestCase):
    def test_log_capture_never_blocks_audio_and_uses_independent_va_lists(self) -> None:
        source = read("main/network/log_stream.c")

        self.assertIn("#define BROADCAST_INTERVAL_MS 200", source)
        self.assertIn("#define MAX_SEND_CHUNK        2048", source)
        self.assertIn("xSemaphoreTake(s_mutex, 0)", source)
        self.assertNotIn("s_orig_vprintf(fmt, args)", source)
        self.assertIn("va_copy(uart_args, args)", source)
        self.assertIn("s_orig_vprintf(fmt, uart_args)", source)
        self.assertIn("va_copy(ring_args, args)", source)
        self.assertIn("vsnprintf(buf, sizeof(buf), fmt, ring_args)", source)

    def test_timing_logs_are_debug_or_rate_limited(self) -> None:
        source = read("main/audio/audio_timing.c")
        header = read("main/audio/audio_timing.h")

        self.assertRegex(source, r'ESP_LOGD\(\s*TAG,\s*"Anchor set:')
        self.assertIn("#define LATE_LOG_INTERVAL_US 1000000LL", source)
        self.assertIn("suppressed_late_logs", source)
        self.assertIn("suppressed_late_logs", header)

    def test_s3_network_queues_are_expanded_in_active_platformio_defaults(self) -> None:
        expected = (
            "CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=16",
            "CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=64",
            "CONFIG_ESP_WIFI_RX_BA_WIN=16",
            "CONFIG_LWIP_UDP_RECVMBOX_SIZE=32",
        )
        defaults = read("config/sdkconfig.defaults.esp32s3")
        platformio = read("platformio.ini")

        for setting in expected:
            self.assertIn(setting, defaults)
        self.assertIn(
            '"-DSDKCONFIG_DEFAULTS=config/sdkconfig.defaults;config/sdkconfig.defaults.esp32s3"',
            platformio,
        )

    def test_realtime_task_priorities_preserve_core_binding(self) -> None:
        output = read("main/audio/audio_output.c")
        output_header = read("main/audio/audio_output.h")
        realtime = read("main/audio/audio_stream_realtime.c")

        self.assertIn("#define AUDIO_PLAYBACK_TASK_PRIORITY 9", output_header)
        self.assertIn("AUDIO_PLAYBACK_TASK_PRIORITY,", output)
        self.assertRegex(
            realtime,
            r'receiver_task,\s*"audio_recv",\s*AUDIO_RECV_STACK_SIZE,\s*'
            r"stream,\s*8,\s*&state->task_handle,\s*AUDIO_TASK_CORE",
        )
        self.assertRegex(
            realtime,
            r'control_receiver_task,\s*"ctrl_recv",\s*AUDIO_CTRL_STACK_SIZE,\s*'
            r"stream,\s*7,\s*&state->control_task_handle,\s*AUDIO_TASK_CORE",
        )

    def test_early_frames_remain_sorted_and_can_be_requeued_safely(self) -> None:
        buffer_source = read("main/audio/audio_buffer.c")
        buffer_header = read("main/audio/audio_buffer.h")
        timing = read("main/audio/audio_timing.c")
        timing_header = read("main/audio/audio_timing.h")

        self.assertNotIn("pending_frame", timing)
        self.assertNotIn("pending_frame", timing_header)
        peek_index = timing.index("audio_buffer_oldest_timestamp")
        take_index = timing.index("audio_buffer_take", peek_index)
        self.assertLess(peek_index, take_index)
        self.assertIn("audio_buffer_requeue(buffer, item)", timing)
        self.assertIn("bool audio_buffer_requeue(audio_buffer_t *buffer, void *item)", buffer_source)
        self.assertIn("(item_addr - pool_addr) % buffer->slot_size != 0", buffer_source)
        self.assertIn("portENTER_CRITICAL(&buffer->lock)", buffer_source)
        self.assertIn("sorted_insert_pos(buffer, timestamp)", buffer_source)
        self.assertIn("buffer->count++", buffer_source)
        self.assertIn("xSemaphoreGive(buffer->data_ready)", buffer_source)
        self.assertIn("bool audio_buffer_requeue(audio_buffer_t *buffer, void *item);", buffer_header)

    def test_nack_retry_timeout_and_failure_backoff(self) -> None:
        realtime = read("main/audio/audio_stream_realtime.c")

        self.assertRegex(realtime, r"#define RESEND_RETRY_INTERVAL_US\s+50000")
        self.assertRegex(realtime, r"#define RESEND_ERROR_BACKOFF_US\s+300000")
        self.assertIn("struct timeval tv = {.tv_sec = 0, .tv_usec = 50000}", realtime)
        self.assertIn("resend_retry_if_due(state)", realtime)

    def test_nack_window_uses_four_words_and_wrap_safe_offsets(self) -> None:
        internal = read("main/audio/audio_receiver_internal.h")
        realtime = read("main/audio/audio_stream_realtime.c")
        receiver = read("main/audio/audio_receiver.c")

        self.assertIn("#define AUDIO_RESEND_WINDOW_BITS  256", internal)
        self.assertIn("#define AUDIO_RESEND_WINDOW_WORDS (AUDIO_RESEND_WINDOW_BITS / 64)", internal)
        self.assertIn("uint64_t resend_missing_mask[AUDIO_RESEND_WINDOW_WORDS]", internal)
        self.assertIn("resend_bit_set", realtime)
        self.assertIn("resend_bit_clear", realtime)
        self.assertIn("resend_bit_is_set", realtime)
        self.assertIn("resend_shift_right_one", realtime)
        self.assertIn("uint16_t offset = (uint16_t)(seq - state->resend_window_first)", realtime)
        self.assertIn("*first_seq = (uint16_t)(state->resend_window_first + offset)", realtime)
        self.assertIn("uint16_t recent_first = (uint16_t)(seq - MAX_RESEND_GAP)", realtime)
        self.assertIn("resend_track_missing(state, recent_first, MAX_RESEND_GAP)", realtime)
        self.assertIn(
            "memset(receiver.resend_missing_mask, 0, sizeof(receiver.resend_missing_mask))",
            receiver,
        )


if __name__ == "__main__":
    unittest.main()
