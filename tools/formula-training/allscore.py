from canon import canon
import collections
def c(x):
    try:return canon(x)
    except Exception:return None
B={l.split('\t')[0]:tuple(round(float(v),1) for v in l.split('\t')[1:5]) for l in open('crops/app.tsv')}; G=dict(l.rstrip('\n').split('\t') for l in open('goldBook.txt')); A=collections.defaultdict(list)
for l in open('all.tsv'):
    p=l.rstrip('\n').split('\t'); A[int(p[0])].append((tuple(map(float,p[1:5])),p[5],int(p[6]),p[9]))
pages={int(l.split(':')[0].split()[1]) for i in range(3) for l in open(f'all{i}.log')}; n=ok=0; flag=[];sil=[];miss=[]
for k,t in G.items():
    if int(k[:3]) not in pages: continue
    n+=1; b=B[k]; m=[a for a in A[int(k[:3])] if max(abs(x-y) for x,y in zip(a[0],b))<1.5]
    if not m: miss.append(k); continue
    good=c(m[0][3])==c(t); ok+=good
    if m[0][2]!=1: flag.append((k,good))
    if not good: sil.append((k,m[0][2],m[0][3][:90]))
print('scans',len(pages),'| right',ok,'/',n,'| not found',miss,'| wrong',sil,'| flagged',len(flag),'of which right',sum(g for _,g in flag)); print([k for k,_ in flag][:60])
