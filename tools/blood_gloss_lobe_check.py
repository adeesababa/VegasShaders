import math
def ggx(N,V,L,r,clampv=16.0):
    a=max(r,0.0)**2; a2=a*a
    H=[V[i]+L[i] for i in range(3)]; h=math.sqrt(sum(x*x for x in H)); H=[x/h for x in H]
    NdL=sum(N[i]*L[i] for i in range(3)); NdV=max(sum(N[i]*V[i] for i in range(3)),1e-3)
    if NdL<=0: return 0
    NdH=max(0,sum(N[i]*H[i] for i in range(3))); dd=NdH*NdH*(a2-1)+1; D=a2/(math.pi*dd*dd)
    vis=0.5/(NdL*math.sqrt(NdV*NdV*(1-a2)+a2)+NdV*math.sqrt(NdL*NdL*(1-a2)+a2))
    VdH=max(0,sum(V[i]*H[i] for i in range(3))); F=0.02+0.98*(1-VdH)**5
    return min(D*vis*F*NdL,clampv)
def coverage(lobes, elev, azoff, thr=0.05, cam=(0,0,64)):
    L=[math.cos(math.radians(elev))*math.cos(math.radians(azoff)),math.cos(math.radians(elev))*math.sin(math.radians(azoff)),math.sin(math.radians(elev))]
    n=0;hit=0;peak=0
    for ix in range(-100,101,2):
        for iy in range(60,400,2):   # pool area 2m..13m ahead, +-3m sideways (units)
            P=(ix,iy,0); V=[cam[i]-P[i] for i in range(3)]; l=math.sqrt(sum(v*v for v in V)); V=[v/l for v in V]
            s=sum(w*ggx((0,0,1),V,L,r,c) for (r,w,c) in lobes)
            n+=1; peak=max(peak,s)
            if s>thr: hit+=1
    return 100.0*hit/n, peak
for name,lobes in [("sharp only r0.10",[(0.10,1,16)]),("12-09 equiv ~r0.45",[(0.45,1,16)]),("two-lobe 0.10 + 0.40x0.35",[(0.10,1,16),(0.40,0.35,16)])]:
    for elev,az in [(20,90),(30,90),(45,90),(20,60),(60,90)]:
        c,p=coverage(lobes,elev,az)
        print(f"{name:28s} sun elev {elev:2d} az {az:2d}: {c:5.1f}% of pool > 0.05 x sun, peak {p:6.2f}")
