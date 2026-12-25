import json,re,gen; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
SKIP='011_308_056 033_289_048 034_194_407 034_414_380 109_284_042 144_397_212 180_552_192 184_585_497 190_337_529 196_250_529 092_201_007 092_486_011'.split()
done,al,todo=json.load(open('app_split.json')); R={m:{l.split('\t')[0]:l.split('\t')[1] for l in open(f'app_{m}.tsv')} for m in('r4','b1')}
def norm(t):
    for _ in range(4): t=re.sub(r'\\mathbf \{ ([a-zA-Z0-9]) ([_^]) \{ ([^{}]*) \} \}',r'\\mathbf { \1 } \2 { \3 }',t)
    # an array wide enough for its longest row
    m=re.match(r'^\\begin\{array\} \{ ([lcr ]+)\}(.*)\\end\{array\}$',t)
    if m and '\\begin' not in m[2]:
        rows=[r.strip() for r in m[2].split('\\\\') if r.strip()]; n=max(r.count('&') for r in rows)+1; t='\\begin{array} { '+('l '*n)+'} '+' \\\\ '.join(rows)+' \\end{array}'
    return t
F=dict(l.rstrip('\n').split('\t') for l in open('bookfix.txt')); G={}; left=[]
for k in list(done)+al+todo:
    s=k[:-2]
    if s in SKIP: continue
    if s in F: G[k]=gen.label(F.pop(s)); continue
    if k in todo:
        if c(R['r4'][k])!=c(R['b1'][k]): left.append(k)
        G[k]=norm(R['r4'][k]); continue
    G[k]=norm(R['r4'][k]) if k in al else next((norm(R[m][k]) for m in R if c(R[m][k])==c(done[k])),gen.label(done[k]))
for k in G:
    if k.startswith('107_42') and c(G[k]) and c(G[k]).startswith('T X Y = T Y X ='): G[k]=gen.label(r'\mathrm{TXY} = \mathrm{TYX} = \mathrm{XTY}')
    if k=='186_508_390_d': G[k]=norm(R['b1'][k])
print(len(G),'unused',list(F),'disputed without fix',left); bad=[k for k in G if c(G[k]) is None]; print('unparsable',bad)
open('goldBook.txt','w').writelines(f'{k}\t{t}\n' for k,t in sorted(G.items()))
for m in R: w=[k for k in G if c(R[m][k])!=c(G[k])]; print(m,'right',len(G)-len(w),'/',len(G))
print('agree but wrong',[k for k in G if c(R['r4'][k])==c(R['b1'][k])!=c(G[k])])
