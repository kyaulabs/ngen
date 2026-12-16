"""Replay a bounded, committed encounter prefix after losing both processes."""

from pathlib import Path
import sys
import tempfile

from durable_market import line, send, session
from durable_transfer import Fixture, expect


ACTIONS = ('strike', 'flee', 'logout', 'clock', 'chain', 'handoff', 'trace',
           'out', 'home', 'blocked', 'duel', 'defend', 'drone', 'retired')


def apply(owner, tick, action):
    send(owner, f'{tick} {action}')
    return tuple(map(int, line(owner).split()))


def recover(db, owner, through):
    # The surviving test driver supplies the last acknowledged sequence,
    # independently of what the restarted database returns.
    rows = db.query('SELECT seq, tick, action, receipt FROM police_v1 ORDER BY seq').splitlines()
    if len(rows) != through:
        raise ValueError(f'incomplete encounter log: expected {through}, got {len(rows)}')
    for expected, row in enumerate(rows, 1):
        seq, tick, action, receipt = row.split('|')
        expect(int(seq), expected)
        expect(apply(owner, int(tick), action), tuple(map(int, receipt.split())))


def commit(db, owner, seq, tick, action):
    if action not in ACTIONS:
        raise ValueError('unknown encounter event')
    seq, tick = int(seq), int(tick)
    key = (tick, action)
    prior = db.query(f'SELECT tick, action, receipt FROM police_v1 WHERE seq={seq}')
    if prior:
        saved_tick, saved_action, receipt = prior.split('|')
        expect((int(saved_tick), saved_action), key)
        return tuple(map(int, receipt.split()))
    result = apply(owner, *key)
    receipt = ' '.join(map(str, result))
    # Only the committed row is acknowledged. Discard the native owner on failure.
    db.query(f"INSERT INTO police_v1 VALUES ({seq}, {tick}, '{action}', '{receipt}')")
    return result


def interrupt(db, owner):
    owner.kill()
    expect(owner.wait(timeout=5), -9)
    db.stop()
    db.start()


def create_log(db):
    expect(db.query('SHOW server_version_num'), '180007')
    db.query(f'''CREATE TABLE police_v1 (
        seq integer PRIMARY KEY CHECK (seq BETWEEN 1 AND 16),
        tick bigint NOT NULL CHECK (tick > 0),
        action text NOT NULL CHECK (action IN {ACTIONS}),
        receipt text NOT NULL CHECK (length(receipt) BETWEEN 1 AND 256))''')


def verify(db, probe):
    create_log(db)
    # Cases, dispatch/arrival/closure ticks, both hulls, offender hold, encounter.
    with session((probe,)) as owner:
        first = commit(db, owner, 1, 41, 'strike')
        expect(first, (1, 41, 0, 0, 100, 80, 1, 1))
        commit(db, owner, 2, 41, 'flee')
        commit(db, owner, 3, 42, 'logout')
        expect(commit(db, owner, 4, 340, 'clock'), (1, 41, 0, 0, 100, 80, 1, 2))
        # A speculative advance without a commit must not survive the restart.
        expect(apply(owner, 641, 'clock'), (1, 41, 341, 641, 0, 80, 1, 2))
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 4)
        expect(commit(db, owner, 1, 41, 'strike'), first)
        expect(commit(db, owner, 5, 341, 'clock'), (1, 41, 341, 0, 100, 80, 1, 2))
        expect(commit(db, owner, 6, 521, 'clock'), (1, 41, 341, 0, 40, 80, 1, 2))
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 6)
        expect(commit(db, owner, 7, 640, 'clock'), (1, 41, 341, 0, 20, 80, 1, 2))
        closed = commit(db, owner, 8, 641, 'clock')
        expect(closed, (1, 41, 341, 641, 0, 80, 1, 2))
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 8)
        expect(commit(db, owner, 8, 641, 'clock'), closed)
        expect(commit(db, owner, 9, 5000, 'clock'), closed)
        expect(db.query('SELECT count(*) FROM police_v1'), '9')
    print('Three process/database restarts, one offense at 41, arrival 341, loss 641')

    # Independent scenario. Retry after a handoff, then replay the committed
    # primary while discarding speculative collateral from the previous owner.
    db.query('TRUNCATE police_v1')
    with session((probe,)) as owner:
        order = commit(db, owner, 1, 91, 'chain')
        expect(order, (0, 0, 0, 0, 100, 100, 1, 1))
        commit(db, owner, 2, 91, 'handoff')
        commit(db, owner, 3, 91, 'logout')
        expect(commit(db, owner, 4, 92, 'clock'), (0, 0, 0, 0, 100, 80, 1, 1))
        # Third hull, trace count and harm ticks, then tick/system/actor/victim/cause.
        result = (80, 1, 92, 93, 93, 1, 1, 3, 1)
        expect(apply(owner, 93, 'trace'), result)
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 4)
        expect(commit(db, owner, 1, 91, 'chain'), order)
        expect(commit(db, owner, 5, 93, 'trace'), result)
        interrupt(db, owner)
    with session((probe,)) as owner:
        recover(db, owner, 5)
        expect(commit(db, owner, 5, 93, 'trace'), result)
        expect(commit(db, owner, 6, 693, 'clock'), (1, 93, 393, 693, 0, 80, 1, 1))
        expect(commit(db, owner, 7, 693, 'trace'), result)
    print('Two chain restarts, handoff at 91, primary 92, collateral 93, original actor lost 693')


if __name__ == '__main__':
    native, pg_bin = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix='ngen-police-', dir='/tmp') as root:
        fixture = Fixture(Path(root), None, pg_bin, None)
        fixture.start()
        try:
            verify(fixture, native)
        finally:
            fixture.stop()
