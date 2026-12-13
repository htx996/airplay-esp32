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
        self.assertIn("va_copy(ring_args, args)", source)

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
        self.assertIn("config/sdkconfig.defaults.esp32s3", platformio)

    def test_realtime_task_priorities_preserve_core_binding(self) -> None:
        output = read("main/audio/audio_output.c")
        output_header = read("main/audio/audio_output.h")
        realtime = read("main/audio/audio_stream_realtime.c")
        self.assertIn("#define AUDIO_PLAYBACK_TASK_PRIORITY 9", output_header)
        self.assertIn("AUDIO_PLAYBACK_TASK_PRIORITY,", output)
        self.assertRegex(realtime, r'receiver_task, "audio_recv".*?stream, 8,\s*&state->task_handle, AUDIO_TASK_CORE')
        self.assertRegex(realtime, r'control_receiver_task, "ctrl_recv".*?stream, 7,\s*&state->control_task_handle, AUDIO_TASK_CORE')

    def test_engine_v2_timeline_is_fixed_pool_and_playback_safe(self) -> None:
        timeline = read("main/audio/audio_timeline.c")
        receiver = read("main/audio/audio_receiver.c")
        engine = read("main/audio/audio_engine_v2.c")
        self.assertIn("slot_index_for_start", timeline)
        self.assertIn("portENTER_CRITICAL(&t->lock)", timeline)
        self.assertIn("audio_timeline_reserve", timeline)
        self.assertIn("audio_timeline_wait_for_space", timeline)
        self.assertIn("it is never\n// torn down afterwards", receiver)
        self.assertIn("audio_engine_v2_render", engine)
        self.assertIn("Concealment is recorded, never logged from here", engine)
        self.assertIn("now_us - engine->last_status_log_us >= 1000000LL", engine)

    def test_nack_tracker_requests_holes_retries_and_expires(self) -> None:
        result = subprocess.run(
            [sys.executable, str(ROOT / "tests/rtp_resend/run.py")],
            cwd=ROOT,
            check=True,
            capture_output=True,
            text=True,
        )
        self.assertIn("all passed", result.stdout)

    def test_nack_tracker_is_integrated_with_realtime_receive_loop(self) -> None:
        realtime = read("main/audio/audio_stream_realtime.c")
        internal = read("main/audio/audio_receiver_internal.h")
        receiver = read("main/audio/audio_receiver.c")
        self.assertRegex(realtime, r"#define RESEND_ERROR_BACKOFF_US\s+300000")
        self.assertRegex(realtime, r"#define RESEND_MAX_REQUESTS\s+16")
        self.assertIn("rtp_resend_on_packet", realtime)
        self.assertIn("rtp_resend_collect", realtime)
        self.assertIn("resend_service(state", realtime)
        self.assertIn("rtp_resend_t resend", internal)
        self.assertIn("__atomic_add_fetch(&receiver.resend_generation", receiver)

    def test_replacement_waits_for_old_client_cleanup_before_starting(self) -> None:
        server = read("main/rtsp/rtsp_server.c")
        claim = server.index("bool rtsp_server_claim_audio(")
        signal = server.index("signal_old_client_stop(old_slot)", claim)
        wait = server.index("wait_for_client_task_stopped(old_slot", signal)
        create = server.index("xTaskCreate(client_task", wait)
        self.assertLess(signal, wait)
        self.assertLess(wait, create)

    def test_decoder_replacement_is_serialized_with_worker_shutdown(self) -> None:
        receiver = read("main/audio/audio_receiver.c")
        set_format = receiver.index("void audio_receiver_set_format")
        take = receiver.index("xSemaphoreTake(receiver.decoder_mutex", set_format)
        destroy = receiver.index("audio_decoder_destroy(receiver.decoder)", take)
        give = receiver.index("xSemaphoreGive(receiver.decoder_mutex)", destroy)
        self.assertLess(take, destroy)
        self.assertLess(destroy, give)

        stop = receiver.index("void audio_receiver_stop")
        worker_stop = receiver.index("audio_decode_worker_destroy", stop)
        decoder_stop = receiver.index("audio_decoder_destroy(receiver.decoder)", worker_stop)
        self.assertLess(worker_stop, decoder_stop)


if __name__ == "__main__":
    unittest.main()
