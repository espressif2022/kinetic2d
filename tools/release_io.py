"""Filesystem primitives shared by host-side asset builders."""
from contextlib import contextmanager
import os
from pathlib import Path
import tempfile


@contextmanager
def directory_lock(directory: Path, *, shared=False):
    # Lock the directory inode, not catalog.json which is replaced on commit.
    import fcntl
    fd = os.open(directory, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_SH if shared else fcntl.LOCK_EX)
        if shared and any(directory.parent.glob('.register-*/pending.json')):
            raise RuntimeError(f'Interrupted registration near {directory}; inspect pending.json')
        yield
    finally:
        os.close(fd)


def atomic_write(output: Path, data: bytes):
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        staged = Path(tmp) / output.name
        staged.write_bytes(data)
        staged.replace(output)
