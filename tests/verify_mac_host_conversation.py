"""Run the Mac Host and Windows Viewer channel implementations across SSH from WSL."""
import argparse
from contextlib import contextmanager
from pathlib import Path, PurePosixPath
import shlex
import subprocess
import tempfile
import time


@contextmanager
def mac_peer(ssh, binary):
    remote = subprocess.check_output([*ssh, 'mktemp -d -t wrd-conversation'],
                                     text=True, timeout=15).strip()
    path = PurePosixPath(remote)
    if not path.is_absolute() or not path.name.startswith('wrd-conversation'):
        raise RuntimeError('Unexpected Mac test directory')
    directory = shlex.quote(remote)
    try:
        with binary.open('rb') as src:
            subprocess.run([*ssh, f'cd {directory} && cat > peer && chmod 700 peer && '
                                  'codesign --force --sign - peer'],
                           stdin=src, check=True, timeout=60)
        yield remote
    finally:
        subprocess.run([*ssh, f'rm -rf -- {directory}'], check=True, timeout=15)


def exchange(args, ssh, remote, local, case, mac_sends):
    label = ('from-mac' if mac_sends else 'to-mac') if case == 'success' else case
    wire = local / label
    wire.mkdir()
    far = remote + '/' + label
    subprocess.run([*ssh, 'mkdir ' + shlex.quote(far)], check=True, timeout=10)
    win_wire = subprocess.check_output(['wslpath', '-w', str(wire)], text=True).strip()
    win_args = [args.windows_peer, '--case=' + case, '--wire=' + win_wire]
    mac_args = ['./peer', '--host-panel', '--case=' + case, '--wire=' + far]
    (mac_args if mac_sends else win_args).append('--send')
    peers = []
    try:
        peers.append(subprocess.Popen(win_args))
        peers.append(subprocess.Popen([*ssh, f'cd {shlex.quote(remote)} && exec ' +
                                       shlex.join(mac_args)]))
        sync = ['rsync', '-r', '--ignore-existing', '--exclude=*.tmp',
                '-e', shlex.join(ssh[:-1]), '--']
        near, distant = str(wire) + '/', args.mac + ':' + far + '/'
        deadline = time.monotonic() + 30
        while any(peer.poll() is None for peer in peers):
            for peer in peers:
                if peer.returncode:
                    raise RuntimeError(f'{label} peer exited with {peer.returncode}')
            if time.monotonic() >= deadline:
                raise TimeoutError(label)
            for source, target in ((near, distant), (distant, near)):
                subprocess.run([*sync, source, target], check=True, timeout=8)
        for peer in peers:
            if peer.returncode:
                raise RuntimeError(f'{label} peer exited with {peer.returncode}')
    finally:
        for peer in peers:
            if peer.poll() is None:
                peer.kill()
            peer.wait(timeout=10)
    results = {'chat': 'bidirectional Chinese messages and receipts',
               'reject': 'Mac declined, no file data or saved file',
               'success': 'Unicode filename, exact file contents and save receipt'}
    print('PASS', label, results[case], flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--windows-peer', required=True, type=Path)
    p.add_argument('--mac-peer', required=True, type=Path)
    p.add_argument('--mac', required=True, help='Mac SSH hostname or alias')
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix='wrd-ssh-') as control:
        ssh = ['ssh', '-T', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
               '-o', 'ConnectTimeout=8', '-o', 'ControlMaster=auto', '-o', 'ControlPersist=15',
               '-S', control + '/socket', args.mac]
        with tempfile.TemporaryDirectory(prefix='wrd-wire-') as wire:
            try:
                with mac_peer(ssh, args.mac_peer) as remote:
                    for case, sends in [('chat', True), ('success', False), ('success', True), ('reject', False)]:
                        exchange(args, ssh, remote, Path(wire), case, sends)
            finally:
                subprocess.run([*ssh[:-1], '-O', 'exit', args.mac],
                               capture_output=True, timeout=15)


if __name__ == '__main__':
    main()
