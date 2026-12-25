import sqlite3,os,hashlib,collections,sys
p=os.path.expanduser('~/.local/share/Myelin/Myelin Notes/sourceblocks.sqlite'); d=sqlite3.connect(f'file:{p}?mode=ro',uri=True); sha=hashlib.sha256(open('book.pdf','rb').read()).hexdigest()
s=next((x for x, in d.execute('select doc_sha from documents') if (x if isinstance(x,str) else x.hex())==sha),None); print('book in library',s is not None, d.execute('select * from documents where doc_sha=?',(s,)).fetchone())
print(d.execute('select recipe,recipe_version,kind,live,count(*) from blocks where doc_sha=? group by 1,2,3,4',(s,)).fetchall())
B=collections.defaultdict(list)
for pg,x,y,w,h,k,r in d.execute("select page,x,y,w,h,kind,recipe from blocks where doc_sha=?",(s,)): B[pg].append((x,y,x+w,y+h,k,r))
print('pages',min(B),max(B))
G=[l.split('\t')[0] for l in open('goldBook.txt')]; P={l.split('\t')[0]:list(map(float,l.split('\t')[1:5])) for l in open('crops/app.tsv')}; c=collections.Counter(); out=collections.defaultdict(list)
for k in G:
    a=P[k]; A=(a[2]-a[0])*(a[3]-a[1]); best=collections.Counter()
    for b in B[int(k[:3])-1]:
        i=max(0,min(a[2],b[2]+2)-max(a[0],b[0]-2))*max(0,min(a[3],b[3]+2)-max(a[1],b[1]-2)); best[(b[5],b[4])]+=i/A
    f=sum(v for (r,kd),v in best.items() if kd=='formula' and r=='visual'); t='formula' if f>=.5 else (max(best,key=best.get) if best else 'nothing'); c[t]+=1; out[str(t)].append(k)
print(c); [print(t,v[:14]) for t,v in out.items() if t!='formula']
