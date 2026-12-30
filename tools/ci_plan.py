"""Choose CPU foundation jobs. An unknown input requires the complete matrix."""

import hashlib
import json
import os
import re
import subprocess
import sys

CORE = {'core-debug', 'core-release', 'core-asan', 'core-tsan'}
FLIGHT = {'flight-debug', 'flight-release', 'flight-asan'}
RENDER = {'renderer-debug', 'renderer-asan'}
ASSETS = {'asset-debug', 'asset-asan'}
NETWORK = {'transport-release'}
DATABASE = {'persistence-release'}
FULL = CORE | FLIGHT | RENDER | ASSETS | NETWORK | DATABASE


# A package reader is compiled by both asset tools and the renderer. Physics
# also feeds the SDK, network prediction and the database restart probes.
CONSUMERS = (
    (('engine/assets/', 'engine/tools/'), ASSETS | RENDER),
    (('tools/assetc/', 'apps/creator_player/'), ASSETS),
    (('engine/render/', 'engine/audio/', 'shaders/', 'apps/flight_demo/', 'apps/scene_probe/',
      'apps/scene_workload/', 'apps/render_probe/', 'apps/resource_probe/', 'apps/probe/',
      'apps/inspector_probe/', 'tools/brandc/', 'tools/shaderc/'), RENDER),
    (('benchmarks/fleet/support.hpp',), NETWORK | DATABASE),
    (('engine/net/', 'game/client/', 'sdk/net/', 'benchmarks/fleet/'), NETWORK),
    (('engine/physics/', 'game/flight/', 'game/travel/', 'game/security/', 'sdk/navigation/'),
     FLIGHT | RENDER | NETWORK | DATABASE),
    (('server/persistence/migrations/',), DATABASE | NETWORK),
    (('server/persistence/',), DATABASE),
)


# Keep a source change plus its regression on the same path. Unlisted files
# (including shared test helpers) deliberately widen the run to every suite.
FILES = (
    ({'tests/region_fence.py', 'tests/region_snapshot.py', 'tests/region_handoff.py'}, NETWORK | DATABASE),
    ({'apps/server/pilot_authority.cpp', 'apps/server/pilot_authority.hpp',
      'apps/server/pilot_server.cpp', 'apps/server/pilot_server.hpp', 'tests/fleet.cpp',
      'apps/server/fighter_authority.cpp', 'apps/server/fighter_authority.hpp', 'tests/fighter.cpp',
      'tests/region_fleet.cpp', 'tests/region_snapshot.cpp', 'tests/region_routing.cpp', 'tests/region_probe.hpp',
      'tests/region_boundary.hpp', 'tests/region_trials.py',
      'tests/replication.cpp', 'tests/net_sessions.cpp', 'tests/pilot_authority.cpp',
      'tests/pilot_prediction.cpp', 'tests/flight_protocol.cpp', 'tests/dev_issuer.cpp'}, NETWORK),
    ({'tests/physics.cpp', 'tests/flight.cpp', 'tests/flight_camera.cpp', 'tests/flight_input.cpp',
      'tests/travel.cpp', 'tests/encounter.cpp', 'tests/factory_activation.cpp'}, FLIGHT | RENDER),
    ({'tests/render_startup.cpp', 'tests/render_surface.cpp', 'tests/render_environment.cpp',
      'tests/shader_gpu.cpp', 'tests/shader_layout.cpp', 'tests/shaders.py', 'tests/flight_hud.cpp',
      'tests/flight_scene.cpp', 'tests/flight_performance.cpp', 'tests/audio_mixer.cpp',
      'tests/audio_output.cpp', 'tests/workload.cpp', 'tests/inspector.cpp'}, RENDER),
    ({'tests/asset_import.cpp', 'tests/asset_cook.cpp', 'tests/asset_cli.py',
      'tests/asset_cooking.py', 'tests/asset_probe_failure.cpp'}, ASSETS),
    ({'tests/assets.cpp', 'tests/reload.cpp'}, ASSETS | RENDER),
    ({'tests/durable_transfer.py', 'tests/durable_transfer.cpp', 'tests/durable_market.py',
      'tests/durable_property.py', 'tests/durable_wrecks.py', 'tests/economy_pitr.py',
      'tests/economy_worker.cpp', 'tests/economy_worker.py', 'tests/economy_corpus.py',
      'tests/economy_latency.py', 'tests/economy_latency.cpp', 'tests/economy_faults.py',
      'tests/sector_contest.py', 'tests/portable_recovery.py', 'tests/security_replay.py',
      'tests/police_restart.py', 'tests/market_recovery.py', 'tests/offline_manufacturing.py',
      'tests/faction_outpost.py', 'tests/factory_activation.py', 'tools/ledger_recovery.py'}, DATABASE),
)


