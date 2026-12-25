import torch,os,glob,sys,time,numpy as np
from PIL import Image
from transformers import VisionEncoderDecoderModel,PreTrainedTokenizerFast
L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'; TOK=PreTrainedTokenizerFast(tokenizer_file=L+'base/tokenizer.json'); TOK10=PreTrainedTokenizerFast(tokenizer_file=L+'base10/tokenizer.json')
def prep(im): return (np.asarray(im.convert('L').resize((384,384),Image.BICUBIC),np.float32)/255-.5)/.5
@torch.no_grad()
def read(m,ims,bs=24,maxlen=700,dev='cuda',scores=False):
    out=[];m.eval();maxlen=min(maxlen,m.decoder.config.max_position_embeddings-3)
    for k in range(0,len(ims),bs):
        x=torch.tensor(np.stack([prep(i) for i in ims[k:k+bs]])).unsqueeze(1).expand(-1,3,-1,-1).to(dev)
        with torch.autocast(dev,torch.float16,enabled=dev=='cuda'):
            g=m.generate(pixel_values=x,max_new_tokens=maxlen,num_beams=1,do_sample=False,use_cache=True,decoder_start_token_id=m.start,eos_token_id=2,pad_token_id=0,output_scores=scores,return_dict_in_generate=True)
        for j,s in enumerate(g.sequences):
            t=m.tok.decode(s,skip_special_tokens=True).strip()
            
            if scores:
                p=[];
                for q,sc in enumerate(g.scores):
                    id_=s[q+1]
                    if id_==0: break
                    p.append(torch.log_softmax(sc[j].float(),-1)[id_].item())
                    if id_==2: break
                out.append((t,float(np.exp(np.mean(p))),float(np.exp(min(p)))))
            else: out.append(t)
    return out
def load(p): m=VisionEncoderDecoderModel.from_pretrained(p,attn_implementation={'encoder':'sdpa','decoder':'eager'}).cuda(); old=m.decoder.config.vocab_size==1200; m.tok=TOK10 if old else TOK; m.start=2 if old else 1; return m
def gold(f): return [l.rstrip('\n').split('\t') for l in open(L+f,encoding='utf8') if '\t' in l]
def score(m,f,d='crops/full/',show=True):
    from canon import canon
    G=gold(f); R=read(m,[Image.open(L+d+k+'.png') for k,_ in G]); ok=0
    for (k,g),r in zip(G,R):
        a,b=canon(g),canon(r); ok+=a==b
        if a!=b and show: print(k,'\n   gold',a[:230],'\n   read',b[:230])
    print(f'{f}: {ok}/{len(G)}'); return ok
if __name__=='__main__': sys.path.insert(0,L); score(load(L+sys.argv[1]),sys.argv[2])
