# SPDX-License-Identifier: GPL-2.0-or-later
import os
import unittest
from unittest.mock import Mock, patch

from tools.native.measurement import collect, summarize


def window(fps):
    return f'Frame stats: {fps}.0 FPS, worst frame 19.5 ms (vblank 60 Hz)\n'


def sample(mib):
    return (f'Native: renderer drew 123 draws, 15 targets (45.0 MiB), 8 textures '
            f'({mib}.0 MiB, 0 reloaded), rings 20.0 MiB (peak 30.0, 0 overflow)\n')


class MeasurementTests(unittest.TestCase):
    def test_boundaries(self):
        log = sample(99) + window(1) + sample(12) + window(59) + sample(17)
        log += window(60) * 10 + sample(13) + window(58) + sample(88) + window(5)
        data = summarize(log)
        self.assertEqual([w['fps'] for w in data['windows']], [59] + [60]*10 + [58])
        self.assertEqual(data['texture_mib'], dict(first=12, last=13, maximum=17, delta=1))
        self.assertEqual(data['resource_samples'], 3)

    def test_incomplete_line_and_contamination(self):
        self.assertEqual(summarize(window(1) + window(60).rstrip())['windows'], [])
        for line in ['Frame dump: foo.raw', 'Native: 1280x720 image written to foo.png']:
            with self.assertRaisesRegex(ValueError, 'capture'):
                summarize(window(1) + line + '\n' + window(60))

    @patch('tools.native.measurement.time.sleep')
    def test_read_only_until_complete(self, sleep):
        session = Mock(spec=['log', 'remaining'])
        session.remaining.return_value = 80
        old = window(4) * 15
        session.log.side_effect = [old, old + window(3), old + window(3) + (sample(25) + window(60))*12]
        result = {}
        persist = Mock()
        collect(session, result, persist)
        persist.assert_called_once_with()
        self.assertEqual(len(result['windows']), 12)
        self.assertEqual(result['windows'][0]['fps'], 60)

    def test_missing_samples_and_timeout_keep_partial_data(self):
        session = Mock(spec=['log', 'remaining'])
        session.remaining.return_value = 90
        for count in range(4):
            session.log.side_effect = ['', window(60) + sample(25)*count + window(60)*12]
            result = {}
            collect(session, result)
            self.assertEqual(result['resource_evidence'], count >= 3)
            self.assertEqual(result['resource_samples'], count)
        session.log.side_effect = ['', window(60)*3]
        session.remaining.side_effect = [1, TimeoutError()]
        result = {}
        with patch('tools.native.measurement.time.sleep'), self.assertRaises(TimeoutError):
            persist = Mock()
            collect(session, result, persist)
        persist.assert_called_once_with()
        self.assertEqual(len(result['windows']), 2)

    def test_combat_boundaries_and_resources(self):
        from tools.native.measurement import combat_stats, resources
        from pathlib import Path
        import tempfile

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'game.log'
            old = b'Frame dump: initial.raw\n'
            window = b'Flip timing: interval_ms 16.667\n' * 480
            path.write_bytes(old + window + b'Frame dump: final.raw\n')
            result = combat_stats(path, len(old), len(old + window), 8)
            self.assertEqual(result['streams']['Flip']['count'], 480)
            with self.assertRaisesRegex(ValueError, 'duration'):
                combat_stats(path, len(old), len(old + window), 14)
        line = ('Native resources: frame 60 targets 1048576 textures 2097152 '
                'peak_targets 3145728 peak_textures 4194304 overflow 0\n')
        self.assertEqual(resources(line)[0]['textures_mib'], 2)
        self.assertEqual(resources(line)[0]['peak_targets_mib'], 3)

    @unittest.skipIf(os.name == 'nt', 'Linux /proc residency')
    def test_nested_launcher_residency_stays_inside_its_process_group(self):
        from tools.native.measurement import game_residency
        from pathlib import Path
        import tempfile

        with tempfile.TemporaryDirectory() as folder:
            proc = Path(folder)
            for pid, name, children in [('1', 'bwrap', '2 5'), ('2', 'bwrap', '3'),
                                        ('3', 'python3', '4'), ('4', 'vwport', ''), ('5', 'vwport', '')]:
                task = proc / pid / 'task' / pid
                task.mkdir(parents=True)
                (task / 'children').write_text(children)
                (proc / pid / 'comm').write_text(name)
            (proc / '4/status').write_text('VmRSS: 4096 kB')
            (proc / '4/fdinfo').mkdir()
            (proc / '4/fdinfo/6').write_text('drm-pdev: 01:00.0\ndrm-client-id: 42\n'
                                               'drm-resident-vram: 1024 KiB\ndrm-resident-gtt: 0\n')
            with patch('os.getpgid', side_effect=lambda pid: 1 if pid < 5 else 5):
                self.assertEqual(game_residency(1, proc), dict(process_rss=4, vram=1, gtt=0))
                (proc / '4/fdinfo/7').symlink_to('closed')
                self.assertEqual(game_residency(1, proc), dict(process_rss=4, vram=1, gtt=0))
                read_text = Path.read_text
                def deny_fd7(self, *args, **kwargs):
                    if self.name == '7':
                        raise PermissionError('denied')
                    return read_text(self, *args, **kwargs)
                with patch.object(Path, 'read_text', deny_fd7):
                    self.assertEqual(game_residency(1, proc), dict(process_rss=4))
                (proc / '4/status').unlink()
                self.assertEqual(game_residency(1, proc), dict(vram=1, gtt=0))
                (proc / '4/status').write_text('VmRSS: 4096 kB')
                (proc / '4/fdinfo/6').unlink()
                self.assertEqual(game_residency(1, proc), dict(process_rss=4))
                (proc / '4/fdinfo').rename(proc / '4/gone')
                self.assertEqual(game_residency(1, proc), dict(process_rss=4))

    def test_client_residency_ignores_duplicate_handles_and_missing_counters(self):
        from tools.native.measurement import resident_mib
        info = ('drm-pdev: 0000:01:00.0\ndrm-client-id: 42\n'
                'drm-resident-vram: 1024 KiB\ndrm-resident-gtt: 2048 KiB\n')
        self.assertEqual(resident_mib([info, info]), {'vram': 1, 'gtt': 2})
        self.assertEqual(resident_mib([info, info.replace('01:00', '02:00')]), {'vram': 2, 'gtt': 4})
        self.assertIsNone(resident_mib(['drm-client-id: 42']))
        self.assertIsNone(resident_mib([info.replace('KiB', 'bytes')]))

    def test_startup_audio_uses_first_main_interval_even_when_empty(self):
        from tools.native.measurement import startup_audio
        good = ('Audio stats port 0: 950 buffers/5s (expected 937), max gap 5.80 ms, '
                'min queued 2048 bytes, starved 0\n')
        empty = good.replace('2048 bytes, starved 0', '0 bytes, starved 3')
        result = startup_audio(good.replace('port 0', 'port 8') + empty + good)
        self.assertEqual(result['starved'], 3)
        self.assertEqual(result['min_queue_bytes'], 0)
        self.assertFalse(result['healthy'])
        self.assertTrue(startup_audio(good)['healthy'])
        for invalid in ('', 'Audio stats port 0: invalid\n' + good, good.replace('2048', '-1'),
                        good.replace('950', '0'), good.replace('starved 0', 'starved 2')):
            with self.assertRaises(ValueError):
                startup_audio(invalid)

    def test_audio_ignores_partial_and_separate_ports(self):
        from tools.native.measurement import combat_audio
        setup = ('Runtime: audio backend dummy\nRuntime: audio device 2 ch, 48000 Hz, 1024 frames\n'
                 'Runtime: audio port 0 mono enabled\n'
                 'Runtime: audio port 0 opened (type 0, 8 ch, float, 256 frames, mixed to stereo)\n')
        window = ('Audio stats port 0: 937 buffers/5s (expected 937), max gap 6.31 ms, min queued 128 bytes, starved 0\n'
                  'Audio levels port 0: input rms 0.123000 peak 0.600000, output rms 0.230000 peak 0.500000, downmix clipped 0\n')
        result = combat_audio(setup, window * 2)
        self.assertEqual(result['clipped'], 0)
        for before, after in (('starved 0', 'starved 1'), ('clipped 0', 'clipped 1'),
                              ('128 bytes', '-1 bytes'), ('128 bytes', '1073741824 bytes'),
                              ('937 buffers', '843 buffers'), ('937 buffers', '1031 buffers'),
                              ('expected 937', 'expected 0'), ('6.31 ms', '42.68 ms')):
            with self.subTest(after=after), self.assertRaises(ValueError):
                combat_audio(setup, window + window.replace(before, after))
        for bad in (window, window + window.replace('port 0', 'port 8'),
                    window + window.replace('0.230000', '0.000000')):
            with self.assertRaises(ValueError):
                combat_audio(setup, bad)
        with self.assertRaises(ValueError):
            combat_audio(setup.replace('dummy', 'timer'), window * 2)