def select(paths):
    if not paths:
        return FULL
    selected = set()
    for path in paths:
        if path in {'README.md', 'CONTRIBUTING.md', 'CHANGELOG.md', 'CODE_OF_CONDUCT.md'}:
            continue
        if path.startswith('docs/') and path.endswith('.md'):
            continue
        jobs = next((jobs for prefixes, jobs in CONSUMERS if path.startswith(prefixes)), None)
        if jobs is None:
            jobs = next((jobs for files, jobs in FILES if path in files), None)
        if jobs is None:
            return FULL
        selected.update(jobs)
    return selected | CORE if selected else set()


def plan(event, branch, base, head):
    if event not in {'pull_request', 'push'} or branch != 'develop':
        return FULL
    if not re.fullmatch('[0-9a-f]{40}', base) or base == '0' * 40:
        return FULL
    changes = subprocess.check_output(['git', 'diff', '--no-renames', '--name-only', '-z', base, head, '--'])
    return select(os.fsdecode(changes).split('\0')[:-1])


def stamp(tree, host, number, base, head):
    # The tree includes workflows, toolchain pins, profiles, recipes and locks.
    fields = f'{tree}:{host}:{number}:{base}:{head}'
    return hashlib.sha256(fields.encode()).hexdigest()


def api(repo, path):
    return json.loads(subprocess.check_output(['gh', 'api', f'repos/{repo}/{path}'], timeout=15))


def evidence(repo, merge, branch, tree, host, lanes):
    """Only trust actual executions on an approved, merged PR in this repository."""
    try:
        return verified_run(repo, merge, branch, tree, host, lanes)
    except (OSError, subprocess.SubprocessError, KeyError, IndexError, ValueError, TypeError, AttributeError):
        print('Prior run unavailable; scheduling native work.', file=sys.stderr)
        return None


def verified_run(repo, merge, branch, tree, host, lanes):
    revision = api(repo, 'commits/' + merge)
    commit = revision['commit']
    if (revision['sha'] != merge or commit['verification']['verified'] is not True
            or commit['tree']['sha'] != tree or len(revision['parents']) != 2):
        return None
    base, head = (parent['sha'] for parent in revision['parents'])
    associated = api(repo, f'commits/{merge}/pulls?per_page=100')
    matches = [pr for pr in associated if pr['merged_at'] and pr['merge_commit_sha'] == merge]
    if len(associated) >= 100 or len(matches) != 1:
        return None
    pr = matches[0]
    if (pr['base']['ref'] != branch
            or pr['user']['login'] != 'kyaulabs-bot' or pr['head']['sha'] != head
            or pr['head']['repo']['full_name'] != repo):
        return None
    reviews = api(repo, f"pulls/{pr['number']}/reviews?per_page=100")
    decisions = [r for r in reviews if r['user']['login'] == 'kyau' and r['state'] != 'COMMENTED']
    if (len(reviews) >= 100 or not decisions or decisions[-1]['state'] != 'APPROVED'
            or decisions[-1]['commit_id'] != head):
        return None
    runs = api(repo, f'actions/workflows/cpu.yml/runs?event=pull_request&head_sha={head}')
    # The API may omit pull_requests, and one head can serve several PRs.
    # The workflow's run name only disambiguates; every lane still needs proof.
    title = f"CPU PR #{pr['number']}"
    run = next((r for r in runs['workflow_runs'] if r['display_title'] == title), None)
    if not run:
        return None
    if (run['path'] != '.github/workflows/cpu.yml' or run['event'] != 'pull_request'
            or run['head_repository']['full_name'] != repo or run['head_sha'] != head
            or run['status'] != 'completed' or run['conclusion'] != 'success'):
        return None
    result = api(repo, f"actions/runs/{run['id']}/jobs?per_page=100")
    jobs = {job['name']: job for job in result['jobs'] if job['conclusion'] == 'success'}
    if len(jobs) != result['total_count'] or not {'plan', 'policy', 'required'} <= jobs.keys():
        return None
    # The run's head_commit describes the topic, not the tested merge tree.
    proof = 'Native evidence ' + stamp(tree, host, pr['number'], base, head)
    if all(lane in jobs and any(step['name'] == proof and step['conclusion'] == 'success'
                                for step in jobs[lane]['steps']) for lane in lanes):
        return run['id']
    return None


