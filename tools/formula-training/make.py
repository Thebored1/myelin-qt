import sys,random,os,json,time; from io import BytesIO
import gen,render,pub
from multiprocessing import Pool
L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'
def job(a):
    seed,n,frac=a; r=random.Random(seed); gen.R.seed(seed); it=[];lb=[]
    for _ in range(n):
        if r.random()<frac: s=r.choice(PUB); it.append(s); lb.append(s)
        else: s=gen.make(); it.append(s); lb.append(gen.label(s))
    out=[];info=[]
    def go(a,b):
        try: o,i=render.batch(a,b,r)
        except Exception as e: o,i=[],repr(e)
        if not o and len(a)>12:
            q=(len(a)+3)//4
            for k in range(0,len(a),q): go(a[k:k+q],b[k:k+q])
        else: out.extend(o); info.append(i if isinstance(i,int) else -len(a))
    go(it,lb)
    res=[]
    for c,l in out: b=BytesIO(); c.save(b,'PNG'); res.append((b.getvalue(),l))
    return seed,res,info
if __name__=='__main__':
    import pickle
    name,batches,frac,s0=sys.argv[1],int(sys.argv[2]),float(sys.argv[3]),int(sys.argv[4]); PUB=pub.load(); os.makedirs(L+'data/syn',exist_ok=True); t=time.time(); al=[]; tot=0
    with Pool(6) as p:
        for k,(s,res,info) in enumerate(p.imap_unordered(job,[(s0+i,250,frac) for i in range(batches)])):
            al+=res; tot+=len(res)
            if not res or k%20==0: print(k,len(res),str(info)[:200],tot,round(time.time()-t),flush=True)
    pickle.dump(al,open(L+f'data/syn/{name}.pkl','wb')); print('saved',tot,round(time.time()-t),'s')
