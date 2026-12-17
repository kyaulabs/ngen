"""Choose CPU foundation jobs. An unknown input requires the complete matrix."""

import json
import os
import re
import subprocess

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
    (('engine/net/', 'game/client/', 'sdk/net/', 'benchmarks/fleet/'), NETWORK),
    (('engine/physics/', 'game/flight/', 'game/travel/', 'game/security/', 'sdk/navigation/'),
     FLIGHT | RENDER | NETWORK | DATABASE),
    (('server/persistence/',), DATABASE),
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
        if path in {'tests/fleet.cpp', 'tests/replication.cpp', 'tests/net_sessions.cpp',
                    'tests/pilot_authority.cpp', 'tests/pilot_prediction.cpp', 'tests/flight_protocol.cpp',
                    'tests/dev_issuer.cpp'}:
            selected.update(NETWORK)
            continue
        for prefixes, jobs in CONSUMERS:
            if path.startswith(prefixes):
                selected.update(jobs)
                break
        else:
            return FULL
    return selected | CORE if selected else set()


def plan(event, branch, base, head):
    if event not in {'pull_request', 'push'} or branch != 'develop':
        return FULL
    if not re.fullmatch('[0-9a-f]{40}', base) or base == '0' * 40:
        return FULL
    changes = subprocess.check_output(['git', 'diff', '--no-renames', '--name-only', '-z', base, head, '--'])
    return select(os.fsdecode(changes).split('\0')[:-1])


if __name__ == '__main__':
    lanes = plan(os.environ['GITHUB_EVENT_NAME'], os.environ['TARGET'], os.environ['BASE'], os.environ['GITHUB_SHA'])
    jobs = [dict(zip(('suite', 'preset'), lane.split('-'))) for lane in sorted(lanes)]
    print('jobs=' + json.dumps(jobs))
