import pickle,collections,sys,os; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
D={}
for f in sys.argv[1:]: G,R=pickle.load(open(f'combo_{f}.pkl','rb')); D[f]=[(c(r[0]),r[1]) for r in R]
gold=[c(t) for _,t,_ in G]; S=[g for *_,g in G]; N=collections.Counter(S)
def vote(q,use,views):
    w=collections.defaultdict(float)
    for m in use:
        for j in views: k,p=D[m][q*5+j]; w[k]+=1+.5*p
    return max(w,key=w.get)
def rep(t,f): 
    r=collections.Counter(S[q] for q in range(len(G)) if f(q)); print(f'{t:34}',{g:f'{r[g]}/{N[g]}' for g in 'ABCI'},sum(r.values()),'/',len(G))
for m in D: rep(m,lambda q:D[m][q*5][0]==gold[q])
import itertools
for a,b in itertools.product([m for m in D if m[0] in 'rs'],[m for m in D if m[0]=='b']):
    P=lambda q:D[a][q*5][0] if D[a][q*5][0]==D[b][q*5][0] else vote(q,(a,b),range(5)); rep(f'{a}+{b} vote',lambda q:P(q)==gold[q])
    ag=[q for q in range(len(G)) if D[a][q*5][0]==D[b][q*5][0]]; bad=[G[q][0] for q in ag if D[a][q*5][0]!=gold[q]]; print('      agree',len(ag),'wrong',bad); 
    miss=[G[q][0] for q in range(len(G)) if P(q)!=gold[q]]; print('      wrong overall',miss)
Q=[m for m in D if m!='s456']
rep('4 readers, 1 view',lambda q:vote(q,Q,(0,))==gold[q]); rep('4 readers, 5 views',lambda q:vote(q,Q,range(5))==gold[q])
