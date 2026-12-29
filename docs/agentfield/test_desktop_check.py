"""Offline tests for the decision rule and CLI error paths."""
import subprocess
import unittest
from unittest.mock import patch

from desktop_check import IDENTITY, compare, read_status

READY = dict(
    daemonRunning=True, state="ready", connected=True, desktopAvailable=True,
    seatDesktop="interactive", daemonPid=1, sessionId=2, hostPid=3, disconnectCount=4,
)


class DesktopCheckTests(unittest.TestCase):
    def test_parent_lock_alone_does_not_change_the_child(self):
        self.assertEqual(compare(READY, READY | {"hostLocked": True})["decision"], "stable")

    def test_changed_identity_or_counter_requires_inspection(self):
        for key in IDENTITY:
            with self.subTest(key=key):
                result = compare(READY, READY | {key: 9})
                self.assertEqual(result, {"decision": "inspect", "reason": "identity_changed"})
        for count in (0, 5):
            result = compare(READY, READY | {"disconnectCount": count})
            self.assertEqual(result, {"decision": "inspect", "reason": "disconnect_count_changed"})

    def test_unavailable_sample_on_either_side(self):
        for delta in (
            {"sessionId": 0}, {"sessionId": 0xFFFFFFFF}, {"hostPid": True},
            {"daemonPid": -1}, {"disconnectCount": -1}, {"disconnectCount": None},
            {"seatDesktop": "locked"}, {"desktopAvailable": False},
            {"connected": False}, {"state": "detached"}, {"daemonRunning": False},
        ):
            with self.subTest(delta=delta):
                self.assertEqual(compare(READY, READY | delta)["decision"], "wait")
                self.assertEqual(compare(READY | delta, READY)["decision"], "wait")
        for key in READY:
            incomplete = READY.copy()
            del incomplete[key]
            self.assertEqual(compare(READY, incomplete)["decision"], "wait")

    @patch("desktop_check.subprocess.run")
    def test_invalid_cli_responses(self, run):
        for data in (b"", b"garbage", b"[]", b"null"):
            run.return_value.stdout = data
            self.assertEqual(read_status(["example"]), {})
        for error in (OSError(), subprocess.TimeoutExpired("example", 8),
                      subprocess.CalledProcessError(1, "example")):
            run.side_effect = error
            self.assertEqual(read_status(["example"]), {})


if __name__ == "__main__":
    unittest.main()
