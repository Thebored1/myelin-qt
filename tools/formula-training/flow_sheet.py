import sheet,collections,json; from canon import canon
from PIL import Image,ImageDraw
def c(x):
    try:return canon(x)
    except Exception:return None
A,B=[{l.split('\t')[0]:l.split('\t')[1] for l in open(f'app_{m}.tsv')} for m in('r8','b5')]; LC={l.split('\t')[0]:l.rstrip('\n').split('\t')[2] for l in open('lcase8.tsv')}
G=collections.defaultdict(list); dis=[]
for k in A:
    if k[-1]!='i': continue
    if c(A[k])!=c(B[k]): dis.append(k)
    G[c(LC.get(k,A[k]))].append(k)
keys=sorted(G,key=lambda g:(len(g or ''),g or '')); first=[LC.get(G[g][0],A[G[g][0]]) for g in keys]; print('crops',sum(map(len,G.values())),'distinct',len(keys),'readers disagree',len(dis))
im=[]
for i in range(0,len(first),400): im+=sheet.draw(first[i:i+400])
W,H=1950,1900; P='/tmp/claude-1000/s/033528823789/scratchpad/I'; S=Image.new('RGB',(W,H),'white'); d=ImageDraw.Draw(S); x=y=0; rh=0; n=0; idx=[]
def new():
    global S,d,x,y,rh,n
    S.save(f'{P}{n:02d}.png'); n+=1; S=Image.new('RGB',(W,H),'white'); d=ImageDraw.Draw(S); x=y=rh=0
def put(t,box=None):
    global x,y,rh
    if x+t.width>W: x=0;y+=rh+3;rh=0
    if y+t.height>H: new()
    S.paste(t,(x,y))
    if box: d.rectangle((x,y,x+t.width-1,y+t.height-1),outline=box)
    x+=t.width+4; rh=max(rh,t.height)
for g,r in zip(keys,im):
    if r is None: t=Image.new('RGB',(150,16),(255,220,220)); ImageDraw.Draw(t).text((2,2),(g or '?')[:26],fill='red')
    else: r=r.resize((max(1,int(r.width*.62)),max(1,int(r.height*.62))),Image.LANCZOS); t=Image.merge('RGB',(r.point(lambda v:int(v*.85)),r.point(lambda v:int(40+v*.8)),Image.new('L',r.size,255)))
    put(t,(120,150,255))
    for k in G[g]:
        q=Image.open(f'crops/app/{k}.png').convert('RGB'); q=q.crop((5,5,q.width-5,q.height-5)); f=.5; q=q.resize((max(1,int(q.width*f)),max(1,int(q.height*f))),Image.LANCZOS); idx.append((n,x,y,k)); put(q,(230,90,90) if k in set(dis) else None)
new(); json.dump(idx,open('flow_idx.json','w')); print('sheets',n)
