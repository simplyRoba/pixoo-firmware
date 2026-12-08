"""Notification CLI status handling without a display or network connection."""

import importlib.util
import io
import os
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from aioesphomeapi import SupportsResponseType, UserService

TOOL = Path(__file__).resolve().parents[1] / "notify-pixoo.py"
SPEC = importlib.util.spec_from_file_location("notify_pixoo_test", TOOL)
NOTIFY = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(NOTIFY)


class NotifyTest(unittest.TestCase):
    def setUp(self):
        self.cli = mock.Mock()
        self.cli.connect = mock.AsyncMock()
        self.cli.disconnect = mock.AsyncMock()
        self.cli.list_entities_services = mock.AsyncMock()
        self.cli.execute_service = mock.AsyncMock()
        self.stdout = io.StringIO()
        self.enterContext(redirect_stdout(self.stdout))
        self.enterContext(mock.patch("aioesphomeapi.APIClient", return_value=self.cli))
        self.enterContext(mock.patch.dict(os.environ, {"PIXOO_API_ENCRYPTION_KEY": "unused"}))

    def service(self, name, mode=SupportsResponseType.STATUS):
        target = UserService(name=name, supports_response=mode)
        self.cli.list_entities_services.return_value = ([], [target])
        return target

    def run_cli(self, *args):
        try:
            return NOTIFY.main(["--host", "unused", *args])
        finally:
            self.cli.disconnect.assert_awaited_once()

    def test_notification_requests_status_only(self):
        target = self.service("notify")
        self.cli.execute_service.return_value = SimpleNamespace(success=True, error_message="")
        self.assertEqual(self.run_cli("--title", "title", "message", "warning", "0", "chirp"), 0)
        self.cli.execute_service.assert_awaited_once_with(target, {
            "message": "message", "title": "title", "severity": "warning", "duration": 0, "sound": "chirp",
        }, return_response=False)
        self.assertEqual(self.stdout.getvalue(), "queued notify\n")

    def test_reaction_rejection_is_not_success(self):
        target = self.service("reaction")
        self.cli.execute_service.return_value = SimpleNamespace(success=False, error_message="Overlay queue is full")
        with self.assertRaisesRegex(SystemExit, "reaction rejected: Overlay queue is full"):
            self.run_cli("--reaction", "love")
        self.cli.execute_service.assert_awaited_once_with(target, {"reaction": "love"}, return_response=False)
        self.assertEqual(self.stdout.getvalue(), "")

    def test_timeout_leaves_admission_unknown(self):
        self.service("notify")
        self.cli.execute_service.side_effect = TimeoutError
        with self.assertRaisesRegex(SystemExit, "timed out.*admission unknown"):
            self.run_cli("message")
        self.assertEqual(self.stdout.getvalue(), "")

    def test_missing_status_is_not_success(self):
        self.service("reaction")
        self.cli.execute_service.return_value = None
        with self.assertRaisesRegex(SystemExit, "no status.*admission unknown"):
            self.run_cli("--reaction", "love")
        self.assertEqual(self.stdout.getvalue(), "")

    def test_old_firmware_is_not_sent_an_unconfirmable_overlay(self):
        self.service("notify", SupportsResponseType.NONE)
        with self.assertRaisesRegex(SystemExit, "does not advertise admission status"):
            self.run_cli("message")
        self.cli.execute_service.assert_not_awaited()
        self.assertEqual(self.stdout.getvalue(), "")

    def test_clear_remains_fire_and_forget(self):
        target = self.service("clear_overlay_queue", SupportsResponseType.NONE)
        self.cli.execute_service.return_value = None
        self.assertEqual(self.run_cli("--clear"), 0)
        self.cli.execute_service.assert_awaited_once_with(target, {})
        self.assertEqual(self.stdout.getvalue(), "sent clear_overlay_queue\n")
