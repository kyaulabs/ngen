"""Behavioral checks for CPU job selection and revision evidence."""
import contextlib
import json
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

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


class Evidence(unittest.TestCase):
    def setUp(self):
        self.repo = 'fixture/ngen'
        self.merge, self.tree, self.base, self.head = [c * 40 for c in 'abcd']
        self.host = 'X64-20261129.29.1'
        self.context = dict(event='push', branch='main', repo=self.repo, revision=self.merge,
                            tree=self.tree, host=self.host, source=self.head, main=self.merge, inputs='locks')
        self.caches = [{'ref': 'refs/heads/main', 'key': f'deps-ubuntu24-{self.host}-clang18-{lane}-locks'}
                       for lane in ci.FULL]
        self.commit = {'sha': self.merge, 'parents': [{'sha': self.base}, {'sha': self.head}],
                       'commit': {'verification': {'verified': True}, 'tree': {'sha': self.tree},
                                  'message': 'chore(release): publish 1.2.3 (#11)\n\nBody'}}
        self.pr = {'merged_at': '2026-12-16T22:56:34Z', 'number': 11,
                   'merge_commit_sha': self.merge, 'user': {'login': 'kyaulabs-bot'},
                   'base': {'ref': 'main'}, 'head': {'repo': {'full_name': self.repo}, 'sha': self.head}}
        self.associated = [self.pr, {'merged_at': None, 'number': 12}]
        self.reviews = [{'user': {'login': 'kyau'}, 'state': 'APPROVED', 'commit_id': self.head}]
        self.run = {'id': 51, 'display_title': 'CPU PR #11', 'head_repository': {'full_name': self.repo}, 'head_sha': self.head,
                    'head_commit': {'tree_id': self.tree}, 'path': '.github/workflows/cpu.yml',
                    'event': 'pull_request', 'status': 'completed', 'conclusion': 'success'}
        self.runs = [self.run]
        proof = ci.stamp(self.tree, self.host, 11, self.base, self.head)
        self.jobs = [{'name': lane, 'conclusion': 'success',
                      'steps': [{'name': 'Native evidence ' + proof, 'conclusion': 'success'}]}
                     for lane in sorted(ci.FULL)]
        self.jobs += [{'name': name, 'conclusion': 'success'} for name in ('plan', 'policy', 'required')]

    def api(self, args, **kwargs):
        self.assertEqual(args[:2], ['gh', 'api'])
        prefix = f'repos/{self.repo}/'
        self.assertTrue(args[2].startswith(prefix))
        path = args[2][len(prefix):].split('?')[0]
        data = {'actions/caches': {'actions_caches': self.caches},
                f'commits/{self.merge}': self.commit, f'commits/{self.merge}/pulls': self.associated,
                'pulls/11/reviews': self.reviews, 'actions/workflows/cpu.yml/runs': {'workflow_runs': self.runs},
                'actions/runs/51/jobs': {'jobs': self.jobs, 'total_count': len(self.jobs)}}
        return json.dumps(data[path])

    def lookup(self):
        with patch('subprocess.check_output', side_effect=self.api):
            return ci.evidence(self.repo, self.merge, 'main', self.tree, self.host, ci.FULL)

    def test_exact_approved_merge_reuses_the_run_that_executed_all_lanes(self):
        self.assertEqual(self.lookup(), 51)

    def test_same_head_across_prs_does_not_mask_the_latest_result_for_this_pr(self):
        self.runs.insert(0, self.run | {'id': 52, 'display_title': 'CPU PR #12', 'conclusion': 'failure'})
        self.assertEqual(self.lookup(), 51)
        self.runs[0]['display_title'] = 'CPU PR #11'
        self.assertIsNone(self.lookup())
        self.runs.clear()
        self.assertIsNone(self.lookup())

    def test_association_is_by_exact_merge_not_title_or_other_open_pr(self):
        self.commit['commit']['message'] = 'Merge pull request #11 from fixture/release/1.2.3'
        self.assertEqual(self.lookup(), 51)
        self.associated.append(self.pr | {'number': 13})
        self.assertIsNone(self.lookup())

    def test_it_is_the_tested_merge_tree_not_the_topic_tree_that_must_match(self):
        self.run['head_commit']['tree_id'] = '0' * 40  # base advanced before testing
        self.assertEqual(self.lookup(), 51)
        stale = ci.stamp('0' * 40, self.host, 11, self.base, self.head)
        self.jobs[0]['steps'][0]['name'] = 'Native evidence ' + stale
        self.assertIsNone(self.lookup())

    def test_reuse_on_push_and_backmerge_but_never_on_release_candidates_or_manual_runs(self):
        with patch('subprocess.check_output', side_effect=self.api):
            def scheduled(**changes):
                return ci.schedule(ci.FULL, **(self.context | changes))
            self.assertEqual(scheduled(), (set(), 51))
            self.assertEqual(scheduled(event='pull_request'), (ci.FULL, None))
            self.assertEqual(scheduled(event='workflow_dispatch'), (ci.FULL, None))
            for event in ('pull_request', 'push'):
                self.assertEqual(scheduled(branch='develop', event=event, revision='0' * 40,
                                           source=self.merge), (set(), 51))
            self.assertEqual(scheduled(branch='develop', event='pull_request'), (ci.FULL, None))

    def test_only_main_seeds_missing_dependency_caches_and_caches_alone_never_pass(self):
        with patch('subprocess.check_output', side_effect=self.api):
            self.caches[0]['ref'] = 'refs/pull/11/merge'
            self.assertEqual(ci.schedule(ci.FULL, **self.context), (ci.FULL, None))
            self.caches[0]['ref'] = 'refs/heads/main'
            self.assertEqual(ci.schedule(ci.FULL, **(self.context | {'inputs': 'new-locks'})), (ci.FULL, None))
            self.jobs.pop(0)
            self.assertEqual(ci.schedule(ci.FULL, **self.context), (ci.FULL, None))

    def test_untrusted_incomplete_or_nonidentical_work_is_not_evidence(self):
        for record, field, invalid in (
                (self.commit['commit']['verification'], 'verified', False),
                (self.commit['commit']['tree'], 'sha', '0' * 40),
                (self.commit['parents'][0], 'sha', '0' * 40),
                (self.pr, 'merged_at', None), (self.pr, 'merge_commit_sha', '0' * 40),
                (self.pr['head']['repo'], 'full_name', 'fork/ngen'),
                (self.reviews[0], 'commit_id', '0' * 40), (self.reviews[0], 'state', 'DISMISSED'),
                (self.run, 'event', 'push'), (self.run, 'head_sha', self.base),
                (self.run, 'conclusion', 'failure'), (self.run, 'path', '.github/workflows/other.yml'),
                (self.run['head_repository'], 'full_name', 'fork/ngen'),
                (self.jobs[-1], 'conclusion', 'skipped'), (self.jobs[0], 'name', 'unrelated'),
                (self.jobs[0]['steps'][0], 'conclusion', 'skipped'), (self.jobs[0], 'steps', [])):
            with self.subTest(field=field, value=invalid), patch.dict(record, {field: invalid}):
                self.assertIsNone(self.lookup())
        self.host = 'different-toolchain'
        self.assertIsNone(self.lookup())

    def test_missing_runs_and_unavailable_or_malformed_api_fall_back_to_execution(self):
        with patch('subprocess.check_output', side_effect=subprocess.TimeoutExpired('gh', 15)):
            self.assertIsNone(ci.evidence(self.repo, self.merge, 'main', self.tree, self.host, ci.FULL))
        with patch('subprocess.check_output', return_value='{}'):
            self.assertIsNone(ci.evidence(self.repo, self.merge, 'main', self.tree, self.host, ci.FULL))


