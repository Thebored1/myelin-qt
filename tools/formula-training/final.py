import sys,re,pickle,collections; from tta import *
def bare(x):
    s=c(x); 
    while s: 
        t=re.sub(r'( ?(\\cdot|[.,;:]))$','',s).strip()
        if t==s: break
        s=t
    return s
S={'book':('goldBook.txt','crops/app/'),'insentence':('goldInline.txt','crops/app/'),'lang':(None,'crops/lang/')}
for s in sys.argv[3:]:
    g,d=S[s]
    if g: G=[l.rstrip('\n').split('\t') for l in open(L+g)]
    else: G=[(l.split('\t')[0],None) for l in open(L+'crops/lang.tsv') if '_d\t' in l]
    I=[Image.open(L+d+k+'.png').convert('L') for k,_ in G]; o=sorted(range(len(G)),key=lambda i:I[i].width*I[i].height); R=[]
    for m in sys.argv[1:3]: q=load(L+'ckpt/'+m); R.append(dict(zip(o,read(q,[I[i] for i in o],bs=32,scores=True)))); del q; torch.cuda.empty_cache()
    dis=[i for i in range(len(G)) if bare(R[0][i][0])!=bare(R[1][i][0])]; V={i:collections.defaultdict(float) for i in dis}; T={}
    for j,m in enumerate(sys.argv[1:3]):
        q=load(L+'ckpt/'+m); W=[(i,v) for i in dis for v in views(I[i])]; 
        for (i,_),r in zip(W,read(q,[v for _,v in W],bs=24,scores=True)): b=bare(r[0]); V[i][b]+=1+.5*r[1]; T.setdefault((i,b),r[0])
        del q; torch.cuda.empty_cache()
    F=[R[0][i][0] if i not in V else T[(i,max(V[i],key=V[i].get))] for i in range(len(G))]; ds=set(dis)
    if g:
        bad=[i for i in range(len(G)) if bare(F[i])!=bare(G[i][1])]; print(s,len(G)-len(bad),'/',len(G),'| readers disagree on',len(dis),'| wrong and not flagged',[G[i][0] for i in bad if i not in ds][:30],'| wrong, flagged',[G[i][0] for i in bad if i in ds][:30],flush=True)
    else: open(L+'lang_final.tsv','w').writelines(f'{G[i][0]}\t{F[i]}\t{int(i in ds)}\t{R[0][i][0]}\t{R[1][i][0]}\n' for i in range(len(G))); print(s,len(G),'disagree',len(dis),flush=True)
