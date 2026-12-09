#!/usr/bin/env python3
"""Export or restore a bounded NGEN checkpoint over an explicit local socket."""

import argparse
import os
from pathlib import Path
import re
import stat
import subprocess
import sys


MAX_ARTIFACT = 4 * 1024 * 1024
SCHEMA = 'ngen_ledger_v1'


def identifier(text):
    # A dbname may otherwise be parsed by libpq as a connection string or URI.
    if re.fullmatch(r'[a-z_][a-z0-9_]{0,62}', text) is None:
        raise argparse.ArgumentTypeError('expected a simple PostgreSQL identifier')
    return text


def integer(text):
    if re.fullmatch(r'-?[0-9]{1,19}', text) is None:
        raise argparse.ArgumentTypeError('expected a signed 64-bit integer')
    value = int(text)
    if not -(1 << 63) <= value < 1 << 63:
        raise argparse.ArgumentTypeError('integer is out of range')
    return value


def copy_record(path):
    descriptor = os.open(path, os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW)
    with os.fdopen(descriptor, 'rb') as artifact:
        if not stat.S_ISREG(os.fstat(artifact.fileno()).st_mode):
            raise ValueError('recovery input is not a regular file')
        data = artifact.read(MAX_ARTIFACT + 1)
    if not data or len(data) > MAX_ARTIFACT or b'\0' in data:
        raise ValueError('empty, oversized or invalid recovery artifact')
    # COPY text converts these escapes back into JSON data. An artifact can
    # never terminate COPY or make psql run a command, even with '\\.' in it.
    return (data.replace(b'\\', b'\\\\').replace(b'\n', b'\\n')
            .replace(b'\r', b'\\r').replace(b'\t', b'\\t'))


def command_input(args):
    sql = (b"BEGIN; SET LOCAL lock_timeout = '2s'; SET LOCAL statement_timeout = '10s'; "
           b"SET LOCAL synchronous_commit = on;\n")
    if args.action in ('checkpoint', 'market-checkpoint'):
        pose = ', '.join(map(str, args.pose))
        schema = SCHEMA if args.action == 'checkpoint' else 'ngen_market_v1'
        sql += f'SELECT {schema}.capture_checkpoint({pose});\n'.encode('ascii')
    elif args.action == 'property-checkpoint':
        sql += b'SELECT ngen_property_v1.capture();\n'
    else:
        files = [args.checkpoint, args.tail] if args.action in ('restore', 'market-restore') else [args.checkpoint]
        sql += b'CREATE TEMP TABLE recovery_input (ordinal integer, record jsonb) ON COMMIT DROP;\n'
        sql += b'COPY pg_temp.recovery_input (ordinal, record) FROM STDIN;\n'
        for number, path in enumerate(files, 1):
            sql += str(number).encode('ascii') + b'\t' + copy_record(path) + b'\n'
        sql += b'\\.\n'
        base = '(SELECT record FROM pg_temp.recovery_input WHERE ordinal = 1)'
        suffix = '(SELECT record FROM pg_temp.recovery_input WHERE ordinal = 2)'
        query = {
            'tail': f'{SCHEMA}.capture_tail({base})',
            'restore': f'{SCHEMA}.restore_checkpoint({base}, {suffix})',
            'property-restore': f'ngen_property_v1.restore({base})',
            'market-tail': f'ngen_market_v1.capture_tail({base})',
            'market-restore': f'ngen_market_v1.restore_checkpoint({base}, {suffix})',
        }[args.action]
        sql += f'SELECT {query};\n'.encode('ascii')
    return sql + b'COMMIT;\n'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--psql', type=Path, required=True)
    parser.add_argument('--socket', type=Path, required=True)
    parser.add_argument('--database', type=identifier, required=True)
    parser.add_argument('--role', type=identifier, required=True)
    modes = parser.add_subparsers(dest='action', required=True)
    for prefix in ('', 'market-'):
        modes.add_parser(prefix + 'checkpoint').add_argument('pose', type=integer, nargs=5,
                                                             metavar='TICK/VESSEL/X_MM/Y_MM/Z_MM')
        modes.add_parser(prefix + 'tail').add_argument('checkpoint', type=Path)
        restore = modes.add_parser(prefix + 'restore')
        restore.add_argument('checkpoint', type=Path)
        restore.add_argument('tail', type=Path)
    modes.add_parser('property-checkpoint')
    modes.add_parser('property-restore').add_argument('checkpoint', type=Path)
    args = parser.parse_args()
    try:
        if not args.socket.is_absolute() or ',' in str(args.socket) or not args.socket.is_dir():
            raise ValueError('use an explicit absolute Unix socket directory')
        env = {key: value for key, value in os.environ.items() if not key.startswith('PG')}
        env.update(PGCONNECT_TIMEOUT='3', PGCLIENTENCODING='UTF8')
        command = (args.psql.resolve(), '-XqAtw', '-v', 'ON_ERROR_STOP=1', '-h', args.socket,
                   '-U', args.role, '-d', args.database)
        result = subprocess.run(command, input=command_input(args), capture_output=True,
                                env=env, timeout=20)
        if result.returncode != 0:
            raise ValueError('PostgreSQL rejected recovery or the staging connection failed')
        if not result.stdout or len(result.stdout) > MAX_ARTIFACT:
            raise ValueError('missing or oversized recovery output')
        sys.stdout.buffer.write(result.stdout)
    except (OSError, ValueError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f'ledger recovery: {error}\n')


if __name__ == '__main__':
    main()
