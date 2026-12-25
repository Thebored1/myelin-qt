import sys,shutil,os; from safetensors.torch import load_file,save_file
o,*m=sys.argv[1:]; S=[load_file(f'ckpt/{x}/model.safetensors') for x in m]; r={k:(sum(s[k].float() for s in S)/len(S) if S[0][k].is_floating_point() else S[0][k]).contiguous() for k in S[0]}
os.makedirs('ckpt/'+o,exist_ok=True); [shutil.copy(f'ckpt/{m[0]}/{f}','ckpt/'+o) for f in('config.json','generation_config.json')]; save_file(r,f'ckpt/{o}/model.safetensors',{'format':'pt'})
