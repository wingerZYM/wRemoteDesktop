import ctypes
import unittest
from unittest import mock

import verify_mac_host_launcher as launcher


class MacPreflightTest(unittest.TestCase):
    def probe(self, attributes, console=False, status=0):
        def info(caller, session, flags):
            self.assertEqual(caller.value, 0xffffffff)
            ctypes.cast(flags, ctypes.POINTER(ctypes.c_uint32))[0] = attributes
            return status

        with mock.patch.object(launcher.ctypes, "CDLL") as library, \
                mock.patch.object(launcher, "os") as system, mock.patch("builtins.print"):
            library.return_value.SessionGetInfo.side_effect = info
            system.geteuid.return_value = 1001
            system.stat.return_value.st_uid = 1001 if console else 1002
            launcher.preflight()

    def test_only_non_console_graphical_session_is_eligible(self):
        self.probe(0x0010)
        for attributes, console in ((0, False), (0x1000, False), (0x0010, True)):
            with self.subTest(attributes=attributes, console=console), self.assertRaises(SystemExit) as skip:
                self.probe(attributes, console)
            self.assertEqual(skip.exception.code, 77)

    def test_api_failure_is_not_a_skip(self):
        with self.assertRaises(RuntimeError):
            self.probe(0x0010, status=-1)
