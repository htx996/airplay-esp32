import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class WebSocketLogStabilityContractTests(unittest.TestCase):
    def test_broadcast_discovers_live_clients_instead_of_remembering_fds(self) -> None:
        source = read("main/network/log_stream.c")
        self.assertIn("httpd_get_client_list(s_server", source)
        self.assertNotIn("static int s_clients[", source)
        self.assertNotIn("s_client_count", source)

    def test_broadcast_targets_only_tagged_log_sessions_asynchronously(self) -> None:
        source = read("main/network/log_stream.c")
        list_clients = source.index("httpd_get_client_list(s_server")
        validate_fd = source.index("httpd_ws_get_fd_info(s_server", list_clients)
        validate_session = source.index("httpd_sess_get_ctx(s_server", validate_fd)
        send_frame = source.index("httpd_ws_send_frame_async(s_server", validate_session)
        self.assertLess(list_clients, validate_fd)
        self.assertLess(validate_fd, validate_session)
        self.assertLess(validate_session, send_frame)
        self.assertIn("s_log_client_tag", source)

    def test_browser_frames_are_fully_drained(self) -> None:
        source = read("main/network/log_stream.c")
        handler_start = source.index("static esp_err_t ws_log_handler")
        handler_end = source.index("/*  Broadcast task", handler_start)
        handler = source[handler_start:handler_end]
        self.assertIn("httpd_ws_recv_frame(req, &frame, 0)", handler)
        self.assertIn("httpd_ws_recv_frame(req, &frame, sizeof(payload))", handler)

    def test_websocket_reconnect_does_not_override_persisted_capture_choice(self) -> None:
        source = read("main/network/log_stream.c")
        handler_start = source.index("static esp_err_t ws_log_connected")
        handler_end = source.index("/*  Broadcast task", handler_start)
        handlers = source[handler_start:handler_end]
        self.assertNotIn("log_stream_set_enabled(true)", handlers)
        self.assertIn("s_capture_enabled = settings_web_log_enabled();", source)

        setter_start = source.index("esp_err_t log_stream_set_enabled")
        setter_end = source.index("bool log_stream_is_enabled", setter_start)
        setter = source[setter_start:setter_end]
        self.assertIn("if (enabled == s_capture_enabled)", setter)


if __name__ == "__main__":
    unittest.main()
