"""Every reading of every answer-key crop: 4 readers x 5 views; then compare ways to combine them."""
import sys,pickle,os; from tta import *
G=[l.rstrip('\n').split('\t')+[g] for g in 'ABCI' for l in open(L+f'gold{g}.txt') if '\t' in l]; I=[Image.open(L+('crops/full/' if g=='A' else 'crops/u/')+k+'.png').convert('L') for k,_,g in G]
V=[v for im in I for v in views(im)]; o=sorted(range(len(V)),key=lambda i:V[i].width*V[i].height)
for n in sys.argv[1:]:
    m=load(L+'ckpt/'+n); R=[None]*len(V)
    for i,r in zip(o,read(m,[V[i] for i in o],bs=32,scores=True)): R[i]=r
    pickle.dump((G,R),open(L+f'combo_{n}.pkl','wb')); print(n,flush=True); del m; torch.cuda.empty_cache()
