"""Behavioral checks for CPU job selection and revision evidence."""
import contextlib
from pathlib import Path
import subprocess
import tempfile
import unittest

from tools import ci_plan as ci


class Revision(unittest.TestCase):
    def test_promotion_and_manual_runs_do_not_depend_on_path_filters(self):
        with tempfile.TemporaryDirectory() as work:
            def git(*args):
                return subprocess.check_output(['git', '-c', 'user.name=Fixture', '-c',
                                                'user.email=test@example.invalid', *args], cwd=work, text=True).strip()
            git('init', '-q')
            # Build a two-tree fixture using the index, without creating commits.
            path = Path(work) / 'README.md'
            path.write_text('one')
            git('add', '.')
            base = git('write-tree')
            path.write_text('two')
            git('add', '.')
            head = git('write-tree')
            with contextlib.chdir(work):
                self.assertEqual(ci.plan('pull_request', 'develop', base, head), set())
                self.assertEqual(ci.plan('pull_request', 'main', base, head), ci.FULL)
                self.assertEqual(ci.plan('workflow_dispatch', 'develop', base, head), ci.FULL)
                self.assertEqual(ci.plan('push', 'main', base, head), ci.FULL)


class Selection(unittest.TestCase):
    def test_only_prose_avoids_native_work(self):
        self.assertEqual(ci.select(['README.md', 'docs/planning/milestones.md']), set())
        for path in ('docs/evidence/M2/gpu-resources/licenses/vma.txt', 'new.txt', 'conan.lock',
                     'CMakeLists.txt', 'engine/core/values.hpp', '.github/workflows/cpu.yml'):
            with self.subTest(path=path):
                self.assertEqual(ci.select(['README.md', path]), ci.FULL)
        self.assertEqual(ci.select([]), ci.FULL)

    def test_domain_changes_include_consumers_and_combine_without_unrelated_builds(self):
        core = {'core-debug', 'core-release', 'core-asan', 'core-tsan'}
        net = core | {'transport-release'}
        renderer = core | {'renderer-debug', 'renderer-asan'}
        self.assertEqual(ci.select(['benchmarks/fleet/scenario.cpp', 'docs/x.md']), net)
        self.assertEqual(ci.select(['engine/net/replication/channel.hpp', 'server/persistence/ledger.cpp']),
                         net | {'persistence-release'})
        self.assertEqual(ci.select(['shaders/scene.slang']), renderer)
        self.assertEqual(ci.select(['engine/assets/package.hpp']), renderer | {'asset-asan', 'asset-debug'})
        self.assertEqual(ci.select(['engine/physics/world.hpp']), renderer | net |
                         {'flight-asan', 'flight-debug', 'flight-release', 'persistence-release'})
        self.assertEqual(ci.select(['engine/net/transport/session.cpp', 'profiles/linux-asan']), ci.FULL)
