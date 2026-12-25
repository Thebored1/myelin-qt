"""goldscore.py <readings.tsv> <gold.txt>"""
import sys; from canon import canon
def c(x):
    try:return canon(x)
    except Exception as e:return 'BAD'
R={l.split('\t')[0]:l.rstrip('\n').split('\t')[1:] for l in open(sys.argv[1])}; G=[l.rstrip('\n').split('\t') for l in open(sys.argv[2])]; ok=0
for k,g in G:
    if k not in R: print('missing',k); continue
    a,b=c(g),c(R[k][0]); ok+=a==b
    if a!=b:
        i=next((i for i in range(min(len(a),len(b))) if a[i]!=b[i]),min(len(a),len(b))); print(k,R[k][1:],'\n  gold …',a[max(0,i-60):i+90],'\n  read …',b[max(0,i-60):i+90])
print(ok,'/',len(G))
