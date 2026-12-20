# SPDX-License-Identifier: GPL-3.0-or-later
import argparse
import hashlib
import importlib.util
import io
import json
from pathlib import Path
import shlex
import subprocess
import sys
import urllib.request

import numpy as np
from scipy.signal import resample_poly
import soundfile as sf
import torch
from torch import nn


SOURCES = {
    'mdtc.py': ('https://raw.githubusercontent.com/wenet-e2e/wekws/6a45aeb994dd81c0969ff877a5a7c46d60ed0c86/wekws/model/mdtc.py',
                '2c8e30d7b56d941ae9cc21dc04bcf6500d10dc785b2a18277d3699d1b0755eb7'),
    'DTDNN.py': ('https://raw.githubusercontent.com/modelscope/3D-Speaker/065629c313eaf1a01c65c640c46d77e61e9607b4/speakerlab/models/campplus/DTDNN.py',
                 '52272359361ef9f03a8b4198f50139301ce712833e777396940a5b437177cd34'),
    'layers.py': ('https://raw.githubusercontent.com/modelscope/3D-Speaker/065629c313eaf1a01c65c640c46d77e61e9607b4/speakerlab/models/campplus/layers.py',
                  'b3d28ad94d14b30fcd20c96d1d83516d4e44de733959460b358e90d97476adb8'),
    'campplus.bin': ('https://www.modelscope.cn/models/iic/speech_campplus_sv_zh-cn_16k-common/resolve/v1.0.0/campplus_cn_common.bin',
                     '3388cf5fd3493c9ac9c69851d8e7a8badcfb4f3dc631020c4961371646d5ada8'),
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def source(root, filename):
    path = root / filename
    url, expected = SOURCES[filename]
    if not path.exists():
        with urllib.request.urlopen(url, timeout=90) as stream:
            path.write_bytes(stream.read())
    if digest(path) != expected:
        raise ValueError(f'Unexpected SHA256: {path}')
    return path


def module(root, name, filename):
    spec = importlib.util.spec_from_file_location(name, source(root, filename))
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def mel(hz):
    return 1127 * np.log1p(hz / 700)


BINS = np.linspace(mel(20), mel(8000), 82)
HZ = mel(np.arange(257) * 16000 / 512)
WEIGHTS = np.maximum(0, 1 - np.abs(HZ[:, None] - BINS[1:-1]) / (BINS[1] - BINS[0]))
WINDOW = np.hanning(400) ** .85


def fbank(x):
    frames = np.lib.stride_tricks.sliding_window_view(x, 400)[::160].astype(np.float64)
    frames -= frames.mean(axis=1, keepdims=True)
    frames[:, 1:] -= .97 * frames[:, :-1]
    frames[:, 0] *= .03
    spec = np.abs(np.fft.rfft(frames * WINDOW, n=512)) ** 2
    return np.log(np.maximum(spec @ WEIGHTS, np.finfo(np.float32).eps)).astype(np.float32)


class WakeNet(nn.Module):
    def __init__(self, root):
        super().__init__()
        self.project = nn.Conv1d(80, 48, 1)
        self.body = module(root, 'mdtc', 'mdtc.py').MDTC(2, 5, 48, 48, 3, True)
        self.head = nn.Conv1d(48, 1, 1)

    def initial_cache(self, batch=1):
        return self.project.weight.new_zeros(batch, self.project.out_channels, self.body.padding)

    def forward(self, features, cache):
        x = self.project((features - 12.) * .125)
        x, cache = self.body(x.transpose(1, 2), cache)
        return self.head(x.transpose(1, 2)).sigmoid(), cache


def read_wave(path):
    audio, rate = sf.read(path, dtype='float32')
    if audio.ndim != 1:
        raise ValueError('Expected mono audio')
    return resample_poly(audio, 16000, rate) if rate != 16000 else audio


def corpus(root, synth, word=None):
    rng = np.random.default_rng(29)
    phrases = ['小红小红', '小红', '小红书', '小黄小黄', '小弟小弟', '你好你好', '小宏同学',
               '小王小王', '小红开灯', '打开客厅的灯', '红红火火', '今天的天气怎么样', '小明小明', '小熊小熊']
    folder = root / 'synthetic'
    if word:
        half = word[:len(word) // 2]
        context = [half, half + '开灯', '去找' + half + '吧', half + '你好', '你好' + half, '请问' + half + '在吗']
        negatives = phrases + context + ['小马小马', '小杨小杨', '小猫小猫', '小燕小燕',
                                         '小麻小麻', '小样小样', '怎么样', '天气怎么样', '小洋同学', '你好吗']
        phrases = [word] + list(dict.fromkeys(s for s in negatives if word not in s))
        folder = root / ('synthetic-' + hashlib.sha256(word.encode()).hexdigest()[:16])
    folder.mkdir(exist_ok=True)
    clips = [[], []]
    partials = []
    for i, phrase in enumerate(phrases):
        extended = not i or (word and (phrase in context or phrase in ('小麻小麻', '小样小样')))
        for speed in ([170, 195, 220, 245] if extended else [185, 215]):
            for pitch in ([28, 48, 68] if extended else [40, 60]):
                path = folder / f'{i}-{speed}-{pitch}.wav'
                if not path.exists():
                    data = subprocess.check_output([*shlex.split(synth), '-v', 'cmn', '-s', str(speed), '-p', str(pitch), '--stdout', phrase])
                    sf.write(path, read_wave(io.BytesIO(data)), 16000)
                x = read_wave(path)
                active = np.flatnonzero(np.abs(x) > np.abs(x).max() * .035)
                if not len(active) or active[-1] - active[0] < 3000:
                    raise ValueError(f'Empty or short synthetic clip: {path}')
                clip = x[active[0]:active[-1] + 1]
                clip = clip / np.max(np.abs(clip))
                if not i:
                    cut = rng.integers(int(len(clip) * .35), int(len(clip) * .65))
                    clips[0].append(clip[:cut])
                if word and phrase == half:
                    partials.extend([clip] * 5)
                if word and not i:
                    partials.extend(clip[:int(len(clip) * part)] for part in (.45, .55, .7))
                clips[int(i == 0)].append(clip)
    clips[0].extend(partials)
    return clips


def augment(clips, rng, count, include_clean=False):
    features, targets = [], []
    for i in range(count):
        positive = i % 3 == 0
        pool = clips[int(positive)]
        clip = pool[rng.integers(len(pool))]
        ratio = rng.uniform(.87, 1.14)
        if not include_clean or positive:
            ratio = min(23800 / len(clip), ratio)
        clip = resample_poly(clip, round(100 * ratio), 100)
        if include_clean:
            clip = clip[-24000:]
        x = np.zeros(32000)
        start = rng.integers(2400, len(x) - len(clip) - 3200)
        end = start + len(clip)
        if i % 11 or positive:
            x[start:end] = clip
        echo = rng.integers(160, 1700)
        x[echo:] += x[:-echo] * rng.uniform(.0, .36)
        gain = 10 ** rng.uniform(3.35, 4.44)
        noise = rng.standard_normal(len(x)) * 10 ** rng.uniform(-3.2, -1.25)
        if include_clean and i % 4 in (0, 1):
            gain = 10 ** rng.uniform(3.4, 4.45)
            noise *= 0 if i % 4 == 0 else .02
            if i % 4 == 0:
                x.fill(0)
                x[start:end] = clip
        pcm = np.clip(np.round((x + noise) * gain), -32768, 32767).astype(np.int16)
        feat = fbank(pcm)
        t = np.arange(len(feat)) * 160 + 400
        targets.append((positive & (t >= end - 320) & (t < end + 1600)).astype(np.float32))
        features.append(feat.T)
    return torch.from_numpy(np.stack(features)), torch.from_numpy(np.stack(targets))


def train(root, net, args):
    word = getattr(args, 'word', None)
    x, y = augment(corpus(root, args.synth, word), np.random.default_rng(43), args.count, bool(word))
    optimizer = torch.optim.AdamW(net.parameters(), lr=.0015 if word else .003)
    net.train()
    for epoch in range(args.epochs):
        if word and epoch == args.epochs * 2 // 3:
            optimizer.param_groups[0]['lr'] = .0003
        for idx in torch.randperm(len(x)).split(32):
            scores, _ = net(x[idx], net.initial_cache(len(idx)))
            target = y[idx]
            loss = nn.functional.binary_cross_entropy(scores[:, 0], target, weight=1 + 18 * target)
            optimizer.zero_grad()
            loss.backward()
            optimizer.step()
        print(epoch, float(loss.detach()), flush=True)
    torch.save(net.state_dict(), root / 'kws.pt')


def convert(model, tensors, dest, stem, alternate=None):
    ts = dest / (stem + '.pt')
    torch.jit.trace(model.eval(), tensors, check_trace=False).save(str(ts))
    def shapes(xs):
        return ','.join(str(list(x.shape)).replace(' ', '') for x in xs)
    cmd = ['pnnx', ts.name, 'fp16=0', 'inputshape=' + shapes(tensors)]
    if alternate:
        cmd.append('inputshape2=' + shapes(alternate))
    with (dest / (stem + '.log')).open('w') as log:
        subprocess.run(cmd, cwd=dest, stdout=log, stderr=log, check=True)
    for suffix in ['param', 'bin']:
        (dest / f'{stem}.ncnn.{suffix}').replace(dest / f'{stem}.{suffix}')


def write_case(dest, name, *arrays):
    with (dest / (name + '.f32')).open('wb') as stream:
        for array in arrays:
            np.asarray(array, dtype='<f4').tofile(stream)


@torch.no_grad()
def export_kws(root, dest, net):
    net.load_state_dict(torch.load(root / 'kws.pt', map_location='cpu', weights_only=True))
    net.eval()
    audio = read_wave(root / 'synthetic' / '0-220-48.wav')
    pcm = np.rint(np.pad(audio, (4000, 4000)) * 24000).clip(-32768, 32767).astype('<i2')
    pcm = pcm[:25520]
    if len(pcm) != 25520:
        raise ValueError('Expected 158 complete frames')
    pcm.tofile(dest / 'input.s16')
    x = torch.from_numpy(fbank(pcm).T.copy()).unsqueeze(0)
    zeros = net.initial_cache()
    reference, final = net(x, zeros)
    if final.shape != zeros.shape:
        raise ValueError('MDTC state is not reusable')
    for n in [2, 10, 16]:
        cache = zeros
        scores = []
        for block in x.split(n, dim=-1):
            result, cache = net(block, cache)
            scores.append(result)
        torch.testing.assert_close(reference, torch.cat(scores, dim=2), rtol=1e-4, atol=1e-5)
        torch.testing.assert_close(final, cache, rtol=1e-4, atol=1e-4)
    convert(net, (x[:, :, :2], zeros), dest, 'kws')
    write_case(dest, 'kws', x, reference, final)
    print('Synthetic reference peak:', reference.max().item())


@torch.no_grad()
def export_cam(root, dest):
    layers = module(root, 'speakerlab.models.campplus.layers', 'layers.py')
    net = module(root, 'camp', 'DTDNN.py').CAMPPlus(embedding_size=192, memory_efficient=False)
    net.load_state_dict(torch.load(source(root, 'campplus.bin'), map_location='cpu', weights_only=True))
    net.eval()
    torch.manual_seed(43)
    inputs = [torch.randn(1, n, 80) for n in [38, 79, 133]]
    if (dest / 'input.s16').exists():
        feat = fbank(np.fromfile(dest / 'input.s16', dtype='<i2'))[27:127]
        inputs.insert(2, torch.from_numpy(feat - feat.mean(0)).unsqueeze(0))
    outputs = [net(x) for x in inputs]
    def pooling(x):
        mean = x.mean(-1, keepdim=True)
        n = (x * 0 + 1).sum(-1, keepdim=True)
        std = (((x - mean) ** 2).sum(-1, keepdim=True) / (n - 1)).sqrt()
        return torch.cat((mean, std), dim=1).squeeze(-1)

    layers.statistics_pooling = pooling
    layers.CAMLayer.seg_pooling = lambda self, x: x.mean(-1, keepdim=True)
    for x, ref in zip(inputs, outputs):
        torch.testing.assert_close(net(x), ref, atol=2e-4, rtol=2e-4)
    convert(net, (inputs[0],), dest, 'campplus', (inputs[-1],))
    for x, ref in zip(inputs, outputs):
        write_case(dest, f'campplus-{x.size(1)}', x, ref)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('work', type=Path)
    parser.add_argument('actions', nargs='+', choices=['train', 'kws', 'cam'])
    parser.add_argument('--synth', default='espeak-ng')
    parser.add_argument('--count', type=int, default=768)
    parser.add_argument('--epochs', type=int, default=14)
    args = parser.parse_args()
    torch.set_num_threads(4)
    torch.manual_seed(43)
    dest = args.work.resolve() / 'export'
    dest.mkdir(parents=True, exist_ok=True)
    if 'train' in args.actions or 'kws' in args.actions:
        model = WakeNet(args.work)
        if 'train' in args.actions:
            train(args.work, model, args)
        if 'kws' in args.actions:
            export_kws(args.work, dest, model)
    if 'cam' in args.actions:
        export_cam(args.work, dest)
    if 'kws' in args.actions or 'cam' in args.actions:
        artifacts = {p.name: digest(p) for p in sorted(dest.iterdir())
                     if p.name in ('kws.param', 'kws.bin', 'campplus.param', 'campplus.bin', 'input.s16')
                     or p.suffix == '.f32'}
        print(json.dumps(artifacts, indent=2))
