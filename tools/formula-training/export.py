"""export.py <trained> <a|b> <out prefix>: trained weights back into the original ONNX graphs, stored at half precision, then checked against PyTorch."""
import onnx,torch,numpy as np,os,sys,subprocess; from onnx import numpy_helper as H
from transformers import VisionEncoderDecoderModel as V
L=os.path.expanduser(os.environ.get('FORMULA_LAB','~/formula-lab'))+'/'; D=os.path.expanduser('~/.local/share/Myelin/Myelin Notes/models/formula/')
tr,ab,out=sys.argv[1:4]; ver={'a':'1.5','b':'1.0'}[ab]; b=V.from_pretrained(L+{'a':'base_pt','b':'base10_pt'}[ab]).eval(); n=V.from_pretrained(L+tr).eval()
B={k:v.numpy() for k,v in b.state_dict().items()}; N={k:v.float().numpy() for k,v in n.state_dict().items()}
idx={}
for k,v in B.items():
    idx.setdefault((v.shape,v.tobytes()),[]).append((k,False))
    if v.ndim==2: t=np.ascontiguousarray(v.T); idx.setdefault((t.shape,t.tobytes()),[]).append((k,True))
used=set()
for part in('encoder','decoder'):
    m=onnx.load(D+f'mfr-{ver}-{part}.onnx'); hit=0; miss=[]
    for t in m.graph.initializer:
        if t.data_type!=1: continue
        a=H.to_array(t); c=[x for x in idx.get((a.shape,a.tobytes()),[]) if x[0].startswith(part)]
        if not c: 
            if a.size>64: miss.append((t.name,a.shape))
            continue
        k,tt=next((x for x in c if x[0].split('.',1)[1]==t.name or x[0]==t.name),c[0])
        if len({N[x[0]].tobytes() for x in c})>1 : print('ambiguous',t.name,[x[0] for x in c],'->',k)
        v=N[k].T if tt else N[k]; t.CopyFrom(H.from_array(np.ascontiguousarray(v),t.name)); used.add(k); hit+=1
    print(part,'filled',hit,'untouched',miss); f=L+f'small/{out}-{part}.full.onnx'; onnx.save(m,f); subprocess.run([sys.executable,L+'half.py',f,L+f'small/{out}-{part}.onnx'],check=True); os.remove(f)
changed=[k for k in N if k not in used and not np.array_equal(N[k],B[k])]; print('trained but not exported:',changed)
import onnxruntime as o
x=np.random.default_rng(1).normal(size=(1,3,384,384)).astype(np.float32); ids=np.array([[1 if ab=='a' else 2,30,40,50,60,70]],np.int64); e=o.InferenceSession(L+f'small/{out}-encoder.onnx'); d=o.InferenceSession(L+f'small/{out}-decoder.onnx')
h=e.run(None,{e.get_inputs()[0].name:x})[0]; lg=d.run(None,{i.name:(ids if 'ids' in i.name else h) for i in d.get_inputs()})[0]
with torch.no_grad(): r=n(pixel_values=torch.tensor(x),decoder_input_ids=torch.tensor(ids))
print('logit difference to PyTorch',abs(r.logits.numpy()-lg).max(),'scale',abs(lg).max()); assert abs(r.logits.numpy()-lg).max()<.1
