import json,re,gen; from canon import canon
def c(x):
    try:return canon(x)
    except Exception:return None
F={l.split('\t')[0]+'_i':gen.label(l.rstrip('\n').split('\t')[1]) for l in open('inlinefix.txt')}
R={m:{l.split('\t')[0]:l.split('\t')[1] for l in open(f'app_{m}.tsv')} for m in('r8','b5')}; print('missing',[k for k in F if k not in R['r8']])
LC={l.split('\t')[0]:l.rstrip('\n').split('\t')[2] for l in open('lcase8.tsv')}
skip={k for k in R['r8'] if c(R['r8'][k])!=c(R['b5'][k])}; G=dict(l.rstrip('\n').split('\t') for l in open('goldBook.txt')); n=x=0; J=dict(F)
for k,t in R['r8'].items():
    if k[-1]!='i' or k in F or k in skip: continue
    t=LC.get(k,t); u=re.sub(r"^\\mathbf \{ l \} ,",r"\\mathbf { 1 } ,",t); u=re.sub(r"^\\mathbf \{ l , (.*)$",r"\\mathbf { 1 , \1",u)
    if c(u) in("o o'","o O'"): u="O O ^ { \\prime }"
    x+=u!=t; J[k]=u
with open('realAll.tsv','w') as f:
    for k,t in G.items(): f.write(f'crops/app/{k}.png\t{t}\n'*3)
    for k,t in J.items(): f.write(f'crops/app/{k}.png\t{t}\n'*(10 if k in F else 1))
open('goldInline.txt','w').writelines(f'{k}\t{t}\n' for k,t in J.items()); print('in-text',len(J),'corrected besides letters',x)
