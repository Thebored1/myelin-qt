import sys; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
U={l.split('\t')[0]:list(map(float,l.split('\t')[1:5])) for f in('crops/full.tsv','crops/u.tsv') for l in open(f)}; R={}
for l in open(sys.argv[1]):
    p=l.rstrip('\n').split('\t'); R.setdefault(int(p[0]),[]).append((list(map(float,p[1:5])),p[5],int(p[6]),p[9]))
ok=sil=fl=miss=n=0
for g in sys.argv[2:]:
    for l in open(g):
        if '\t' not in l: continue
        k,t=l.rstrip('\n').split('\t')
        if int(k[:3]) not in R: continue
        n+=1; a=U[k]; best=None;bo=0
        for r in R[int(k[:3])]:
            b=r[0]; o=max(0,min(a[2],b[2])-max(a[0],b[0]))*max(0,min(a[3],b[3])-max(a[1],b[1]))/((a[2]-a[0])*(a[3]-a[1])+(b[2]-b[0])*(b[3]-b[1]))*2
            if o>bo: bo=o;best=r
        if bo<.6: miss+=1; print('no box',k,round(bo,2)); continue
        good=c(best[3])==c(t); ok+=good; flag=best[2]!=1; fl+=flag
        if not good: sil+=not flag; print('wrong','(flagged)' if flag else '(SILENT)',k,best[3][:110])
print(f'{ok}/{n} right, {fl} flagged, {sil} wrong without a flag, {miss} not found')
