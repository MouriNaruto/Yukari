# SPDX-License-Identifier: MIT
"""Expand the Vulkan 1.0 test plan against the pinned vk-default lists."""

import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import re
import sys


Revision = 'bd3cef040530c66b56a7ad0dbb4d853e44588d5b'
IndexHash = '172a92c1772597de24fc9cb0a53af0e63b6bf70e3eda7f9337d0761a667d4284'
InputHash = 'b9704c9ba6252674b110bc38b96c54afb7151663d1e10cce17b6fdef0f7863c8'
Plan = Path(__file__).resolve().parents[1] / 'Vulkan10.plan'


def Check(Valid, Message):
    if not Valid:
        raise ValueError(Message)


def Inventory(Root, Paths):
    Index = b''.join(Name.encode('ascii') + b'\n' for Name in Paths)
    Check(sha256(Index).hexdigest() == IndexHash, 'Wrong shard index')
    Digest = sha256()
    for Name in Paths:
        Data = (Root / Name).read_bytes().replace(b'\r\n', b'\n')
        Digest.update(Name.encode('ascii') + b'\n')
        Digest.update(Data)
        yield Name, Data.splitlines()
    Check(Digest.hexdigest() == InputHash, 'Wrong vk-default contents')


def Indices(Tokens, Limit):
    Last = 0
    for Token in Tokens:
        Check(re.fullmatch(r'[1-9][0-9]*(?:-[1-9][0-9]*)?', Token),
              'Expected a positive decimal range')
        Bounds = Token.split('-')
        Start = int(Bounds[0])
        End = int(Bounds[-1])
        Check(Last < Start <= End <= Limit, 'Duplicate or invalid range')
        Last = End
        yield from range(Start - 1, End)


def Expand(Root):
    Header, *Lines = Plan.read_text(encoding='ascii').splitlines()
    Commit, Count, Expected = Header.split()
    Check(Commit == Revision, 'Wrong CTS revision')
    Paths = {}
    Current = None
    for Line in Lines:
        if Line.startswith('@'):
            Current = Line[1:]
            Check(Current not in Paths, 'Repeated shard')
            Paths[Current] = []
        else:
            Paths[Current].extend(Line.split())
    Cases = []
    Digest = sha256()
    for Name, Rows in Inventory(Root, Paths):
        for Index in Indices(Paths[Name], len(Rows)):
            Case = Rows[Index]
            Cases.append(Case)
            Digest.update(Case + b'\n')
    Check(len(Cases) == int(Count) == len(set(Cases)), 'Wrong case count')
    Check(Digest.hexdigest() == Expected, 'Wrong case order or membership')
    return Cases


Review = (
    b'dEQP-VK.pipeline.monolithic.cache.pipeline_from_incomplete_get_data.',
    b'dEQP-VK.memory.requirements.core.image.regular_tiling_linear',
    b'dEQP-VK.memory.requirements.core.image.transient_tiling_linear',
)


def Main():
    Parser = argparse.ArgumentParser(description=__doc__)
    Parser.add_argument('root', type=Path)
    Parser.add_argument('--list', action='store_true')
    Parser.add_argument('--review', action='store_true')
    Parser.add_argument('--prefix', default='dEQP-VK')
    Args = Parser.parse_args()
    Check(re.fullmatch(r'dEQP-VK(?:\.[A-Za-z0-9_-]+)*', Args.prefix),
          'Expected a literal case or dot-delimited group')
    Prefix = Args.prefix.encode('ascii')
    Cases = [Case for Case in Expand(Args.root)
             if Case == Prefix or Case.startswith(Prefix + b'.')]
    Pending = [Case for Case in Cases if Case.startswith(Review)]
    if Args.review:
        Cases = Pending
    Check(Cases, 'No matching cases')
    Data = b'\n'.join(Cases) + b'\n'
    if Args.list:
        sys.stdout.buffer.write(Data)
    else:
        Groups = Counter(Case.split(b'.')[1].decode('ascii') for Case in Cases)
        print(json.dumps(dict(Revision=Revision, Count=len(Cases),
                              Sha256=sha256(Data).hexdigest(),
                              ReviewCount=len(Pending), Groups=Groups)))


if __name__ == '__main__':
    Main()
