"""Run on Windows Python with fake console, network, and window handles only."""
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from assisted import Refused
import assisted_pair_win as win


class AdapterTest(unittest.TestCase):
    def setUp(self):
        self.user = self.enterContext(patch.object(win, "u"))
        self.windows = self.enterContext(patch.object(win, "windows", return_value=[5]))
        self.ui = Mock()
        self.ui.read.side_effect = {5: "Remote Assistance · Sharing", 6: "Stop sharing"}.get
        self.user.GetDlgItem.side_effect = lambda hwnd, key: {1001: 6, 2150: 7}.get(key)
        self.user.IsIconic.return_value = False
        self.endpoint = win.Endpoint(Mock(), self.ui, None)

    def test_request_is_read_only(self):
        self.ui.read.side_effect = lambda hwnd: "远程协助 · 共享请求"
        self.assertTrue(self.endpoint.prompt())
        with self.assertRaisesRegex(Refused, "lost-stop-control"):
            self.endpoint.stop_sharing()
        self.ui.command.assert_not_called()

    def test_only_the_observed_stop_button(self):
        self.assertTrue(self.endpoint.bar())
        self.endpoint.stop_sharing()
        self.ui.command.assert_called_once_with(5, 1001)
        self.windows.return_value = [5, 5]
        with self.assertRaisesRegex(Refused, "ambiguous-window"):
            self.endpoint.stop_sharing()
        self.windows.return_value = [5]
        self.user.GetDlgItem.side_effect = lambda hwnd, key: 8
        self.ui.read.side_effect = {5: "Remote Assistance · Sharing", 8: "Stop sharing"}.get
        with self.assertRaisesRegex(Refused, "changed-stop-control"):
            self.endpoint.stop_sharing()
        self.ui.command.assert_called_once()

    def test_desktop_change_blocks_next_action(self):
        station = object.__new__(win.Station)
        station.desk = 1
        station.identity = lambda: "identity"
        self.user.GetSystemMetrics.return_value = 0

        def set_session(pid, out):
            out._obj.value = 2
            return True

        with patch.object(win, "shell", IsUserAnAdmin=lambda: False), \
                patch.object(win, "sys", stdin=Mock(), stdout=Mock()), \
                patch.object(win, "process_session", set_session), \
                patch.object(win, "active_session", return_value=2), \
                patch.object(win, "thread_desktop", return_value=1), \
                patch.object(win, "desktop_name", return_value="Default"), \
                patch.object(win, "foreground", side_effect=["Default", "Winlogon"]), \
                patch.object(win, "os", path=SimpleNamespace(lexists=lambda p: False),
                             getpid=lambda: 3, environ={}), \
                patch.object(win, "Path", home=Mock(return_value=win.Path("."))), \
                patch.object(win, "check_network") as network:
            station.check(dict(ip="192.168.77.11", identity="identity"))
            with self.assertRaisesRegex(Refused, "desktop-changed"):
                station.check(dict(ip="192.168.77.11", identity="identity"))
            self.assertEqual(network.call_count, 1)

    def test_rejects_default_route_and_multiple_addresses(self):
        address = (0x0b4da8c0, 1, 0x00ffffff, 0, 0, 0)
        with patch.object(win, "ipv4_table", side_effect=[[address], [(1, 1)],
                                                         [address], [(0, 0)], [address, address]]):
            win.check_network("192.168.77.11")
            for _ in range(2):
                with self.assertRaisesRegex(Refused, "unexpected-network"):
                    win.check_network("192.168.77.11")


if __name__ == "__main__":
    unittest.main()
