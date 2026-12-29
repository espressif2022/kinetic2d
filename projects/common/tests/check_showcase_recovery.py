"""Check an Iris log from a Showcase built with K2D_SHOWCASE_FAULT_TEST=ON."""
import argparse
from pathlib import Path
import re


def verify(lines, tag):
    # Iris may replay logs from earlier boots. Keep only the current run.
    lines = [line for line in lines if f'{tag}:' in line]
    start = max(i for i, line in enumerate(lines) if 'Catalog loaded:' in line)
    lines = lines[start:]
    skip = next(i for i, line in enumerate(lines) if 'Skipping failing action 1 on model 0' in line)
    fail = next(i for i, line in enumerate(lines) if 'Load 1 failed; keeping model 0' in line)
    manual = next(i for i, line in enumerate(lines) if 'Load 3 failed; keeping model 0' in line)
    assert manual < skip < fail
    assert any('parallax rendered after failed start' in line for line in lines[:manual])
    assert any('same bundle restarted action after failed start' in line for line in lines[fail:])
    if tag == 'RosterApp':
        assert any('same bundle restarted action after failed start (2 -> ' in line
                   and '(2 -> 2)' not in line for line in lines)

    # Restart the current role, then get past the persistently broken next role.
    assert any('Skipping failing action 1 on model 0' in line for line in lines[fail + 1:])
    assert any('Loaded [3/' in line for line in lines[fail + 1:])
    samples = [dict((key, int(value)) for key, value in re.findall(r'(\w+)=(\d+)', line))
               for line in lines if 'LCD DMA' in line]
    last = samples[-1]
    assert last['model_err'] >= 1 and last['action_skip'] >= 2
    assert last['done'] > 0 and last['iris_frames'] > 0
    assert last['iris_timeout'] == last['lock_timeout'] == 0
    assert last['dma_timeout'] == last['submit_err'] == last['sync_err'] == 0
    return last


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tag', choices=['QuickFaceShowcase', 'RosterApp'])
    parser.add_argument('log', type=Path)
    args = parser.parse_args()
    result = verify(args.log.read_text(errors='replace').splitlines(), args.tag)
    assert result['iris_during_load'] > 0, 'No captured frame overlapped a pending model load'
    print(result)
