"""Faces that share texture area with another body part get the texture place of the mirrored faces on the other side.
   uv_mirror.py <in.obj> <out.obj> <out.npz> "<faces: expr in x,y,z,nx>" "<source faces: expr in x,y,z,nx>"
   Only faces of the first expression that overlap in the texture (and faces joined to them there) are changed.  out.npz goes to bl_setuv.py."""
import sys, numpy as np
from scipy.spatial import cKDTree
L=open(sys.argv[1]).read().splitlines(); V=np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith('v ')]); T=[[float(q) for q in l.split()[1:3]] for l in L if l.startswith('vt ')]
fi=[i for i,l in enumerate(L) if l.startswith('f ')]; F=np.array([[[int(q)-1 for q in p.split('/')[:2]] for p in L[i].split()[1:4]] for i in fi]); T=np.array(T)
P=V[F[:,:,0]]; x,y,z=P.mean(1).T; n=np.cross(P[:,1]-P[:,0],P[:,2]-P[:,0]); n/=np.linalg.norm(n,axis=1,keepdims=True)+1e-12; nx=n[:,0]
a=eval(sys.argv[4]); b=eval(sys.argv[5]); U=T[F[:,:,1]]; N=1024
def raster(u):
    u=u*N; lo=np.floor(u.min(0)).astype(int); hi=np.ceil(u.max(0)).astype(int)+1; gx,gy=np.meshgrid(np.arange(lo[0],hi[0])+.5,np.arange(lo[1],hi[1])+.5); d=np.linalg.det(np.array([u[1]-u[0],u[2]-u[0]]))
    if abs(d)<1e-9: return []
    s=((gx-u[0,0])*(u[2,1]-u[0,1])-(gy-u[0,1])*(u[2,0]-u[0,0]))/d; t=((u[1,0]-u[0,0])*(gy-u[0,1])-(u[1,1]-u[0,1])*(gx-u[0,0]))/d; m=(s>=0)&(t>=0)&(s+t<=1); return list(zip(gx[m].astype(int),gy[m].astype(int)))
used={}
for i in np.where(~a)[0]:
    for k in raster(U[i]): used[k]=i
bad=np.array([a[i] and any(k in used and np.linalg.norm(P[used[k]].mean(0)-P[i].mean(0))>.12 for k in raster(U[i])) for i in range(len(F))])
print('overlapping faces in the region',bad.sum(),'of',a.sum())
par={}                                                          # whole texture island (joined by shared vt) inside the region
def f(q):
    while par.setdefault(q,q)!=q: par[q]=par[par[q]]; q=par[q]
    return q
for t in F[a][:,:,1]: par[f(t[0])]=f(t[1]); par[f(t[1])]=f(t[2])
R={f(t[0]) for t in F[bad][:,:,1]}; ch=np.where(a)[0]; ch=np.array([i for i in ch if f(F[i,0,1]) in R]); print('faces moved',len(ch))
bi=np.where(b)[0]; M=P[bi]*[-1,1,1]; 
for _ in range(5): d,j=cKDTree(M.mean(1)).query(P[ch].mean(1)); M=M+np.median(P[ch].mean(1)-M[j].mean(1),axis=0)      # the two sides are not exact mirrors
kd=cKDTree(M.mean(1)); new=U.copy(); far=[]
for i in ch:
    d,j=kd.query(P[i].mean(0)); q=M[j]; far.append(d); E=np.stack([q[1]-q[0],q[2]-q[0]],1); st=np.linalg.lstsq(E,(P[i]-q[0]).T,rcond=None)[0].T; u=U[bi[j]]
    new[i]=u[0]+st@np.stack([u[1]-u[0],u[2]-u[0]])
print('distance to the mirrored face %.3f max %.3f'%(np.median(far),max(far)))
k=len(T); last=max(i for i,l in enumerate(L) if l.startswith('vt ')); add=[]
for i in ch:
    p=[t.split('/') for t in L[fi[i]].split()[1:4]]
    for c in range(3): add.append('vt %.6f %.6f'%tuple(new[i,c])); k+=1; p[c][1]=str(k)
    L[fi[i]]='f '+' '.join('/'.join(t) for t in p)
open(sys.argv[2],'w').write('\n'.join(L[:last+1]+add+L[last+1:])+'\n'); np.savez(sys.argv[3],pos=P[ch],uv=new[ch])
