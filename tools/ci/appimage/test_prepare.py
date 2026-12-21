import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest
import json
import sys
import copy
import os
import contextlib
import io
from unittest.mock import patch

spec = importlib.util.spec_from_file_location('prepare', Path(__file__).with_name('prepare.py'))
prepare = importlib.util.module_from_spec(spec)
spec.loader.exec_module(prepare)


class IntegrityTests(unittest.TestCase):
    def approved_lock_fixture(self):
        lock = json.loads((Path(__file__).with_name('packaging.lock.json')).read_text())
        lock['compiler']['image'] = 'ghcr.io/atrinik/classic-build:1.2.3@sha256:' + 'a' * 64
        return lock

    def test_historical_lock_changes_only_approved_image_and_retains_exact_bytes(self):
        approved_lock = self.approved_lock_fixture()
        image = 'ghcr.io/atrinik/classic-build:1.1.0@sha256:' + 'b' * 64
        historical = copy.deepcopy(approved_lock)
        historical['compiler']['image'] = image
        raw = (json.dumps(historical, indent=7) + '\n\n').encode()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'release-lock.json'
            path.write_bytes(raw)
            selected, selected_bytes = prepare.select_packaging_lock(approved_lock, image, path)
            self.assertEqual(selected, historical)
            self.assertEqual(selected_bytes, raw)
            self.assertNotEqual(approved_lock['compiler']['image'], image)
            with self.assertRaisesRegex(ValueError, 'trusted packaging lock'):
                prepare.select_packaging_lock(approved_lock, image)
            with self.assertRaisesRegex(ValueError, 'differs from --compiler-image'):
                prepare.select_packaging_lock(approved_lock, approved_lock['compiler']['image'], path)
            for section, key, value in (('source', 'url', 'https://example.invalid/other'),
                                        ('defaults', 'runtime', 'libgcc'),
                                        ('notices', 'compiler-rt-LICENSE.TXT', '0' * 64)):
                changed = copy.deepcopy(historical)
                changed['compiler'][section][key] = value
                path.write_text(json.dumps(changed))
                with self.subTest(section=section), self.assertRaisesRegex(ValueError, 'SDK recipe or LLVM cohort'):
                    prepare.select_packaging_lock(approved_lock, image, path)
            changed = copy.deepcopy(historical)
            changed['sources'][0]['url'] = 'https://example.invalid/private-source'
            path.write_text(json.dumps(changed))
            with self.assertRaisesRegex(ValueError, 'SDK recipe or LLVM cohort'):
                prepare.select_packaging_lock(approved_lock, image, path)
            changed = copy.deepcopy(historical)
            changed['schema_version'] = float(changed['schema_version'])
            path.write_text(json.dumps(changed))
            with self.assertRaisesRegex(ValueError, 'SDK recipe or LLVM cohort'):
                prepare.select_packaging_lock(approved_lock, image, path)

    def test_historical_default_argv_and_present_missing_image_fail_closed(self):
        approved_lock = self.approved_lock_fixture()
        image = approved_lock['compiler']['image']
        self.assertEqual(prepare.select_packaging_lock(approved_lock, image), (approved_lock, None))
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'release-lock.json'
            historical = copy.deepcopy(approved_lock)
            del historical['compiler']['image']
            path.write_text(json.dumps(historical))
            with self.assertRaisesRegex(ValueError, 'differs from --compiler-image'):
                prepare.select_packaging_lock(approved_lock, image, path)
            del historical['compiler']
            path.write_text(json.dumps(historical))
            with self.assertRaisesRegex(ValueError, 'supported pre-LLVM recipe'):
                prepare.select_packaging_lock(approved_lock, image, path)

    def test_pre_llvm_recipe_requires_exact_audited_bytes_and_original_image(self):
        approved = self.approved_lock_fixture()
        raw = (Path(__file__).with_name('historical') / 'packaging.lock.json').read_bytes()
        legacy = json.loads(raw)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'legacy-lock.json'
            path.write_bytes(raw)
            self.assertEqual(prepare.select_packaging_lock(approved, prepare.HISTORICAL_IMAGE, path), (legacy, raw))
            with self.assertRaisesRegex(ValueError, 'supported pre-LLVM recipe'):
                prepare.select_packaging_lock(approved, approved['compiler']['image'], path)
            for changed in (raw + b'\n', json.dumps(dict(legacy, notices=[])).encode()):
                path.write_bytes(changed)
                with self.assertRaisesRegex(ValueError, 'supported pre-LLVM recipe'):
                    prepare.select_packaging_lock(approved, prepare.HISTORICAL_IMAGE, path)
            path.write_bytes(raw)
            with patch.object(prepare, 'digest', return_value='0' * 64):
                with self.assertRaisesRegex(ValueError, 'historical producer integrity mismatch'):
                    prepare.select_packaging_lock(approved, prepare.HISTORICAL_IMAGE, path)

    def test_pre_llvm_context_retains_gcc_recipe_and_original_six_key_inputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            historical = Path(__file__).with_name('historical')
            path = historical / 'packaging.lock.json'
            output = root / 'context'
            def materialize(entry, destination, cache):
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(b'fixture')
            args = ['prepare.py', '--output', str(output), '--compiler-image', prepare.HISTORICAL_IMAGE,
                    '--source-packaging-lock', str(path)]
            with patch.object(sys, 'argv', args), patch.object(prepare, 'download', side_effect=materialize):
                prepare.main()
            for name in prepare.HISTORICAL_APPIMAGE_FILES:
                self.assertEqual((output / name).read_bytes(), (historical / name).read_bytes())
            inputs = json.loads((output / 'dependency-inputs.lock.json').read_text())
            self.assertEqual(set(inputs), {'sources', 'tools', 'runtime', 'license_inputs', 'runtime_sources', 'base_image'})
            self.assertFalse((output / 'compiler.py').exists())
            self.assertIn(b'build-essential', (output / 'Dockerfile').read_bytes())
            self.assertIn(b' cc -Wall -Wextra -Werror', (output / 'Dockerfile').read_bytes())

    def test_source_lock_paths_shapes_and_duplicate_keys_fail_before_materialization(self):
        approved_lock = self.approved_lock_fixture()
        image = approved_lock['compiler']['image']
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            path = root / 'source-lock'
            for data in ('[]', '{', 'null', '{"compiler":{},"compiler":{}}', ' ' * (4 * 1024 * 1024 + 1)):
                path.write_text(data)
                with self.subTest(data_length=len(data)), self.assertRaises(ValueError):
                    prepare.select_packaging_lock(approved_lock, image, path)
            alias = root / 'alias'
            alias.symlink_to(path)
            with self.assertRaises(OSError):
                prepare.select_packaging_lock(approved_lock, image, alias)
            fifo = root / 'fifo'
            os.mkfifo(fifo)
            with self.assertRaisesRegex(ValueError, 'bounded regular file'):
                prepare.select_packaging_lock(approved_lock, image, fifo)

    def test_recovery_context_retains_exact_source_lock_bytes_and_current_recipe(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source_lock = json.loads((Path(__file__).with_name('packaging.lock.json')).read_text())
            image = 'ghcr.io/atrinik/classic-build:1.1.0@sha256:' + 'b' * 64
            historical = copy.deepcopy(source_lock)
            historical['compiler']['image'] = image
            raw = (json.dumps(historical, sort_keys=True, indent=7) + '\n\n').encode()
            source_lock_path = root / 'release-lock.json'
            source_lock_path.write_bytes(raw)
            output = root / 'context'
            def materialize(entry, destination, cache):
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(b'fixture')
            args = ['prepare.py', '--output', str(output), '--compiler-image', image,
                    '--source-packaging-lock', str(source_lock_path)]
            with patch.object(sys, 'argv', args), patch.object(prepare, 'download', side_effect=materialize):
                prepare.main()
            self.assertEqual((output / 'packaging.lock.json').read_bytes(), raw)
            staged = json.loads((output / 'packaging.lock.json').read_text())
            self.assertEqual({key: value for key, value in staged.items() if key != 'compiler'},
                             {key: value for key, value in source_lock.items() if key != 'compiler'})
            self.assertEqual(json.loads((output / 'dependency-inputs.lock.json').read_text())['compiler'], historical['compiler'])
            self.assertIn(f'FROM {image} AS compiler', (output / 'Dockerfile').read_text())

    def test_changed_release_url_is_rejected_before_download_or_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source_lock = json.loads((Path(__file__).with_name('packaging.lock.json')).read_text())
            image = 'ghcr.io/atrinik/classic-build:1.1.0@sha256:' + 'b' * 64
            source_lock['compiler']['image'] = image
            source_lock['sources'][0]['url'] = 'https://example.invalid/private-source'
            path = root / 'release-lock.json'
            path.write_text(json.dumps(source_lock))
            output = root / 'context'
            args = ['prepare.py', '--output', str(output), '--compiler-image', image,
                    '--source-packaging-lock', str(path)]
            with patch.object(sys, 'argv', args), patch.object(prepare, 'download') as download, contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as rejected:
                    prepare.main()
            self.assertEqual(rejected.exception.code, 2)
            download.assert_not_called()
            self.assertFalse(output.exists())

    def test_context_embeds_the_exact_immutable_compiler_cohort(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source_lock = json.loads((Path(__file__).with_name('packaging.lock.json')).read_text())
            image = source_lock['compiler'].get('image') or 'ghcr.io/atrinik/classic-build:1.2.3@sha256:' + 'a' * 64
            def materialize(entry, destination, cache):
                destination.parent.mkdir(parents=True, exist_ok=True)
                destination.write_bytes(b'fixture')
            with patch.object(sys, 'argv', ['prepare.py', '--output', directory, '--compiler-image', image]), patch.object(prepare, 'download', side_effect=materialize):
                prepare.main()
            staged_lock = json.loads((root / 'dependency-inputs.lock.json').read_text())
            self.assertEqual(staged_lock['compiler'], source_lock['compiler'])
            self.assertIn(f'FROM {image} AS compiler', (root / 'Dockerfile').read_text())
            self.assertEqual((root / 'compiler-image.txt').read_text(), image + '\n')
            self.assertEqual((root / 'compiler.py').read_bytes(), (Path(__file__).with_name('compiler.py')).read_bytes())

    def test_corrupt_cache_fails_without_network_or_output(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            sha = '0' * 64
            (root / sha).write_bytes(b'corrupt')
            with patch.object(prepare.urllib.request, 'urlopen') as network:
                with self.assertRaisesRegex(ValueError, 'corrupt cached input'):
                    prepare.download({'name': 'fixture', 'sha256': sha, 'url': 'https://example.invalid'}, root / 'output', root)
                network.assert_not_called()
                self.assertFalse((root / 'output').exists())

    def fetch_fixture(self, responses, body=b'good', fallbacks=()):
        """Download one fixture whose origin and fallbacks answer from responses."""
        sha = hashlib.sha256(body).hexdigest()
        requested = []

        def urlopen(url, timeout):
            self.assertEqual(timeout, prepare.DOWNLOAD_STALL_SECONDS)
            requested.append(url)
            response = responses.pop(0)
            if isinstance(response, Exception):
                raise response
            return io.BytesIO(response)

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            cache = root / 'cache'
            cache.mkdir()
            errors = io.StringIO()
            with patch.object(prepare.urllib.request, 'urlopen', side_effect=urlopen), \
                    patch.object(prepare.time, 'sleep') as sleep, \
                    patch.object(prepare, 'FALLBACK_URLS', {sha: fallbacks}), \
                    contextlib.redirect_stderr(errors):
                try:
                    prepare.download({'name': 'fixture', 'sha256': sha, 'url': 'https://origin.invalid'},
                                     root / 'output', cache)
                    self.assertEqual((root / 'output').read_bytes(), body)
                    self.assertEqual([path.name for path in cache.iterdir()], [sha])
                except ValueError:
                    self.assertFalse((root / 'output').exists())
                    self.assertEqual(list(cache.iterdir()), [])
                    raise
        return requested, sleep.call_count, errors.getvalue()

    def test_wrong_download_never_enters_cache(self):
        with self.assertRaisesRegex(ValueError, 'SHA256 mismatch'):
            self.fetch_fixture([b'wrong'] * prepare.DOWNLOAD_ROUNDS)

    def test_transient_download_failures_are_retried_and_named(self):
        for failure in (TimeoutError('timed out'), prepare.http.client.IncompleteRead(b''), b'truncated'):
            with self.subTest(failure=failure):
                requested, sleeps, errors = self.fetch_fixture([failure, b'good'])
                self.assertEqual(requested, ['https://origin.invalid'] * 2)
                self.assertEqual(sleeps, 1)
                self.assertIn('fixture: attempt 1/3 from https://origin.invalid failed', errors)

    def test_stalled_origin_uses_the_fallback_before_waiting(self):
        requested, sleeps, _ = self.fetch_fixture(
            [TimeoutError('timed out'), b'good'], fallbacks=('https://fallback.invalid',))
        self.assertEqual(requested, ['https://origin.invalid', 'https://fallback.invalid'])
        self.assertEqual(sleeps, 0)

    def test_persistent_download_failure_is_bounded(self):
        # One spare response shows that the retries stop on their own.
        responses = [TimeoutError('timed out')] * (prepare.DOWNLOAD_ROUNDS + 1)
        with self.assertRaisesRegex(ValueError, 'could not download fixture: timed out'):
            self.fetch_fixture(responses)
        self.assertEqual(len(responses), 1)

    def test_slow_trickle_exceeds_the_transfer_deadline(self):
        class Trickle(io.BytesIO):
            def read(self, size=-1):
                raise AssertionError('read waits for a full chunk and hides a trickle')

            def read1(self, size=-1):
                clock[0] += prepare.DOWNLOAD_STALL_SECONDS - 1
                return b'x'

        clock = [0]
        with tempfile.TemporaryDirectory() as directory:
            with patch.object(prepare.urllib.request, 'urlopen', return_value=Trickle()), \
                    patch.object(prepare.time, 'monotonic', side_effect=lambda: clock[0]):
                with self.assertRaisesRegex(TimeoutError, 'transfer exceeded'):
                    prepare.fetch('https://origin.invalid', Path(directory) / 'output')
        self.assertLessEqual(clock[0], prepare.DOWNLOAD_TOTAL_SECONDS + prepare.DOWNLOAD_STALL_SECONDS)

    def test_fallbacks_cover_only_locked_inputs(self):
        root = Path(__file__).parent
        locks = [json.loads((root / name).read_text())
                 for name in ('packaging.lock.json', 'historical/packaging.lock.json')]
        locked = {entry['sha256'] for lock in locks
                  for key in ('sources', 'runtime_sources', 'bootstrap') for entry in lock[key]}
        self.assertLessEqual(set(prepare.FALLBACK_URLS), locked)


if __name__ == '__main__':
    unittest.main()
