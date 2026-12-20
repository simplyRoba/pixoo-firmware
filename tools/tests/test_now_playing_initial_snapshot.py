"""Compile and run the production playback session against offline HA replays."""

import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
ADAPTER = ROOT / 'esphome/components/pixoo64'
CORE = ROOT / 'pixoo_content'


@unittest.skipUnless(shutil.which('c++'), 'requires native C++ compiler')
class InitialSnapshotTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix='pixoo-snapshot-')
        cls.addClassCleanup(tmp.cleanup)
        cls.binary = pathlib.Path(tmp.name) / 'fixture'
        fixture = pathlib.Path(__file__).with_name('now_playing_replay.cpp')
        src = CORE / 'src/dashboard/now_playing'
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                        '-I', str(CORE / 'include/dashboard/now_playing'), '-I', str(ADAPTER),
                        str(fixture), *(str(src / f) for f in [
                            'playback_session.cpp', 'metadata_policy.cpp', 'now_playing_data.cpp',
                            'now_playing_presentation.cpp', 'now_playing_timing.cpp',
                            'now_playing_text.cpp', 'now_playing_art.cpp']),
                        '-o', str(cls.binary)], check=True)

    def scenario(self, name):
        subprocess.run([str(self.binary), name], check=True)

    def test_normal_fast(self): self.scenario('normal')
    def test_shared_artwork_url_not_resent(self): self.scenario('shared_artwork_url')
    def test_shared_artwork_fallback_id(self): self.scenario('shared_artwork_fallback_id')
    def test_missing_artwork_reply(self): self.scenario('missing_artwork_reply')
    def test_picture_reply_before_next_track(self): self.scenario('picture_before_track')
    def test_live_track_progress_refresh(self): self.scenario('live_track_progress')
    def test_position_before_timestamp(self): self.scenario('position_first')
    def test_timestamp_before_position(self): self.scenario('timestamp_first')
    def test_position_with_unsynchronized_clock(self): self.scenario('unsynchronized_clock')
    def test_progress_refresh_preserves_fallback_track(self): self.scenario('fallback_track_progress')
    def test_live_removals_and_replay(self): self.scenario('live_removals')
    def test_pending_invalidates_immediately(self): self.scenario('pending')
    def test_absent_then_reconnect_sparse(self): self.scenario('absent')
    def test_missing_begin(self): self.scenario('begin')
    def test_missing_end(self): self.scenario('end')
    def test_missing_both(self): self.scenario('both')
    def test_late_begin(self): self.scenario('late_begin')
    def test_end_before_root(self): self.scenario('early_end')
    def test_no_root_never_completes(self): self.scenario('no_root')
    def test_periodic_updates_deadline(self): self.scenario('deadline')
    def test_clock_wrap(self): self.scenario('wrap')
    def test_unavailable_then_active(self): self.scenario('unavailable')
    def test_pending_artwork_still_blocks(self): self.scenario('artwork')
    def test_late_picture_after_quiet(self): self.scenario('late_picture_after_quiet')
    def test_late_picture_after_end(self): self.scenario('late_picture_after_end')
    def test_reconnect_late_picture(self): self.scenario('reconnect_late_picture')
    def test_confirmed_absence(self): self.scenario('confirmed_absence')
    def test_live_empty_picture_gap(self): self.scenario('live_empty_picture_gap')
    def test_delayed_end_at_or_after_deadline(self): self.scenario('delayed_end')
    def test_delayed_end_with_newer_track(self): self.scenario('delayed_end_newer_track')
    def test_disconnect_with_other_subscriber(self): self.scenario('disconnect_with_observer')
    def test_reconnect_catches_up_playing_track(self): self.scenario('reconnect_playing')
    def test_reconnect_does_not_advance_paused_track(self): self.scenario('reconnect_paused')
    def test_reconnect_with_other_subscriber(self): self.scenario('other_subscriber')
    def test_attributes_before_root(self): self.scenario('attributes_first')


if __name__ == '__main__':
    unittest.main()
