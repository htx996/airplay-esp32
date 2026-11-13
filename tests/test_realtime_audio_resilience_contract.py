import re
import subprocess
import sys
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

    def test_playback_tasks_report_stack_headroom_and_heap_integrity(self) -> None:
        realtime = read("main/audio/audio_stream_realtime.c")
        output = read("main/audio/audio_output.c")
        rtsp_server = read("main/rtsp/rtsp_server.c")
        rtsp_handlers = read("main/rtsp/rtsp_handlers.c")

        self.assertIn('"audio_recv diag: stack_free=%u heap_ok=%d"', realtime)
        self.assertIn('"ctrl_recv diag: stack_free=%u"', realtime)
        self.assertIn("heap_caps_check_integrity_all(false)", realtime)
        self.assertIn('"audio_play diag: stack_free=%u"', output)
        self.assertGreaterEqual(
            realtime.count("uxTaskGetStackHighWaterMark(NULL)"), 2
        )
        self.assertIn("uxTaskGetStackHighWaterMark(NULL)", output)
        self.assertIn('"rtsp_client diag: stack_free=%u"', rtsp_server)
        self.assertIn('"event_port diag: stack_free=%u"', rtsp_handlers)
        self.assertIn("uxTaskGetStackHighWaterMark(NULL)", rtsp_server)
        self.assertIn("uxTaskGetStackHighWaterMark(NULL)", rtsp_handlers)
        self.assertIn("#define EVENT_STACK_SIZE 6144", rtsp_handlers)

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

    def test_nack_tracker_requests_all_holes_retries_and_expires(self) -> None:
        result = subprocess.run(
            [sys.executable, str(ROOT / "tests/rtp_resend/run.py")],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )

        self.assertIn("rtp resend tests passed", result.stdout)

    def test_nack_tracker_is_integrated_with_realtime_receive_loop(self) -> None:
        realtime = read("main/audio/audio_stream_realtime.c")
        internal = read("main/audio/audio_receiver_internal.h")
        receiver = read("main/audio/audio_receiver.c")

        self.assertRegex(realtime, r"#define RESEND_ERROR_BACKOFF_US\s+300000")
        self.assertRegex(realtime, r"#define RESEND_MAX_REQUESTS\s+16")
        self.assertIn("struct timeval tv = {.tv_sec = 0, .tv_usec = 50000}", realtime)
        self.assertIn("rtp_resend_on_packet", realtime)
        self.assertIn("rtp_resend_collect", realtime)
        self.assertIn("resend_service(state)", realtime)
        self.assertIn("rtp_resend_t resend", internal)
        self.assertIn("__atomic_add_fetch(&receiver.resend_generation", receiver)
        self.assertNotIn("resend_next_range", realtime)

    def test_replacement_waits_for_old_client_cleanup_before_starting(self) -> None:
        server = read("main/rtsp/rtsp_server.c")

        signal = server.index("signal_old_client_stop(current_slot)")
        wait = server.index(
            "wait_for_client_task_stopped(current_slot", signal
        )
        create = server.index("xTaskCreate(client_task", wait)
        self.assertLess(signal, wait)
        self.assertLess(wait, create)

    def test_decoder_is_not_destroyed_while_receive_tasks_are_active(self) -> None:
        receiver = read("main/audio/audio_receiver.c")

        set_format = receiver.index("void audio_receiver_set_format")
        format_destroy = receiver.index("audio_decoder_destroy", set_format)
        format_guard = receiver.index(
            "audio_receiver_tasks_active() && receiver.decoder != NULL",
            set_format,
        )
        self.assertLess(format_guard, format_destroy)
        self.assertIn(
            "Refusing to replace active decoder while receive tasks are active",
            receiver,
        )

        stop = receiver.index("void audio_receiver_stop")
        stop_destroy = receiver.index("audio_decoder_destroy", stop)
        stop_guard = receiver.index("audio_receiver_tasks_active()", stop)
        self.assertLess(stop_guard, stop_destroy)


if __name__ == "__main__":
    unittest.main()
