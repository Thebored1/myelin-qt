import onnx,torch,numpy as np,os
from onnx import numpy_helper as nh
from transformers import VisionEncoderDecoderModel,VisionEncoderDecoderConfig
D=os.path.expanduser('~/.local/share/Myelin/Myelin Notes/models/formula/')
cfg=VisionEncoderDecoderConfig.from_pretrained('base'); m=VisionEncoderDecoderModel(cfg).eval()
sd=m.state_dict(); got={}
def load(path,pre):
    g=onnx.load(path).graph; init={i.name:nh.to_array(i) for i in g.initializer}
    named=[k for k in init if '.' in k and 'onnx::' not in k]
    # MatMul weights lost their names: recover from node scope names
    for n in g.node:
        if n.op_type in('MatMul','Gemm'):
            for x in n.input:
                if x in init and ('onnx::' in x or x not in [pre+k for k in ()]): 
                    scope=n.name.strip('/').rsplit('/',1)[0].replace('/','.'); got.setdefault(pre+'|'+scope,[]).append((x,init[x],n.op_type))
    return init
E=load(D+'mfr-1.5-encoder.onnx','encoder'); X=load(D+'mfr-1.5-decoder.onnx','decoder')
new={}; 
for pre,init in(('encoder.',E),('decoder.',X)):
    for k,v in init.items():
        for c in(k,pre+k,k.replace('decoder.model.','decoder.model.')):
            if c in sd and tuple(sd[c].shape)==v.shape and c.startswith(pre): new[c]=torch.tensor(v.copy()); break
miss=[k for k in sd if k not in new]; print(len(sd),'direct',len(new),'missing',len(miss)); print(miss[:12]); print(list(got)[:14]); print([k for k in got if k.startswith('decoder')][:12])
for s,l in got.items():
    pre,scope=s.split('|')
    for name,v,op in l:
        for c in(f'{scope}.weight',f'{pre}.{scope}.weight',f'{pre}.model.{scope}.weight',f'{pre}.model.decoder.{scope}.weight',f'decoder.{scope.split("decoder.",1)[-1]}.weight',f'decoder.model.decoder.{scope.split("decoder.")[-1]}.weight'):
            if c in sd and c not in new:
                a=v.T if op=='MatMul' else v
                if tuple(sd[c].shape)==a.shape: new[c]=torch.tensor(a.copy())
miss=[k for k in sd if k not in new]; print('still missing',len(miss),miss[:20])
sd.update(new); m.load_state_dict(sd)
import onnxruntime as o
x=np.random.randn(1,3,384,384).astype(np.float32); ids=np.array([[1,30,40,50,60]],dtype=np.int64)
e=o.InferenceSession(D+'mfr-1.5-encoder.onnx'); d=o.InferenceSession(D+'mfr-1.5-decoder.onnx')
h=e.run(None,{e.get_inputs()[0].name:x})[0]; lg=d.run(None,{i.name:(ids if 'ids' in i.name else h) for i in d.get_inputs()})[0]
with torch.no_grad(): r=m(pixel_values=torch.tensor(x),decoder_input_ids=torch.tensor(ids)); print('enc diff',abs(r.encoder_last_hidden_state.numpy()-h).max(),'logit diff',abs(r.logits.numpy()-lg).max())
assert abs(r.logits.numpy()-lg).max()<1e-3
m.save_pretrained('base_pt')