def warm(repo, host, inputs, lanes):
    # PR caches are scoped to the merge ref. Bootstrap the default branch when
    # the runner image or dependencies change so subsequent PRs can restore them.
    prefix = f'deps-ubuntu24-{host}-clang18-'
    try:
        response = api(repo, f'actions/caches?ref=refs/heads/main&key={prefix}&per_page=100')
        keys = {item['key'] for item in response['actions_caches'] if item['ref'] == 'refs/heads/main'}
        return all(f'{prefix}{lane}-{inputs}' in keys for lane in lanes)
    except (OSError, subprocess.SubprocessError, KeyError, ValueError, TypeError):
        return False


def schedule(lanes, *, event, branch, repo, revision, tree, host, source, main, inputs):
    if not lanes or event not in {'push', 'pull_request'} or not host or not source:
        return lanes, None
    if branch == 'main' and event == 'push' and not warm(repo, host, inputs, lanes):
        return lanes, None
    if branch == 'develop' and source == main:
        # Recheck the original release PR, not another job that also reused work.
        revision, branch, lanes = main, 'main', FULL
    elif event != 'push' or branch not in {'main', 'develop'}:
        return lanes, None
    run = evidence(repo, revision, branch, tree, host, lanes)
    return (set(), run) if run else (lanes, None)


def main():
    event, branch, base = os.environ['GITHUB_EVENT_NAME'], os.environ['TARGET'], os.environ['BASE']
    revision, tree, *parents = subprocess.check_output(
        ['git', 'show', '-s', '--format=%H %T %P', 'HEAD'], text=True).split()
    if revision != os.environ['GITHUB_SHA']:
        raise ValueError('checkout does not match the triggering revision')
    host = os.environ['RUNNER_ARCH'] + '-' + os.environ['ImageVersion']
    lanes = plan(event, branch, base, revision)
    run, proof = None, ''
    if len(parents) == 2 and parents[0] == base:
        if event == 'pull_request':
            proof = stamp(tree, host, os.environ['NUMBER'], *parents)
        if event == 'push' or os.environ.get('BACKMERGE') == 'true':
            target = subprocess.check_output(['git', 'rev-parse', 'origin/main'], text=True).strip()
            lanes, run = schedule(lanes, event=event, branch=branch, repo=os.environ['GITHUB_REPOSITORY'],
                                  revision=revision, tree=tree, host=host, source=parents[1],
                                  main=target, inputs=os.environ['INPUTS'])
    jobs = [dict(zip(('suite', 'preset'), lane.split('-'))) for lane in sorted(lanes)]
    print('jobs=' + json.dumps(jobs))
    print('proof=' + proof)
    print('host=' + host)
    with open(os.environ['GITHUB_STEP_SUMMARY'], 'a', encoding='utf-8') as summary:
        print(f'Checked tree `{tree}` on `{host}`. Revision policy runs independently.', file=summary)
        if run:
            print(f'Native checks verified from approved PR run `{run}`.', file=summary)
        elif lanes:
            print('Executing: ' + ', '.join(sorted(lanes)), file=summary)
        else:
            print('Documentation only; no native checks selected.', file=summary)


if __name__ == '__main__':
    main()
