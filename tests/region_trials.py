"""B8: independent two-pilot flights against one advancing private registry per run."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import random
import select
import shutil
import struct
import sys
from time import monotonic_ns

from durable_market import line, send
from durable_transfer import expect
from economy_corpus import connection, invoke
from region_fence import request
from region_handoff import OWNER, decide, exercise, prepare, process
from region_snapshot import publish, read_exact


MOVES = ('source-after', 'destination-after', 'paused', 'waiting', 'partition',
         'duplicate', 'opposite', 'lost-publication', 'lost-decision', 'held-grant')
ABORTS = ('cut-loss', 'unavailable', 'source-before', 'destination-before')
RESTART = ('cut-loss', 'source-before', 'destination-after')


def schedule(number):
    if not number:
        return ['healthy', *MOVES, *ABORTS, 'dense']
    rng = random.Random(80627 + number)
    # Three warmed runs, 10,000 faulted moves. Count cancellations separately.
    cases = ['warm'] * 10 + ['healthy'] * 100 + ['dense'] * 10
    for _ in range(334 if number == 1 else 333):
        block = [*MOVES, *ABORTS]
        rng.shuffle(block)
        cases.extend(block)
    return cases


def query(client, sql):
    send(client, sql + ';')
    return line(client)


def write(child, data):
    child.stdin.write(data)
    child.stdin.flush()


def interrupt(child, command):
    write(child, command)
    expect(read_exact(child, 1), command)


def wait_blocked(reader, login):
    locked = ("SELECT count(*) FROM pg_stat_activity WHERE wait_event_type='Lock' "
              f"AND usename='{login}' AND cardinality(pg_blocking_pids(pid))>0")
    limit = monotonic_ns() + 1000000000
    while query(reader, locked) != '1':
        if monotonic_ns() > limit:
            raise AssertionError(f'{login} did not block on the decision')


def discard_reply(client, statement, reader, observation, expected):
    # Close without reading the reply. Caller retries the original request.
    with connection(client.args) as lost:
        send(lost, statement + ';')
        limit = monotonic_ns() + 2000000000
        while query(reader, observation) != expected:
            if monotonic_ns() > limit:
                raise AssertionError('commit not observed')


def reward(worker, epoch):
    # A new live ship before each independent flight. The old wreck is the
    # only entitlement, not a synthetic credit grant.
    op = 100000 + 10 * epoch
    for offset, action in enumerate(('lock', 'destroy', 'recover')):
        result = invoke(worker, request(epoch, op + offset, 3, action, epoch))
        expect(result['status'], 'ok')
    claim = (op + 3, 3, 'salvage', epoch + 1, epoch)
    receipt = invoke(worker, request(epoch, *claim))
    expect((receipt['status'], receipt['units']), ('ok', 2))
    return claim, receipt


def reconcile(reader, workers, writer, epoch, claim, receipt, cargo):
    winner = workers[writer]
    for login, worker in workers.items():
        for operation in (cargo, claim):
            expect(invoke(worker, request(epoch, *operation))['status'], 'stale')
            if login != writer:
                expect(invoke(worker, request(epoch + 1, *operation))['status'], 'stale')
    expect(invoke(winner, request(epoch + 1, *claim)), receipt)
    current = request(epoch + 1, *cargo)
    posted = invoke(winner, current)
    expect(posted['status'], 'ok')
    expect(invoke(winner, current), posted)
    stock = query(reader, "SELECT string_agg(concat_ws(':',generation,state,station,vessel),',' "
                  'ORDER BY actor) FROM ngen_lifecycle_v1.ship JOIN ngen_market_v1.inventory USING(actor)')
    expect(stock, f'1:live:{2 + epoch % 2}:{1 - epoch % 2},{epoch + 1}:live:5:2')


def store(child, reader, worker, epoch, key, fault):
    digest = read_exact(child, 32)
    quiesced = monotonic_ns()
    payload = read_exact(child, 8802)
    expect(sha256(payload).digest(), digest)
    expect(struct.unpack_from('<3Q', payload, 4), (7, epoch, key))
    statement = publish(payload, digest, epoch=epoch, transfer=key)
    if fault == 'lost-publication':
        discard_reply(worker, statement, reader,
                      f'SELECT count(*) FROM ngen_region_v1.snapshot WHERE transfer={key}', '1')
    expect(query(worker, statement), 'stored')
    row = query(reader, "SELECT encode(payload,'hex') FROM ngen_region_v1.snapshot "
                f"WHERE region=7 AND epoch={epoch} AND transfer={key} AND tick=3 "
                f"AND digest=decode('{digest.hex()}','hex')")
    stored = bytes.fromhex(row)
    expect(stored == payload, True)
    verified = monotonic_ns()
    write(child, digest + stored)
    expect(read_exact(child, 1), b'U' if fault == 'unavailable' else b'L')
    interrupt(child, b'P')
    return digest, quiesced, verified, len(stored)


def commit(child, reader, coordinator, old, source, epoch, digest, delayed, fault):
    key = epoch + 80
    expect(query(reader, OWNER), f'{source}|{epoch}')
    move = fault not in ABORTS
    writer = ('south' if source == 'north' else 'north') if move else source
    choice = decide(digest, move, epoch=epoch, transfer=key)
    abort = decide(digest, False, epoch=epoch, transfer=key)
    if fault == 'destination-before':
        interrupt(child, b'D')
    elif fault == 'source-before':
        pending = decide(digest, True, epoch=epoch, transfer=key)
        expect(query(coordinator, 'BEGIN; ' + pending), 'destination')
        interrupt(child, b'K')
        expect(query(reader, OWNER), f'{source}|{epoch}')
        expect(query(coordinator, 'ROLLBACK; SELECT 1'), '1')
    elif fault == 'paused':
        interrupt(child, b'S')

    if fault == 'waiting':
        expect(query(coordinator, 'BEGIN; ' + choice), 'destination')
        expect(query(reader, OWNER), f'{source}|{epoch}')
        send(old, delayed + ';')
        wait_blocked(reader, source)
        expect(query(coordinator, 'COMMIT; SELECT 1'), '1')
        expect(json.loads(line(old))['status'], 'stale')
    elif fault == 'opposite':
        with connection(coordinator.args) as retry:
            expect(query(coordinator, 'BEGIN; ' + choice), 'destination')
            send(retry, abort + ';')
            wait_blocked(reader, 'coordinator')
            expect(query(coordinator, 'COMMIT; SELECT 1'), '1')
            expect(line(retry), 'stale')
    else:
        if fault == 'lost-decision':
            discard_reply(coordinator, choice, reader, OWNER, f'{writer}|{epoch + 1}')
        expect(query(coordinator, choice), 'destination' if move else 'source')
    if fault == 'source-after':
        interrupt(child, b'K')
    elif fault == 'destination-after':
        interrupt(child, b'D')
    elif fault == 'paused':
        interrupt(child, b'C')
        expect(invoke(old, delayed)['status'], 'stale')
    elif fault == 'duplicate':
        expect(query(coordinator, choice), 'destination')
        expect(query(coordinator, abort), 'stale')

    # Only an independent committed observation releases the selected writer.
    expect(query(reader, OWNER + f" AND transfer={key} AND acknowledgement=decode('{digest.hex()}','hex')"),
           f'{writer}|{epoch + 1}')
    decided = monotonic_ns()
    if fault == 'held-grant':
        expect(invoke(old, delayed)['status'], 'stale')
        expect(select.select([child.stdout], [], [], 0.1)[0], [])
        expect(child.poll(), None)
        expect(query(reader, OWNER), f'{writer}|{epoch + 1}')
    command = b'.'
    if fault in RESTART:
        recovered = bytes.fromhex(query(reader, "SELECT encode(payload,'hex') "
                                        f'FROM ngen_region_v1.snapshot WHERE transfer={key}'))
        expect(sha256(recovered).digest(), digest)
        command = b'R' + recovered
    grant = writer[0].encode() + struct.pack('<Q', epoch + 1) + digest
    write(child, command + grant)
    expect(read_exact(child, 1), b'A')
    if fault == 'duplicate':
        # No hint in the original grant. Retry after both clients applied tick 4.
        write(child, grant)
        expect(read_exact(child, 1), b'=')
    output, _ = child.communicate(timeout=15)
    expect(child.returncode, 0)
    resumed_tick, *trace = output.splitlines()
    expect(resumed_tick, b'resumed 4')
    expect(len(trace), 91 if fault == 'dense' else 1)
    return writer, decided, trace


def check_fleet(epoch, trace, start, delivered, out):
    fleet = [list(map(int, row.split())) for row in trace]
    expect(fleet[0][2] < start and delivered < fleet[-1][2], True)
    for step, sample in enumerate(fleet, 1):
        tick, began, end, deadline, sweeps, hits, misses, views, drained = sample
        expect(tick, step * 2)
        expect(began < end and deadline > 0, True)
        expect((sweeps, views), (10000 * tick, 32 * (tick // 15)))
        print(epoch, *sample, sep=',', file=out)
    expect(drained, hits + misses + 10000)
    out.flush()


def trial(probe, reader, coordinator, workers, epoch, source, fault, out):
    destination = 'south' if source == 'north' else 'north'
    key = epoch + 80
    claim, receipt = reward(workers[source], epoch)
    cargo = (claim[0] + 1, 1, 'deposit' if epoch % 2 else 'withdraw', 1, 1)
    delayed = request(epoch, *cargo)
    if epoch != 1:
        expect(query(reader, 'INSERT INTO ngen_region_v1.handoff VALUES '
                     f"({key},7,{epoch},'{source}','{destination}') RETURNING transfer"), str(key))
    with process(probe, '--trial') as child:
        mode = {'partition': 1, 'unavailable': 2, 'dense': 3, 'cut-loss': 4}.get(fault, 0)
        write(child, struct.pack('<cQB', source[0].encode(), epoch, mode))
        digest, quiesced, verified, size = store(child, reader, workers[source], epoch, key, fault)
        writer, decided, trace = commit(child, reader, coordinator, workers[source], source,
                                        epoch, digest, delayed, fault)
    start, resumed, delivered, *samples = map(int, trace[0].split())
    expect(samples[4:7], [1, 80, 80])
    expect(min(samples[:4]) > 0, True)
    expect(len(samples[7:]), 2)
    for first_frame in samples[7:]:
        expect(start < first_frame < resumed, True)
    expect(start < quiesced < verified < decided < resumed <= delivered, True)
    if fault == 'dense':
        check_fleet(epoch, trace[1:], start, delivered, out)
    reconcile(reader, workers, writer, epoch, claim, receipt, cargo)
    print(epoch, fault, source, writer, key, digest.hex(), size, start, quiesced, verified,
          decided, resumed, delivered, *samples, sep=',', flush=True)
    return writer


def run(db, migrations, probe, number, out):
    _, north, south, admin = prepare(db, migrations)
    cases = schedule(number)
    print('epoch,case,source,writer,transfer,digest,bytes,start_ns,digest_seen_ns,verified_ns,owner_seen_ns,'
          'resumed_ns,delivered_ns,frames1,gap1_ns,frames3,gap3_ns,cause,rival_hull,bystander_hull,'
          'first_frame1_ns,first_frame3_ns', flush=True)
    print('epoch,tick,start_ns,end_ns,deadline_ns,sweeps,hits,misses,views,drained', file=out)
    with connection(db.prefix) as reader, connection(admin) as coordinator, \
            connection(north) as a, connection(south) as b:
        writer = 'north'
        for epoch, fault in enumerate(cases, 1):
            if epoch % 100 == 1 and shutil.disk_usage(db.data).free < 512 * 2**20:
                raise AssertionError('less than 512 MiB database space remaining')
            writer = trial(probe, reader, coordinator, {'north': a, 'south': b}, epoch, writer, fault, out)
        count = len(cases)
        expect(query(reader, OWNER), f'{writer}|{count + 1}')
        expect(query(reader, 'SELECT count(*) FROM ngen_region_v1.snapshot'), str(count))
        expect(query(reader, 'SELECT count(*) FROM ngen_lifecycle_v1.history'), str(4 * count))
        expect(query(reader, 'SELECT count(*) FROM ngen_market_v1.history'), str(count + 1))
        expect(query(reader, 'SELECT count(*), sum(units) FROM ngen_lifecycle_v1.wreck'), f'{count}|0')
        expect(query(reader, 'SELECT count(*) FROM ngen_region_v1.member WHERE admitted IS NOT NULL'), '0')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pg_bin', type=Path)
    parser.add_argument('migrations', type=Path)
    parser.add_argument('probe', type=Path)
    parser.add_argument('--run', type=int, choices=(1, 2, 3), help='reserved acceptance pass; default: smoke')
    parser.add_argument('--work', type=Path, help='existing private directory on the measured filesystem')
    args = parser.parse_args()
    if args.run and not args.work:
        parser.error('use --work for database storage and fleet traces')
    directory = args.work.resolve() if args.work else Path('/tmp')
    if args.work:
        with (directory / 'fleet.csv').open('x', encoding='ascii') as trace:
            exercise(args.pg_bin, args.migrations, run, args.probe, args.run, trace, directory=directory)
    else:
        exercise(args.pg_bin, args.migrations, run, args.probe, args.run, sys.stderr)
