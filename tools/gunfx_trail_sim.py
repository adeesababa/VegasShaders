"""Offline check of GunFX's style-1 wisp chain (TrailChain): 1.1.8 vs the 2026-12-12 fix.
Ports StepChain (style 1, no gun-surface deflection, no wind), the trail emitter (every 0.048 s, 48-node cap) and
BuildChainSegments' link test. Reports, over time after firing stops, how many nodes are unlinked (pieces) and how
many visible links would be drawn as one ribbon."""
import math, random, sys

def hash01(x):
    x &= 0xffffffff
    x = ((x >> 16) ^ x) * 0x45d9f3b & 0xffffffff
    x = ((x >> 16) ^ x) * 0x45d9f3b & 0xffffffff
    x = (x >> 16) ^ x
    return (x & 0xffffff) / float(0x1000000)

def envelope(t):
    t = min(max(t, 0.0), 1.0)
    fi = min(max(t / 0.10, 0.0), 1.0)
    u = min(max((t - 0.45) / 0.55, 0.0), 1.0)
    return fi * (1.0 - u * u * (3.0 - 2.0 * u))

def run(fixed, seconds=4.0, fps=60.0, heat=6.0, walk=0.0):
    nodes = []
    dt = 1.0 / fps
    now = 100.0
    last_emit = -1e9
    sway = 0.0
    stats = []
    for step in range(int(seconds * fps)):
        now += dt
        heat_now = heat * math.exp(-(step * dt) / 3.0)
        if now - last_emit >= 0.048:
            last_emit = now
            sway += 0.34
            trailInt = min(max((heat_now - 0.45) / 6.5, 0.0), 1.0)
            if trailInt > 0.02:
                swX = math.sin(sway) * 1.65 + math.cos(sway * 1.73) * 0.85
                swY = math.cos(sway * 0.77) * 1.65 - math.sin(sway * 1.39) * 0.85
                fwd = (1.0, 0.0, 0.0)
                vel = [fwd[0] * 5.0 + swX * 1.2, fwd[1] * 5.0 + swY * 1.2, fwd[2] * 5.0 + 9.8]
                dens = (0.54 + 0.22 * trailInt) * min(max(0.5 + 0.5 * trailInt, 0.0), 1.0)
                seed = hash01(int(now * 997.0) + len(nodes) * 37) * 62.831853
                mz=[0.6, walk*(now-100.0), 0.0]
                vel[1] += walk*0.25
                n = dict(pos=mz, vel=vel, rad=0.58 + 0.30 * trailInt, dens=dens, born=now, life=4.6,
                         seed=seed, linked=bool(nodes))
                nodes.append(n)
                while len(nodes) > 48:
                    nodes.pop(0)
                    if nodes: nodes[0]['linked'] = False
        tAdv = math.fmod(now, 1000.0)
        i = 0
        while i < len(nodes):
            it = nodes[i]
            age = now - it['born']
            if age < 0 or age >= it['life']:
                nodes.pop(i)
                if i < len(nodes): nodes[i]['linked'] = False
                continue
            drag, buoy, radGrow, radCap, turbBase = 0.85, 12.0, 3.8, 13.5, 10.5
            damp = math.exp(-drag * dt)
            uAge = min(max(age / max(it['life'], 0.1), 0.0), 1.0)
            if uAge < 0.12:
                turbEnv = 0.05 * (uAge / 0.12); effRadGrow = 0.35; windCouple = 0.14
            else:
                tR = min(max((uAge - 0.12) / 0.45, 0.0), 1.0)
                turbEnv = tR * tR * (3 - 2 * tR); effRadGrow = 0.35 + radGrow * turbEnv; windCouple = 0.18 + 0.68 * turbEnv
            p = it['pos']
            px = p[0] * 0.18 + tAdv * 1.1; py = p[1] * 0.18 - tAdv * 0.9; pz = p[2] * 0.18 - tAdv * 1.4
            curlX = (math.cos(py) - math.sin(pz)) + 0.55 * (math.cos(py * 1.9 + 1.3) - math.sin(pz * 1.9 - 0.7))
            curlY = (math.cos(pz) - math.sin(px)) + 0.55 * (math.cos(pz * 1.9 + 2.1) - math.sin(px * 1.9 + 0.4))
            curlZ = (math.cos(px) - math.sin(py)) + 0.55 * (math.cos(px * 1.9 - 1.1) - math.sin(py * 1.9 + 1.7))
            turbAmp = turbBase * turbEnv
            hx = hy = 0.0
            if uAge >= 0.12:
                hAmp = 5.4 * turbEnv
                if fixed:
                    ph0 = math.fmod(it['born'] * 5.3, 2 * math.pi); ph1 = math.fmod(it['born'] * 3.7, 2 * math.pi); ph2 = math.fmod(it['born'] * 2.9, 2 * math.pi)
                    hP = uAge * 12.0 + p[2] * 0.32 + ph0
                    hx = math.cos(hP) * hAmp + math.sin(ph1 + age * 2.1) * 2.4 * turbEnv
                    hy = math.sin(hP) * hAmp + math.cos(ph2 - age * 1.8) * 2.4 * turbEnv
                else:
                    hP = uAge * 12.0 + p[2] * 0.32 + it['seed']
                    hx = math.cos(hP) * hAmp + math.sin(it['seed'] * 2.3 + age * 2.1) * 2.4 * turbEnv
                    hy = math.sin(hP) * hAmp + math.cos(it['seed'] * 1.9 - age * 1.8) * 2.4 * turbEnv
            v = it['vel']
            v[0] = v[0] * damp + ((0 - v[0]) * windCouple + curlX * turbAmp + hx) * dt
            v[1] = v[1] * damp + ((0 - v[1]) * windCouple + curlY * turbAmp + hy) * dt
            v[2] = v[2] * damp + (buoy * (1 - 0.55 * uAge) + curlZ * turbAmp * 0.65) * dt
            p[0] += v[0] * dt; p[1] += v[1] * dt; p[2] += v[2] * dt
            prevRad = max(it['rad'], 0.1)
            it['rad'] = min(radCap, it['rad'] + effRadGrow * dt)
            if it['rad'] > prevRad:
                it['dens'] = max(0.05, it['dens'] * (prevRad / it['rad']) ** 0.32)
            if not fixed and i > 0 and it['linked']:
                q = nodes[i - 1]['pos']
                d2 = sum((p[k] - q[k]) ** 2 for k in range(3))
                breakU = 0.28 + 0.22 * (0.5 + 0.5 * math.sin(it['seed'] * 1.7))
                if d2 > 56.25 or (uAge > breakU and d2 > 9.0):
                    it['linked'] = False
                    kp = it['seed'] + age * 2.2
                    v[0] += math.cos(kp) * 4.5; v[1] += math.sin(kp) * 4.5; v[2] += 2.8
            i += 1
        # visible pieces: count runs of drawn links among visible nodes
        if step % int(fps / 2) == 0:
            pieces = 0; drawnLinks = 0; visible = 0; inRun = False
            for j, b in enumerate(nodes):
                fadeB = envelope((now - b['born']) / b['life'])
                if fadeB <= 0.05: inRun = False; continue
                visible += 1
                ok = False
                if j > 0 and b['linked']:
                    a = nodes[j - 1]
                    d2 = sum((b['pos'][k] - a['pos'][k]) ** 2 for k in range(3))
                    lim = max(16.0, 1.25 * (a['rad'] + b['rad'])) ** 2 if fixed else 256.0
                    ok = d2 <= lim
                if ok: drawnLinks += 1
                if not (ok and inRun): pieces += 1
                inRun = True
            stats.append((round(step * dt, 1), visible, drawnLinks, pieces))
    return stats

for walk in (0.0, 60.0, 130.0):
  for fixed in (False, True):
    print(('FIXED (12-12)' if fixed else '1.1.8 (break-up, random phase)') + f'  muzzle moving {walk} units/s')
    print('  t(s)  visible-nodes  drawn-links  separate-pieces')
    for t, vis, dl, pc in run(fixed, walk=walk):
        print(f'  {t:4.1f}  {vis:13d}  {dl:11d}  {pc:15d}')
