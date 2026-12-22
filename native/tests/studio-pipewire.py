#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the host worker on private synthetic sinks in an offline namespace.

Run from native with python3 tests/studio-pipewire.py build/pear-studio-worker.
No runtime directory, device, service socket or home is inherited from the host.
"""
import array
import math
import os
from pathlib import Path
import socket
import struct
import subprocess as sp
import sys
import tempfile
import time

HOST = 'pear-null'
STUDIO = 'pear-studio-1234567890abcdef'
RATE = 48000
FORM = ['--raw', '--format=float32le', '--rate=48000', '--channels=2', '--latency-msec=40']
# op, ms, remaining, mix_options (3 ints, 10 bools and alignment), generation.
COMMAND = struct.Struct('=iiiiii10?2xi4B10b4096s2x')
# One-second adaptive Apple Music overlap with tempo/loudness matching.
MIX = (1,70,60,True,False,True,True,True,False,True,False,False,True)
REPORT = struct.Struct('=i28B')
CONFIGURE, TRANSITION, MONITOR, APPLE_TRACK, ACTIVE, ARM_FADE = 0, 1, 2, 3, 4, 7
READY, LEVELS, LATENCY = 0, 1, 3


def launch():
    worker = Path(sys.argv[1] if len(sys.argv) > 1 else 'build/pear-studio-worker').resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix='pear-pw-test-') as temp:
        root = Path(temp)
        (root / 'passwd').write_text(f"pear:x:{os.getuid()}:{os.getgid()}:Pear:/home/pear:/bin/sh\n")
        (root / 'group').write_text(f"pear:x:{os.getgid()}:\n")
        (root / 'machine-id').write_text(os.urandom(16).hex() + '\n')
        args = ['/usr/bin/bwrap','--unshare-all','--die-with-parent','--new-session','--clearenv',
                '--cap-drop','ALL','--ro-bind','/usr','/usr','--symlink','usr/lib','/lib',
                '--symlink','usr/lib64','/lib64','--symlink','usr/bin','/bin','--dev','/dev',
                '--proc','/proc','--tmpfs','/tmp','--perms','0700','--dir','/run/isolated','--dir','/home/pear',
                '--ro-bind',str(worker),'/worker','--ro-bind',str(Path(__file__).resolve()),'/test.py',
                '--ro-bind-try','/etc/ld.so.cache','/etc/ld.so.cache','--chdir','/home/pear']
        if len(sys.argv)>2:
            args.extend(['--ro-bind', str(Path(sys.argv[2]).resolve(strict=True)), '/parent',
                         '--setenv','PEAR_STUDIO_WORKER','/worker'])
        for name in ('passwd', 'group', 'machine-id'):
            args.extend(['--ro-bind',str(root / name),'/etc/' + name])
        for key, val in dict(PATH='/usr/bin', LANG='C.UTF-8', HOME='/home/pear',
                             XDG_CONFIG_HOME='/home/pear/config', XDG_RUNTIME_DIR='/run/isolated',
                             PIPEWIRE_RUNTIME_DIR='/run/isolated', PULSE_RUNTIME_PATH='/run/isolated/pulse',
                             PULSE_SERVER='unix:/run/isolated/pulse/native', PIPEWIRE_REMOTE='pipewire-0',
                             PYTHONDONTWRITEBYTECODE='1').items():
            args.extend(['--setenv',key,val])
        sp.run(args + ['--','dbus-run-session','--','python3','/test.py','--isolated'],
               env={'PATH':'/usr/bin'},check=True,timeout=45)


def wait(test, label):
    for _ in range(80):
        if test():
            return
        time.sleep(.05)
    raise AssertionError('Timed out waiting for ' + label)


def pactl(*args):
    return sp.check_output(['pactl', *args],text=True,timeout=2).strip()


def sinks():
    return {line.split('\t')[1] for line in pactl('list','short','sinks').splitlines()}


def command(op, active=False, meter=False, bands=(0,)*10, ms=0, remaining=0, generation=0):
    settings = MIX if op == TRANSITION else (0,)*len(MIX)
    return COMMAND.pack(op,ms,remaining,*settings,generation,active,0,meter,0,*bands,b'')


def test():
    if (__file__ != '/test.py' or not Path('/worker').is_file() or
            Path('/dev/snd').exists() or Path('/run/dbus').exists() or
            os.environ['PULSE_SERVER'] != 'unix:/run/isolated/pulse/native'):
        raise SystemExit('Only run via the test namespace')
    run = Path('/run/isolated')
    assert run.is_dir()
    jobs = []

    def start(*args, **kwargs):
        job = sp.Popen(args, stdin=kwargs.pop('stdin', sp.DEVNULL),
                       stdout=kwargs.pop('stdout', sp.DEVNULL), stderr=log, **kwargs)
        jobs.append(job)
        return job

    def stop(job):
        if job.poll() is None:
            job.terminate()
            try:
                job.wait(timeout=1)
            except sp.TimeoutExpired:
                job.kill()
                job.wait(timeout=1)

    with tempfile.TemporaryFile() as log:
        try:
            start('pipewire')
            wait(lambda: (run/'pipewire-0').is_socket(), 'private PipeWire')
            start('wireplumber','--profile=policy')
            start('pipewire-pulse')
            wait(lambda: (run/'pulse/native').is_socket(), 'private Pulse')
            pactl('load-module','module-null-sink',f'sink_name={HOST}','channels=2','rate=48000')
            wait(lambda: sinks()=={HOST}, 'synthetic default sink')
            pactl('set-default-sink',HOST)
            if Path('/parent').is_file():
                sp.run(['/parent'],check=True,timeout=10)
                wait(lambda: sinks()=={HOST},'Pear route cleanup')
                assert pactl('get-default-sink')==HOST
            for mode in ('audio', 'kill', 'follow-default', 'pinned'):
                abrupt = mode == 'kill'
                parent, child = socket.socketpair(socket.AF_UNIX,socket.SOCK_SEQPACKET)
                with parent, child:
                    # Python's close_fds runs after preexec_fn, so set fd 3
                    # in a tiny exec wrapper and never inherit the peer.
                    fd = child.fileno()
                    worker = start('python3','-c',
                                   'import os,sys; os.dup2(int(sys.argv[1]),3,inheritable=True);'
                                   'os.execv("/worker",["/worker",*sys.argv[2:]])',
                                   str(fd),STUDIO,'' if mode=='follow-default' else HOST, pass_fds=(fd,))
                    child.close()
                    parent.settimeout(6)
                    parent.sendall(command(CONFIGURE, active=True,bands=(1,2,3,4,5,6,5,4,3,2)))
                    ready = parent.recv(512)
                    assert len(ready)==REPORT.size and REPORT.unpack(ready)[0]==READY, (ready,worker.poll())
                    assert sinks()=={HOST,STUDIO} and pactl('get-default-sink')==HOST
                    if mode in ('follow-default', 'pinned'):
                        other = 'other_output'
                        module = pactl('load-module','module-null-sink',f'sink_name={other}')
                        try:
                            wait(lambda: other in sinks(), 'second synthetic sink')
                            pactl('set-default-sink',other)
                            wait(lambda: pactl('get-default-sink')==other,'default sink switch')
                            if mode == 'pinned':
                                time.sleep(.2)
                                parent.sendall(command(CONFIGURE,active=True))
                                assert REPORT.unpack(parent.recv(512))[0]==READY
                                parent.close()
                            assert worker.wait(timeout=3)==0
                            wait(lambda: STUDIO not in sinks(), 'studio sink cleanup')
                            assert pactl('get-default-sink')==other
                        finally:
                            pactl('set-default-sink',HOST)
                            pactl('unload-module',module)
                            wait(lambda: sinks()=={HOST}, 'second synthetic sink cleanup')
                        continue
                    # A rejected effect must preserve the previous graph and playback.
                    invalid = COMMAND.pack(CONFIGURE,0,0,*([0]*len(MIX)),0,0,0,0,0,*([0]*10),b'/invalid.wav')
                    parent.sendall(invalid)
                    assert REPORT.unpack(parent.recv(512))[0]==2
                    parent.sendall(command(CONFIGURE,active=True,bands=(1,2,3,4,5,6,5,4,3,2)))
                    assert REPORT.unpack(parent.recv(512))[0]==READY
                    parent.sendall(command(ACTIVE, active=True))
                    parent.sendall(command(MONITOR, meter=True))
                    if abrupt:
                        worker.kill()
                    else:
                        with tempfile.TemporaryFile() as output:
                            recorder = start('parec',f'--device={HOST}.monitor',*FORM,stdout=output)
                            time.sleep(.15)
                            signal = array.array('f',(.08*math.sin(math.tau*i*1000/RATE)
                                           for i in range(RATE*2) for _ in (0,1)))
                            sp.run(['paplay',f'--device={STUDIO}',*FORM], input=signal.tobytes(),
                                   stderr=log,check=True,timeout=6)
                            time.sleep(.25)
                            stop(recorder)
                            output.seek(0)
                            samples = array.array('f')
                            samples.frombytes(output.read())
                            left = samples[::2]
                            peak = max(map(abs,left),default=0.)
                            assert .015 < peak < .5, ('bad peak',peak,len(left))
                            # Count upward crossings in the strongest 100 ms window.
                            start_at = max(range(0,len(left)-4800,4800),
                                           key=lambda i:sum(v*v for v in left[i:i+4800]))
                            chunk = left[start_at:start_at+4800]
                            hz = 10 * sum(x<=0<y for x,y in zip(chunk,chunk[1:]))
                            assert 950 <= hz <= 1050, hz
                        parent.setblocking(False)
                        levels = []
                        while True:
                            try:
                                report = REPORT.unpack(parent.recv(512))
                            except BlockingIOError:
                                break
                            assert report[0]==LEVELS
                            levels.append(report[1:])
                        strongest = max(levels,key=max)
                        band = strongest.index(max(strongest))
                        assert 14<=band<=16 and strongest[band]>20, strongest
                        print(f'{len(levels)} spectra · band {band} · {hz} Hz · peak {peak:.4f}',flush=True)
                        # Three sequential synthetic players. Any sustained
                        # stereo overlap must come from the worker itself.
                        parent.settimeout(4)
                        parent.sendall(command(MONITOR))
                        parent.sendall(command(APPLE_TRACK, active=True))
                        parent.sendall(command(ARM_FADE, ms=1000, remaining=15000))
                        def tone(hz, seconds, channel):
                            return array.array('f', (.1*math.sin(math.tau*i*hz/RATE) if k==channel else 0
                                                     for i in range(RATE*seconds) for k in (0,1)))
                        segments = tone(440, 7, 0), tone(880, 7, 1), tone(660, 1, 0)
                        with tempfile.TemporaryFile() as output:
                            recorder = start('parec',f'--device={HOST}.monitor',*FORM,stdout=output)
                            for k, segment in enumerate(segments):
                                if k:
                                    parent.sendall(command(TRANSITION, ms=1000, generation=k))
                                    time.sleep(.06)
                                    parent.sendall(command(ARM_FADE, ms=1000 if k == 1 else 0,
                                                           remaining=15000, generation=k))
                                sp.run(['paplay',f'--device={STUDIO}',*FORM],input=segment.tobytes(),
                                       stderr=log,check=True,timeout=12)
                            time.sleep(.15)
                            stop(recorder)
                            output.seek(0)
                            samples = array.array('f')
                            samples.frombytes(output.read())
                            # Split midway through B so one long overlap
                            # cannot mask a missing second transition.
                            both = [0, 0]
                            for i, (x, y) in enumerate(zip(samples[::2], samples[1::2])):
                                if abs(x) > .005 and abs(y) > .005:
                                    both[i >= RATE*10] += 1
                            print(f'Overlapping frames per transition {both}', flush=True)
                            assert min(both) > RATE//20, both
                        parent.setblocking(False)
                        latencies = [0, 0]
                        while True:
                            try:
                                msg = parent.recv(512)
                            except BlockingIOError:
                                break
                            kind, generation, ms = struct.unpack_from('=iII', msg)
                            if kind == LATENCY and generation < 2:
                                latencies[generation] = max(latencies[generation], ms)
                        assert min(latencies) > 300, latencies
                        parent.sendall(command(ACTIVE))
                        parent.close()
                    result = worker.wait(timeout=3)
                    assert result==(-9 if abrupt else 0), result
                    wait(lambda: sinks()=={HOST},'studio sink cleanup')
                    assert pactl('get-default-sink')==HOST
            print('Studio isolated PipeWire playback, spectrum, default switch, manual selection and cleanup passed.')
        except Exception:
            for kind in ['sinks','sources','sink-inputs','source-outputs','clients']:
                try:
                    print(kind,pactl('list','short',kind),file=sys.stderr)
                except (sp.SubprocessError, OSError):
                    pass
            sp.run(['pw-link','-iol'], timeout=2)
            log.seek(0)
            print(log.read().decode(errors='replace')[-1800:],file=sys.stderr)
            raise
        finally:
            for job in reversed(jobs):
                stop(job)


if __name__ == '__main__':
    if sys.argv[1:] == ['--isolated']:
        test()
    else:
        launch()
