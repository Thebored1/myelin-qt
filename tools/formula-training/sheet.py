"""Contact sheets: scan crop on the left, the reading drawn by TeX on the right (red frame = it differs from the other reader)."""
import sys,os,re,subprocess,glob,tempfile,random; import render
from PIL import Image,ImageDraw
def draw(texs):
    tmp=tempfile.mkdtemp(dir='/tmp'); out=[None]*len(texs)
    H=r'''\documentclass[10pt]{article}\usepackage{amsmath,amssymb}\usepackage{newtxtext}\usepackage{newtxmath}
\newbox\fb\newcommand{\F}[1]{\setbox\fb\hbox{\kern4pt$\displaystyle #1$\kern4pt}\pdfpagewidth=\wd\fb\pdfpageheight=\dimexpr\ht\fb+\dp\fb+8pt\relax\hoffset=-1in\voffset=-1in\shipout\vbox{\kern4pt\box\fb}}\begin{document}\pagestyle{empty}
'''
    def go(ix):
        for f in glob.glob(tmp+'/*'): os.remove(f)
        open(tmp+'/a.tex','w').write(H+'\n'.join(r'\F{%s}'%texs[i] for i in ix)+'\n\\end{document}\n')
        r=subprocess.run([render.TEX,'-X','compile',tmp+'/a.tex'],capture_output=True)
        if r.returncode:
            if len(ix)==1: return
            m=(len(ix)+1)//2; go(ix[:m]); go(ix[m:]); return
        subprocess.run(['pdftoppm','-r','130','-gray',tmp+'/a.pdf',tmp+'/p']); pg=sorted(glob.glob(tmp+'/p*.pgm'),key=lambda x:int(re.search(r'-(\d+)\.pgm',x)[1]))
        if len(pg)==len(ix):
            for i,p in zip(ix,pg): out[i]=Image.open(p).copy()
        elif len(ix)>1: m=(len(ix)+1)//2; go(ix[:m]); go(ix[m:])
    if texs: go(list(range(len(texs))))
    return out
def sheets(rows,pre,W=1500,HH=1500,scale=.62):
    """rows: (name, crop path, latex, flag)"""
    im=draw([r[2] for r in rows]); S=None; y=0; k=0; files=[]
    def flush():
        nonlocal S,k
        if S is not None: f=f'{pre}{k}.png'; S.crop((0,0,W,max(y,40))).save(f); files.append(f); k+=1
    for r,g in zip(rows,im):
        c=Image.open(r[1]).convert('L'); c=c.resize((max(1,int(c.width*scale)),max(1,int(c.height*scale))),Image.LANCZOS); half=W//2-60
        if c.width>half: c=c.resize((half,int(c.height*half/c.width)),Image.LANCZOS)
        if g is not None and g.width>half: g=g.resize((half,int(g.height*half/g.width)),Image.LANCZOS)
        h=max(c.height,g.height if g else 14)+6
        if S is None or y+h>HH: flush(); S=Image.new('RGB',(W,HH),(255,255,255)); y=0
        d=ImageDraw.Draw(S); d.text((2,y+3),r[0].replace('_','\n',1),fill=(0,0,255)); S.paste(c.convert('RGB'),(75,y+3))
        if g: S.paste(g.convert('RGB'),(W//2+30,y+3))
        else: d.text((W//2+30,y+3),'DOES NOT DRAW: '+r[2][:90],fill=(200,0,0))
        if r[3]: d.rectangle((W//2+22,y+1,W-2,y+h-2),outline=(230,0,0))
        d.line((0,y+h,W,y+h),fill=(210,210,210)); y+=h+1
    flush(); return files
