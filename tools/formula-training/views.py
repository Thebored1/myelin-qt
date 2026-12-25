import sys,collections; from reader import *; from canon import canon; from PIL import ImageFilter,ImageOps
def pad(im,l,t,r,b): return ImageOps.expand(im,(l,t,r,b),255)
def views(im):
    w,h=im.size; thick=Image.blend(im,im.filter(ImageFilter.MinFilter(3)),.5); thin=Image.blend(im,im.filter(ImageFilter.MaxFilter(3)),.4)
    return [im,pad(im,int(.04*w)+4,int(.08*h)+3,int(.04*w)+4,int(.08*h)+3),pad(thick,2,int(.05*h),int(.06*w),2),pad(thin,int(.05*w),2,2,int(.06*h)),pad(im.filter(ImageFilter.GaussianBlur(.7)),int(.02*w),int(.12*h),int(.02*w),int(.03*h))]
def c(x):
    try:return canon(x)
    except Exception:return None
if __name__=='__main__':
    m=load(L+sys.argv[1]); G=[l.rstrip('\n').split('\t')+[g] for g in 'ABC' for l in open(L+f'gold{g}.txt') if '\t' in l]; I=[Image.open(L+('crops/full/' if g=='A' else 'crops/u/')+k+'.png').convert('L') for k,_,g in G]
    V=[v for im in I for v in views(im)]; n=5; o=sorted(range(len(V)),key=lambda i:V[i].width*V[i].height); R=[None]*len(V)
    for i,r in zip(o,read(m,[V[i] for i in o],bs=12,scores=True)): R[i]=r
    import pickle; pickle.dump((G,R),open(L+'tta_%s.pkl'%sys.argv[2],'wb'))
    S=collections.Counter(); N=collections.Counter()
    for q,(k,g,s) in enumerate(G):
        rs=R[q*n:q*n+n]; cs=[c(r[0]) for r in rs]; N[s]+=1; gold=c(g)
        for j in range(n): S[s,'view%d'%j]+=cs[j]==gold
        S[s,'any']+=gold in cs
        for tag,ix in(('vote5',range(5)),('vote3',(0,1,2)),('vote3b',(0,2,3))):
            w=collections.defaultdict(float); cnt=collections.Counter(); 
            for j in ix: w[cs[j]]+=1+rs[j][1]*.5; cnt[cs[j]]+=1
            b=max(w,key=w.get); S[s,tag]+=b==gold; S[s,tag+'_unan']+=cnt[b]==len(ix); S[s,tag+'_unan_wrong']+=cnt[b]==len(ix) and b!=gold
    for t in dict.fromkeys(t for _,t in S): print(t,{s:f'{S[s,t]}/{N[s]}' for s in 'ABC'})
