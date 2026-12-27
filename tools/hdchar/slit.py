"""slit.py <Char> <op> [<op>...]   : small repairs of the surface of the copy in $S/uf/<Char>, always from open2.* (the state before this tool). Writes lod0_apose.obj and slit.npz (bl_editfaces.py does the same to master.blend).
op = bridge:<view>:<outline A>:<outline B>   a strip of new faces from the points inside outline A (one side of a slit) to the points inside outline B. Paint = the faces beside A.
     cut:<view>:<outline>[:all]              takes away the faces inside the outline: those the view sees, or all that lie behind each other there.
outline = X0,Y0,X1,Y1,... in pixels of the 1600 px view. Points and their order stay."""
import sys,os,shutil,cv2,numpy as np
from collections import defaultdict
sys.path.insert(0,'tools/hdchar'); import hd_headviews as hv
c=sys.argv[1]; D0='%s/uf/%s/'%(os.environ['S'],c)
for e in ('obj','blend'):
    a={'obj':'lod0_apose.obj','blend':'master.blend'}[e]
    if not os.path.exists(D0+'open2.'+e): shutil.copy(D0+a,D0+'open2.'+e)
p=D0+'open2.obj'; L=open(p).read().splitlines(); v=np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith('v ')]); t=np.array([[float(q) for q in l.split()[1:3]] for l in L if l.startswith('vt ')])
f=[[[int(q)-1 if q else 0 for q in w.split('/')] for w in l.split()[1:]] for l in L if l.startswith('f ')]; H=max(float(np.ptp(v[:,2]))*1.04,float(abs(v[:,:2]).max())*2.06); M=hv.Head(p,v[:,2].min()+H*.235,H,1600); at=defaultdict(list); vw={}
for i,q in enumerate(f):
    for w in q: at[w[0]].append(i)
fn=np.array([np.cross(v[q[1][0]]-v[q[0][0]],v[q[2][0]]-v[q[0][0]]) for q in f]); fn/=np.linalg.norm(fn,axis=1,keepdims=True)+1e-12
def view(n):
    if n not in vw:
        cam=hv.camera(*hv.VIEWS[n]); fid,yy,xx,ff,bc,dep=M.raster(cam); D=np.full((1600,1600),-1e9); D[fid>=0]=np.asarray(dep)[fid>=0]; u,w,d=M.project(v,cam); P=np.stack([u,w],1); x,y=np.clip(P.round().astype(int),2,1597).T
        vw[n]=P,d>np.max([D[y+j,x+i] for i in (-2,0,2) for j in (-2,0,2)],0)-.03,np.array(cam[0])
    return vw[n]
def ins(o,P): q=np.float32([float(z) for z in o.split(',')]).reshape(-1,1,2); return np.array([cv2.pointPolygonTest(q,(float(a[0]),float(a[1])),False)>=0 for a in P])
pos,uvs,add,newT=[],[],[],[]; cut=np.zeros(len(f),bool)
for op in sys.argv[2:]:
    q=op.split(':'); P,see,to=view(q[1])
    if q[0]=='cut': fc=np.array([P[[w[0] for w in z]].mean(0) for z in f]); fv=np.array([len(q)>3 or all(see[w[0]] for w in z) for z in f]); z=ins(q[2],fc)&fv; cut|=z; print(c,'cut',int(z.sum())); continue
    ch=[]
    for o in q[2:4]:
        s=sorted({tuple(v[i].round(4)):i for i in np.where(ins(o,P)&see)[0]}.values(),key=lambda i:P[i,1]); r=[]
        for i in s:
            if not r or P[i,1]-P[r[-1],1]>4: r.append(i)
        ch.append(r)
    # through the slit the view also sees cloth far behind (the rear flap): only points at the depth of side A, then never a face longer than .3
    dp=v@to; m=np.median(dp[ch[0]]) if ch[0] else 0; ch=[[i for i in r if abs(dp[i]-m)<.12] for r in ch]
    a,b=ch; print(c,'bridge points',len(a),len(b))
    if len(a)<2 or len(b)<2: print('NOTHING TO JOIN'); continue
    i=j=0; tr=[]
    while i<len(a)-1 or j<len(b)-1:
        if (P[a[i+1],1] if i<len(a)-1 else 1e9)<=(P[b[j+1],1] if j<len(b)-1 else 1e9): tr.append((a[i],(a[i],a[i+1],b[j]))); i+=1
        else: tr.append((a[i],(a[i],b[j+1],b[j]))); j+=1
    e=max(np.linalg.norm(v[r[x]]-v[r[x-1]]) for _,r in tr for x in range(3)); print(c,'longest edge %.3f'%e); assert e<.3,'bridge too long'
    for k,r in tr:
        if np.cross(v[r[1]]-v[r[0]],v[r[2]]-v[r[0]])@to<0: r=(r[0],r[2],r[1])
        g=f[max(at[k],key=lambda g:fn[g]@to)]; line=[]; u=[t[w[1]] for w in g[:3]]           # paint of the face beside it that looks most to the camera
        for z,uv,w in zip(r,u,g): newT.append(uv); line.append('%d/%d%s'%(z+1,len(t)+len(newT),'/%d'%(w[2]+1) if len(w)>2 else ''))
        add.append('f '+' '.join(line)); pos.append(v[list(r)]); uvs.append(u)
fl=[i for i,l in enumerate(L) if l.startswith('f ')]; dr={fl[i] for i in np.where(cut)[0]}; last=max(i for i,l in enumerate(L) if l.startswith('vt ')); R=[l for i,l in enumerate(L) if i<=last]+['vt %.6f %.6f'%tuple(q) for q in newT]+[l for i,l in enumerate(L) if i>last and i not in dr]
assert not any(i<=last for i in dr); open(D0+'lod0_apose.obj','w',newline='\n').write('\n'.join(R+add)+'\n')
np.savez(D0+'slit.npz',pos=np.array(pos).reshape(-1,3,3),uv=np.array(uvs).reshape(-1,3,2),cut=np.array([v[[w[0] for w in f[i]]].mean(0) for i in np.where(cut)[0]]).reshape(-1,3),cv=np.array([v[w[0]] for i in np.where(cut)[0] for w in f[i]]).reshape(-1,3)); print(c,'new faces',len(add),'cut',int(cut.sum()))
