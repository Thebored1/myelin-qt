"""cpu_read.py <model> <out.tsv> <kinds> <pages...>"""
import sys; from reader import *; torch.set_num_threads(4)
def loadc(p):
    m=VisionEncoderDecoderModel.from_pretrained(p,attn_implementation={'encoder':'sdpa','decoder':'eager'}); old=m.decoder.config.vocab_size==1200; m.tok=TOK10 if old else TOK; m.start=2 if old else 1; return m
if __name__=='__main__':
    P=set(map(int,sys.argv[4:])); N=[l.split('\t')[0] for l in open(L+'crops/u.tsv')]; N=[n for n in N if int(n[:3]) in P and n[-1] in sys.argv[3]]; I=[Image.open(L+f'crops/u/{n}.png') for n in N]; o=sorted(range(len(N)),key=lambda i:I[i].width*I[i].height)
    R=read(loadc(L+sys.argv[1]),[I[i] for i in o],dev='cpu',bs=12,scores=True); r=dict(zip(o,R))
    with open(L+sys.argv[2],'w') as f:
        for i,n in enumerate(N): f.write(f"{n}\t{r[i][0]}\t{r[i][1]:.4f}\t{r[i][2]:.4f}\n".replace('\r',' '))
    print(len(N))
