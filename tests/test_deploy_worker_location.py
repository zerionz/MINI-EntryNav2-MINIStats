"""Exercise worker install/uninstall on a fake root; never mounts or starts services."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory() as tmp:
    base = Path(tmp)
    fake = base/'root'
    bundle = base/'bundle'
    tools = base/'tools'
    for p in (fake, bundle/'systemd', tools):
        p.mkdir(parents=True, exist_ok=True)
    (fake/'proc').mkdir()
    (fake/'proc/mounts').write_text('/dev/root / ext4 ro,relatime 0 0\n')
    (fake/'etc/systemd/system').mkdir(parents=True)
    (bundle/'mini_stats_worker').write_bytes(b'local fake worker bytes\n')
    service = ROOT/'systemd/mini-stats-worker-persist.service'
    assert 'ExecStart=/opt/mini-stats/mini_stats_worker' in service.read_text()
    (bundle/'systemd'/service.name).write_bytes(service.read_bytes())
    for name in ('mount', 'sync', 'systemctl'):
        p = tools/name
        p.write_text('#!/bin/sh\nexit 0\n')
        p.chmod(0o755)
    env = {**os.environ, 'PATH': str(tools)+':/usr/bin:/bin'}
    def run(name):
        script = (ROOT/'deploy'/name).read_text()
        # Redirect fixed head-unit paths into the fixture; mock every mount/service action.
        for prefix in ('/var/local', '/etc/systemd', '/opt', '/run/systemd', '/tmp/mini_stats', '/proc/mounts'):
            script = script.replace(prefix, str(fake)+prefix)
        staged = bundle/name
        staged.write_text(script)
        subprocess.run(['sh', str(staged)], env=env, check=True, capture_output=True, text=True)
    run('install.sh')
    dest = fake/'opt/mini-stats/mini_stats_worker'
    assert dest.read_bytes() == (bundle/'mini_stats_worker').read_bytes()
    assert dest.stat().st_mode & 0o111
    assert not (fake/'var/local/mini-stats').exists()
    assert (fake/'etc/systemd/system/mini-stats-worker.service').is_file()
    run('uninstall.sh')
    assert not dest.exists()
    assert not (fake/'etc/systemd/system/mini-stats-worker.service').exists()
print('PASS: worker uses executable /opt, verified copy, fake-root install/uninstall')
