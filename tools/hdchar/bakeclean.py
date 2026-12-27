"""bakeclean.py <lod0_apose.obj> <ao in> <normal in> <ao out> <normal out>
Cleans the baked shading. Where two layers of cloth lie on each other the bake left black squares in ao.png and broken patches in normal.png; hd_maps.py darkens the
paint with both, so they showed as dirty smudges on skirts, capes and flaps. Black texels take the median shading of the sound surface around them (nearest in 3D, facing the
same way), so real shade under a cape stays dark. Broken relief becomes flat."""
import sys,cv2,numpy as np
sys.path.insert(0,'out/hdm_ref')
from clonefix import load,surf
from scipy.spatial import cKDTree
o,ai,ni,ao_,no_=sys.argv[1:6]; V,T,F=load(o); fn=np.cross(V[F[:,1,0]]-V[F[:,0,0]],V[F[:,2,0]]-V[F[:,0,0]]); fn/=np.linalg.norm(fn,axis=1,keepdims=True)+1e-12
a=cv2.imread(ai,0); n=cv2.imread(ni); k=lambda r:cv2.getStructuringElement(cv2.MORPH_ELLIPSE,(2*r+1,)*2); S=a.shape[0]
ys,xs,f,pos=surf(V,T,F,S,np.ones(len(F),bool)); um=np.zeros((S,S),np.uint8); um[ys,xs]=1
bad=((a<60)&(um>0)).astype(np.uint8); bad=cv2.dilate(bad,k(max(3,S//500)))&um; b=bad[ys,xs]>0; g=np.where(~b)[0]; g=g[::max(1,len(g)//400000)]; q=np.where(b)[0]
if len(q):
    N=fn[f]*.03; _,i=cKDTree(pos[g]+N[g]).query(pos[q]+N[q],k=24,workers=2); v=np.median(a[ys[g[i]],xs[g[i]]],1); out=a.copy(); out[ys[q],xs[q]]=np.round(v)
    w=out.astype(np.float32); m=um.astype(np.float32); s=cv2.GaussianBlur(w*m,(0,0),2)/np.maximum(cv2.GaussianBlur(m,(0,0),2),1e-3); out[ys[q],xs[q]]=s[ys[q],xs[q]].round()       # soft joins
    d,l=cv2.distanceTransformWithLabels(1-um,cv2.DIST_L2,5,labelType=cv2.DIST_LABEL_PIXEL); L=np.zeros((l.max()+1,2),np.int32); zy,zx=np.where(um>0); L[l[zy,zx]]=np.stack([zy,zx],1); r=(um==0)&(d<12); z=L[l[r]]; out[r]=out[z[:,0],z[:,1]]          # padding
else: out=a
bn=(n[...,0]<185).astype(np.uint8); bn=cv2.dilate(bn,k(4)); bn|=cv2.resize(bad,n.shape[1::-1],interpolation=cv2.INTER_NEAREST); w=np.clip(cv2.GaussianBlur(bn.astype(np.float32),(0,0),2)*1.6,0,1)[...,None]
cv2.imwrite(ao_,out); cv2.imwrite(no_,np.round(n*(1-w)+np.array([255,128,128])*w).astype(np.uint8)); print('shading %.2f%% relief %.2f%% repaired'%(100*b.mean(),100*(bn>0).mean()))
