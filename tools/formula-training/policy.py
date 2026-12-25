import pickle,collections,sys; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
G,A=pickle.load(open('tta_r4.pkl','rb')); _,B=pickle.load(open(sys.argv[1],'rb')); S=collections.Counter(); N=collections.Counter(); W=[]
for q,(k,g,s) in enumerate(G):
    a,b=A[q*5:q*5+5],B[q*5:q*5+5]; N[s]+=1; gold=c(g); ca,cb=[c(x[0]) for x in a],[c(x[0]) for x in b]
    S[s,'a']+=ca[0]==gold; S[s,'b']+=cb[0]==gold; S[s,'either']+=gold in(ca[0],cb[0]); S[s,'agree']+=ca[0]==cb[0]; S[s,'agree but wrong']+=ca[0]==cb[0]!=gold
    if ca[0]==cb[0]!=gold: W.append(k)
    p=a[0] if a[0][1]>=b[0][1] else b[0]; S[s,'pick by probability']+=c(p[0])==gold
    for tag,ia,ib in(('vote a+b 2 extra views',(0,1,3),(0,1,3)),('vote a+b all views',range(5),range(5))):
        w=collections.defaultdict(float)
        for j in ia: w[ca[j]]+=1+.5*a[j][1]
        for j in ib: w[cb[j]]+=.9+.5*b[j][1]
        r=ca[0] if ca[0]==cb[0] else max(w,key=w.get); S[s,tag]+=r==gold
for t in dict.fromkeys(t for _,t in S): print(f'{t:26}',{s:f'{S[s,t]}/{N[s]}' for s in 'ABC'},sum(S[s,t] for s in 'ABC'))
print('agreed wrong:',W)
