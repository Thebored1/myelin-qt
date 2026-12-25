import sys,os,pickle,io,glob,json,math,time,random; L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'; sys.path.insert(0,L)
from reader import *; from canon import canon
from torch.utils.data import Dataset,DataLoader
import argparse; P=argparse.ArgumentParser(); P.add_argument('--init',default='base_pt'); P.add_argument('--out',required=True); P.add_argument('--syn',default='[qwxyz][0-9]'); P.add_argument('--steps',type=int,default=4000); P.add_argument('--bs',type=int,default=16); P.add_argument('--lr',type=float,default=6e-5); P.add_argument('--real',default='realAll.tsv'); P.add_argument('--realp',type=float,default=.25); P.add_argument('--seed',type=int,default=7); P.add_argument('--micro',type=int,default=8); P.add_argument('--eval',type=int,default=1000); A=P.parse_args()
OLD=json.load(open(L+A.init+'/config.json'))['decoder']['vocab_size']==1200; random.seed(A.seed); torch.manual_seed(7)
syn=[]
for f in sorted(glob.glob(L+f'data/syn/{A.syn}.pkl')): syn+=pickle.load(open(f,'rb'))
for f in sorted(glob.glob(L+'data/syn/w[0-9].pkl')): syn+=pickle.load(open(f,'rb'))
hold=pickle.load(open(L+'data/syn/probe.pkl','rb'))[:200]+pickle.load(open(L+'data/syn/probe3.pkl','rb'))[:300]
real=[l.rstrip('\n').split('\t') for l in open(L+A.real)]
print(len(syn),'drawn',len(real),'real',flush=True)
def enc(s): return (TOK10 if OLD else TOK).encode(s,add_special_tokens=False)
class D(Dataset):
    def __len__(s): return A.steps*A.bs
    def __getitem__(s,i):
        r=random.Random(i*7919+13*A.seed)
        while True:
            if r.random()<A.realp:
                k=r.choice(real); im=Image.open(L+k[0]).convert('L'); t=k[1]
                if r.random()<.5: q=r.uniform(.85,1.15); im=im.resize((max(8,int(im.width*q)),max(8,int(im.height*q*r.uniform(.96,1.04)))),Image.BICUBIC)
            else: b,t=r.choice(syn); im=Image.open(io.BytesIO(b))
            e=enc(t)
            if len(e)>420: continue
            if r.random()<.3:
                m=[r.randint(-5,10) for _ in range(4)]; im=im.crop((-m[0],-m[1],im.width+m[2],im.height+m[3])) if min(m)<0 or 1 else im
                if max(m)>0:
                    a=np.asarray(im).copy(); 
                    if m[0]>0:a[:,:m[0]]=255
                    if m[1]>0:a[:m[1]]=255
                    if m[2]>0:a[:,-m[2]:]=255
                    if m[3]>0:a[-m[3]:]=255
                    im=Image.fromarray(a)
            return prep(im),e
def coll(b):
    n=max(len(e) for _,e in b)+1; x=torch.tensor(np.stack([i for i,_ in b])); di=torch.zeros(len(b),n,dtype=torch.long); y=torch.full((len(b),n),-100)
    for k,(_,e) in enumerate(b): di[k,0]=2 if OLD else 1; di[k,1:len(e)+1]=torch.tensor(e); y[k,:len(e)]=torch.tensor(e); y[k,len(e)]=2
    return x,di,y
m=load(L+A.init); m.config.use_cache=False; m.decoder.config.use_cache=False
nd=[p for n,p in m.named_parameters() if p.ndim<2]; wd=[p for n,p in m.named_parameters() if p.ndim>=2]
O=torch.optim.AdamW([{'params':wd,'weight_decay':.01},{'params':nd,'weight_decay':0}],lr=A.lr,fused=True); S=torch.optim.lr_scheduler.LambdaLR(O,lambda s:min(1,(s+1)/200)*(.04+.96*.5*(1+math.cos(math.pi*min(1,s/A.steps))))); G=torch.amp.GradScaler('cuda')
ema={k:v.detach().clone() for k,v in m.state_dict().items() if v.is_floating_point()}
def ev(tag):
    bak={k:v.detach().clone() for k,v in m.state_dict().items()}; sd=dict(bak); sd.update(ema); m.load_state_dict(sd); r=read(m,[Image.open(io.BytesIO(b)) for b,_ in hold],bs=24,maxlen=400); ok=0
    for (b,g),q in zip(hold,r):
        try: ok+=canon(g)==canon(q)
        except Exception: pass
    print(tag,'drawn held-out',ok,'/',len(hold),flush=True); m.save_pretrained(L+'ckpt/'+A.out); m.load_state_dict(bak); m.train(); m.config.use_cache=False
m.train(); t=time.time(); tot=0
for s,(x,di,y) in enumerate(DataLoader(D(),batch_size=A.bs,num_workers=3,collate_fn=coll,pin_memory=True,prefetch_factor=6)):
    N=(y!=-100).sum().item(); ls=0; o=(y!=-100).sum(1).argsort()
    for ch in o.chunk(max(1,A.bs//A.micro)):
        n=(y[ch]!=-100).sum(1).max().item(); xx=x[ch].cuda().unsqueeze(1).expand(-1,3,-1,-1); d1=di[ch,:n].cuda(); yy=y[ch,:n].cuda()
        with torch.autocast('cuda',torch.float16):
            lo=m(pixel_values=xx,decoder_input_ids=d1,use_cache=False).logits
            l=torch.nn.functional.cross_entropy(lo.float().view(-1,lo.shape[-1]),yy.reshape(-1),ignore_index=-100,reduction='sum')/N
        G.scale(l).backward(); ls+=l.item()
    G.unscale_(O); torch.nn.utils.clip_grad_norm_(m.parameters(),1.); G.step(O); G.update(); O.zero_grad(set_to_none=True); S.step(); tot+=ls
    d=min(.999,(s+1)/(s+20))
    if s%4==0:
        with torch.no_grad():
            c=m.state_dict(); torch._foreach_lerp_([ema[k] for k in ema],[c[k] for k in ema],1-d**4)
    if s%100==99: print(s+1,f'{tot/100:.4f}',round(time.time()-t),'s',f'{torch.cuda.max_memory_allocated()/1e9:.1f}GB',flush=True); tot=0
    if s%A.eval==A.eval-1: ev(s+1)
ev('final')
