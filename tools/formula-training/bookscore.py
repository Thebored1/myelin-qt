import pickle,io,sys; from reader import *; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
G=[l.rstrip('\n').split('\t') for l in open(L+'goldBook.txt')]; I=[Image.open(L+f'crops/app/{k}.png').convert('L') for k,_ in G]; o=sorted(range(len(G)),key=lambda i:I[i].width*I[i].height); P=pickle.load(open(L+'data/syn/pubprobe.pkl','rb'))[:500]; S=pickle.load(open(L+'data/syn/probe3.pkl','rb'))[:500]; W={}
for n in sys.argv[1:]:
    m=load(L+'ckpt/'+n); r=dict(zip(o,read(m,[I[i] for i in o],bs=32,scores=True))); W[n]=r; bad=[G[i][0] for i in range(len(G)) if c(r[i][0])!=c(G[i][1])]
    pub=sum(c(a)==c(b) for a,(_,b) in zip(read(m,[Image.open(io.BytesIO(x)) for x,_ in P],bs=32),P)); syn=sum(c(a)==c(b) for a,(_,b) in zip(read(m,[Image.open(io.BytesIO(x)) for x,_ in S],bs=32),S))
    print(n,'book',len(G)-len(bad),'/',len(G),bad[:20],'| public formulas',pub,'/',len(P),'| drawn',syn,'/',len(S),flush=True); del m; torch.cuda.empty_cache()
pickle.dump((G,W),open(L+'bookread.pkl','wb'))
