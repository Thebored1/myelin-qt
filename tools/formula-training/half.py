"""Store an ONNX model's float32 weights as float16 (+ a Cast each). The runtime folds the casts at load, so it still computes in float32."""
import onnx,sys,numpy as np; from onnx import numpy_helper as H,helper,TensorProto
m=onnx.load(sys.argv[1]); g=m.graph; keep=[]; new=[]; casts=[]; worst=0
for t in g.initializer:
    if t.data_type==TensorProto.FLOAT:
        a=H.to_array(t)
        if a.size>=256 and np.abs(a).max()<6e4:
            h=a.astype(np.float16); worst=max(worst,float(np.abs(h.astype(np.float32)-a).max()/(np.abs(a).max()+1e-9))); n=H.from_array(h,t.name+'_f16'); new.append(n); casts.append(helper.make_node('Cast',[n.name],[t.name],name='cast_'+t.name.replace('/','_'),to=TensorProto.FLOAT)); continue
    keep.append(t)
cn=[]
for n in g.node:
    if n.op_type=='Constant':
        for at in n.attribute:
            if at.name=='value' and at.t.data_type==TensorProto.FLOAT:
                a=H.to_array(at.t)
                if a.size>=256 and np.abs(a).max()<6e4:
                    o=n.output[0]; at.t.CopyFrom(H.from_array(a.astype(np.float16),at.t.name)); n.output[0]=o+'_f16'; cn.append((o,n))
nodes=list(casts)
for n in g.node:
    nodes.append(n)
    for o,q in cn:
        if q is n: nodes.append(helper.make_node('Cast',[o+'_f16'],[o],name='cast_'+o.replace('/','_'),to=TensorProto.FLOAT))
del g.initializer[:]; g.initializer.extend(keep+new); names={t.name for t in keep}; inp=[i for i in g.input if i.name not in {c.output[0] for c in casts}]; del g.input[:]; g.input.extend(inp); del g.node[:]; g.node.extend(nodes)
if m.ir_version>10: m.ir_version=10
onnx.save(m,sys.argv[2]); import os; print(sys.argv[2],round(os.path.getsize(sys.argv[2])/1e6,1),'MB worst rounding',worst)
