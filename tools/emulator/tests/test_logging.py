# SPDX-License-Identifier: GPL-3.0-or-later
"""Log files: one per run, and never shared between runs."""

import logging
import re

import pytest

from stm32emu.logging_setup import add_file_logging, run_key


@pytest.fixture
def log_dir(tmp_path):
    """Adds file handlers, and takes them off again afterwards.

    Without the teardown the handlers stay on the root logger and every later
    test in the session writes into a tmp_path that has been deleted.
    """
    root = logging.getLogger()
    before = list(root.handlers)
    level = root.level
    root.setLevel(logging.DEBUG)
    yield tmp_path / "logs"
    for handler in root.handlers:
        if handler not in before:
            handler.close()
    root.handlers[:] = before
    root.setLevel(level)


class TestRunKey:
    def test_it_carries_date_time_and_pid(self):
        assert re.fullmatch(r"\d{8}-\d{6}-\d+", run_key())

    def test_two_runs_of_the_same_second_differ(self, log_dir):
        """Same timestamp, different pid -- so the pid is what must vary."""
        first, _ = add_file_logging(log_dir, key="20260728-120000-111")
        second, _ = add_file_logging(log_dir, key="20260728-120000-222")
        assert first != second


class TestFileLogging:
    def test_it_creates_the_directory(self, log_dir):
        assert not log_dir.exists()
        add_file_logging(log_dir)
        assert log_dir.is_dir()

    def test_the_full_log_gets_everything(self, log_dir):
        log_path, _ = add_file_logging(log_dir, verbosity=1)
        logging.getLogger("stm32emu.test.log").info("hello from the run")
        logging.getLogger("stm32emu.test.log").debug("chatter")

        text = log_path.read_text(encoding="utf-8")
        assert "hello from the run" in text
        assert "chatter" in text

    def test_the_exception_log_keeps_only_the_bad_news(self, log_dir):
        _, exc_path = add_file_logging(log_dir, verbosity=1)
        log = logging.getLogger("stm32emu.test.exc")
        log.info("routine progress")
        log.warning("something odd at 0x%08x", 0x0800_1234)

        text = exc_path.read_text(encoding="utf-8")
        assert "routine progress" not in text
        assert "something odd at 0x08001234" in text

    def test_tracebacks_reach_the_exception_log(self, log_dir):
        _, exc_path = add_file_logging(log_dir)
        try:
            raise ValueError("a very specific failure")
        except ValueError:
            logging.getLogger("stm32emu.test.exc").exception("emulation failed")

        text = exc_path.read_text(encoding="utf-8")
        assert "emulation failed" in text
        assert "ValueError: a very specific failure" in text
        assert "Traceback" in text