class Selection(unittest.TestCase):
    def test_only_prose_avoids_native_work(self):
        self.assertEqual(ci.select(['README.md', 'docs/planning/milestones.md']), set())
        for path in ('docs/evidence/M2/gpu-resources/licenses/vma.txt', 'new.txt', 'conan.lock',
                     'CMakeLists.txt', 'engine/core/values.hpp', '.github/workflows/cpu.yml'):
            with self.subTest(path=path):
                self.assertEqual(ci.select(['README.md', path]), ci.FULL)
        self.assertEqual(ci.select([]), ci.FULL)

    def test_typical_source_and_regression_pairs_keep_the_same_coverage(self):
        for source, test in [('apps/server/pilot_server.cpp', 'tests/pilot_authority.cpp'),
                             ('apps/server/fighter_authority.cpp', 'tests/fighter.cpp'),
                             ('game/client/prediction/fighter.cpp', 'tests/fighter.cpp'),
                             ('game/client/region_route.hpp', 'tests/region_routing.cpp'),
                             ('tests/region_snapshot.cpp', 'tests/region_probe.hpp'),
                             ('engine/physics/world.cpp', 'tests/physics.cpp'),
                             ('engine/render/scene.cpp', 'tests/render_startup.cpp'),
                             ('tools/assetc/cook.cpp', 'tests/asset_cook.cpp'),
                             ('server/persistence/ledger.cpp', 'tests/durable_transfer.py')]:
            with self.subTest(source=source):
                alone = ci.select([source])
                self.assertNotEqual(alone, ci.FULL)
                self.assertEqual(ci.select([source, test]), alone)

    def test_domain_changes_include_consumers_and_combine_without_unrelated_builds(self):
        core = {'core-debug', 'core-release', 'core-asan', 'core-tsan'}
        net = core | {'transport-release'}
        renderer = core | {'renderer-debug', 'renderer-asan'}
        self.assertEqual(ci.select(['benchmarks/fleet/scenario.cpp', 'docs/x.md']), net)
        self.assertEqual(ci.select(['benchmarks/fleet/support.hpp']), net | {'persistence-release'})
        for path in ('tests/region_fleet.cpp', 'tests/region_boundary.hpp', 'tests/region_trials.py'):
            with self.subTest(path=path):
                self.assertEqual(ci.select([path]), net)
        for path in ('server/persistence/migrations/010_region.sql',
                     'server/persistence/migrations/011_region_snapshot.sql',
                     'tests/region_fence.py', 'tests/region_snapshot.py', 'tests/region_handoff.py'):
            with self.subTest(path=path):
                self.assertEqual(ci.select([path]), net | {'persistence-release'})
        self.assertEqual(ci.select(['engine/net/replication/channel.hpp', 'server/persistence/ledger.cpp']),
                         net | {'persistence-release'})
        self.assertEqual(ci.select(['shaders/scene.slang']), renderer)
        self.assertEqual(ci.select(['engine/assets/package.hpp']), renderer | {'asset-asan', 'asset-debug'})
        self.assertEqual(ci.select(['engine/physics/world.hpp']), renderer | net |
                         {'flight-asan', 'flight-debug', 'flight-release', 'persistence-release'})
        self.assertEqual(ci.select(['engine/net/transport/session.cpp', 'profiles/linux-asan']), ci.FULL)
