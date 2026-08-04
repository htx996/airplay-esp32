import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


class WebSocketLogStabilityContractTests(unittest.TestCase):
    def test_duplicate_registration_and_disconnect_paths_are_safe(self) -> None:
        source = read("main/network/log_stream.c")

        self.assertIn("client_registered_locked(fd)", source)
        self.assertIn("frame.type == HTTPD_WS_TYPE_CLOSE", source)
        self.assertIn("remove_client_fd(fd)", source)
        self.assertNotIn("static void remove_client(int index)", source)

    def test_broadcast_snapshots_clients_then_sends_without_mutex(self) -> None:
        source = read("main/network/log_stream.c")

        copy_clients = source.index("memcpy(clients, s_clients")
        release_mutex = source.index("xSemaphoreGive(s_client_mutex)", copy_clients)
        validate_fd = source.index("httpd_ws_get_fd_info(s_server, fd)", release_mutex)
        send_data = source.index("httpd_ws_send_data(s_server, fd, &frame)", validate_fd)
        self.assertLess(copy_clients, release_mutex)
        self.assertLess(release_mutex, validate_fd)
        self.assertLess(validate_fd, send_data)
        self.assertNotIn("httpd_ws_send_frame_async(", source)

    def test_client_count_is_only_mutated_while_locked(self) -> None:
        source = read("main/network/log_stream.c")

        self.assertIn("static void remove_client_fd(int fd)", source)
        remove_start = source.index("static void remove_client_fd(int fd)")
        remove_end = source.index("static esp_err_t ws_log_handler", remove_start)
        remove_body = source[remove_start:remove_end]
        self.assertIn("xSemaphoreTake(s_client_mutex", remove_body)
        self.assertIn("s_client_count--", remove_body)
        self.assertIn("xSemaphoreGive(s_client_mutex)", remove_body)


if __name__ == "__main__":
    unittest.main()
